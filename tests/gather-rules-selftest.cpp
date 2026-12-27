/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the gather rules (src/Ai/World/Rpg/GatherRules.h, professions plan WR13a): hand cases for the
// pool share, a node's worth, the pass-by pick, the skinning rule and a circuit, then a seeded search over random
// fields for the stated invariants: no spawn is revisited before its respawn; a lap shorter than its longest respawn
// is walked once; the loop is no longer than nearest-first; no node above the skill; a farther or more dangerous node
// is never preferred; a worthless hide is not skinned; a pool's shares stay within its limit; the answers are
// deterministic and do not depend on the order of the input; what the bot sees and remembers (WR13d): no spawn point
// seen empty or taken within its respawn is on the loop, one it does not see keeps its pool share. Negative controls
// (a random order, laps always repeated, a pick by id, skinning whatever the skill allows, a plan blind to what is
// seen, the up and down sets swapped) must be caught by the same checkers. Creature stops (WR20b), a second seeded
// search: no creature circuit for a bot that wants nothing from them and has gold enough; more of a wanted material
// never ranks a camp lower; a more dangerous camp never ranks higher; no stop the bot may not fight; a hide never
// counted without the skill; no stop revisited before its respawn; the same input gives the same circuit. Seven
// controls (the gate always open, a bot that thinks itself stronger, a pick by key twice, skinning at any level, laps
// always repeated, a circuit over the input's first half) must be caught. Minutes per take as bots get them (WPC13b,
// GatherRateRules.h), a third seeded search: no observation leaves every estimate the prior; the estimate stays
// between the prior and the observed rate and nears the observed as takes grow; a zone's or a way's spans never change
// another's; a span cut at once changes nothing; a span without a take raises the minutes per take; fading brings an
// estimate back toward its prior. The readers (circuit, Gathered, DropCost) by hand; the night's
// part 4 rows (tests/fixtures/gather-rate-night.tsv, args: the module root, `--night` prints every pair) fed through
// the rule after 1, 3 and 6 hours. `--decisions` prints the step's decisions. The memory of
// places (economy EC36a) has its cases in place-memory-cases.h; `--places` prints its simulation.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <numeric>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "CatchUpRules.h"
#include "FailureBook.h"
#include "GatherMemoryState.h"
#include "GatherRules.h"
#include "WayKillRules.h"
#include "economy-cases.h"
#include "place-live-cases.h"
#include "place-memory-cases.h"

using Gather::Circuit;
using Gather::Gatherer;
using Gather::Hide;
using Gather::Node;
using Gather::PoolLevel;
using Gather::Seen;
using Gather::Yield;
using Planner::QuestPlan::Point;

namespace
{
constexpr std::uint32_t SEED = 20261120;
constexpr int WORLDS = 600;
constexpr std::uint16_t HERBALISM = 182;
constexpr std::uint16_t MINING = 186;
constexpr std::uint16_t SKINNING = 393;
constexpr float FIELD_YARDS = 2600.0f;
constexpr float EPS_YARDS = 0.05f;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << '\n';
    }
}

bool Near(double a, double b) { return std::abs(a - b) <= 1e-5 * std::max(1.0, std::abs(b)); }

// Bags with this many free general slots (economy EC5: a take's room)
Gather::Room Slots(std::uint32_t free)
{
    Gather::Room room;
    room.freeSlots = free;
    return room;
}

Gatherer BotWith(std::uint32_t herb, std::uint32_t mine, std::uint32_t skin)
{
    Gatherer bot;
    bot.skills = {{HERBALISM, herb, 300}, {MINING, mine, 300}, {SKINNING, skin, 300}};
    bot.rates.exchange = 1.0f;
    bot.rates.factor = 1.0f;
    bot.rates.minuteValue = 20.0f;
    bot.rates.cautionWeight = 1.0f;
    return bot;
}

Node NodeAt(std::uint32_t id, std::uint16_t skill, std::uint32_t required, float x, float y, std::uint32_t respawn,
            float share, std::uint32_t vendorCopper)
{
    Node node;
    node.id = id;
    node.skill = skill;
    node.required = required;
    node.at = {x, y, 0.0f};
    node.respawnSecs = respawn;
    node.share = share;
    node.yields = {{1000 + id, 2.0, 0, vendorCopper, 0}};
    return node;
}

// The nearest-first loop over the same stops, closed at the anchor
float NearestFirstYards(Point const& anchor, std::vector<Point> const& points)
{
    std::vector<bool> used(points.size(), false);
    Point at = anchor;
    float yards = 0.0f;
    for (std::size_t step = 0; step < points.size(); ++step)
    {
        std::size_t best = points.size();
        float bestYards = 0.0f;
        for (std::size_t i = 0; i < points.size(); ++i)
            if (!used[i] && (best == points.size() || Planner::QuestPlan::Yards(at, points[i]) < bestYards))
            {
                best = i;
                bestYards = Planner::QuestPlan::Yards(at, points[i]);
            }
        used[best] = true;
        yards += bestYards;
        at = points[best];
    }
    return yards + Planner::QuestPlan::Yards(at, anchor);
}

Node const* FindNode(std::vector<Node> const& nodes, std::uint32_t id)
{
    for (Node const& node : nodes)
        if (Gather::Key(node) == id)
            return &node;
    return nullptr;
}

std::vector<Point> PointsOf(std::vector<Node> const& nodes, std::vector<std::uint32_t> const& stops)
{
    std::vector<Point> points;
    for (std::uint32_t const id : stops)
        points.push_back(FindNode(nodes, id)->at);
    return points;
}

struct Violations
{
    int revisit = 0;
    int shortLapRepeated = 0;
    int longerThanNearest = 0;
    int aboveSkill = 0;
    int fartherPreferred = 0;
    int riskierPreferred = 0;
    int worthlessSkinned = 0;
    int poolOverLimit = 0;
    int nondeterministic = 0;
    int seenDownOnLoop = 0;  // a stop of the loop in the down set (seen empty, or taken within its respawn)
    int shareNotKept = 0;    // a node seen up not at share 1, or one neither seen nor remembered off its pool share
};

// The sight's two rules over the nodes before and after ApplySight, and the loop against the down set
void CheckSight(std::vector<Node> const& before, std::vector<Node> const& after, std::vector<std::uint32_t> const& up,
                std::vector<std::uint32_t> const& down, Circuit const& circuit, Violations& v)
{
    for (std::uint32_t const id : circuit.stops)
        if (std::binary_search(down.begin(), down.end(), id) && !std::binary_search(up.begin(), up.end(), id))
            ++v.seenDownOnLoop;
    for (std::size_t i = 0; i < before.size(); ++i)
    {
        bool const isUp = std::binary_search(up.begin(), up.end(), before[i].id);
        bool const isDown = std::binary_search(down.begin(), down.end(), before[i].id);
        if ((isUp && after[i].share != 1.0f) || (!isUp && !isDown && after[i].share != before[i].share))
            ++v.shareNotKept;
    }
}

// The circuit checkers: revisits, short laps, nearest-first and skill
void CheckCircuit(Circuit const& circuit, std::vector<Node> const& nodes, Point const& anchor, Gatherer const& bot,
                  Violations& v)
{
    float const lapSeconds = circuit.lapMinutes * Planner::Goals::SECONDS_PER_MINUTE;
    for (std::uint32_t const id : circuit.stops)
    {
        Node const* node = FindNode(nodes, id);
        if (circuit.laps > 1 && lapSeconds < static_cast<float>(node->respawnSecs))
            ++v.revisit;
        Gather::SkillValue const* skill = bot.Find(node->skill);
        if (node->kind == Gather::StopKind::Object && (!skill || skill->value < node->required))
            ++v.aboveSkill;
    }
    if (lapSeconds < static_cast<float>(circuit.longestRespawnSecs) && circuit.laps != 1 && !circuit.stops.empty())
        ++v.shortLapRepeated;
    std::vector<Point> const points = PointsOf(nodes, circuit.stops);
    std::vector<std::uint32_t> walk(points.size());
    for (std::uint32_t i = 0; i < walk.size(); ++i)
        walk[i] = i;
    if (Planner::QuestPlan::PathYards(anchor, points, walk, anchor) > NearestFirstYards(anchor, points) + EPS_YARDS)
        ++v.longerThanNearest;
}

std::vector<Node> RandomField(std::mt19937& rng, Point const& anchor)
{
    std::uniform_int_distribution<int> count(0, 36);
    std::uniform_real_distribution<float> spread(-FIELD_YARDS / 2.0f, FIELD_YARDS / 2.0f);
    std::uniform_int_distribution<int> required(1, 320);
    std::uniform_int_distribution<int> respawnPick(0, 4);
    std::uniform_int_distribution<int> copper(0, 400);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    std::uint32_t const respawns[] = {60, 120, 300, 900, 1200};
    std::vector<Node> nodes;
    int const n = count(rng);
    for (int i = 0; i < n; ++i)
    {
        Node node = NodeAt(static_cast<std::uint32_t>(10 + i * 7), unit(rng) < 0.5f ? HERBALISM : MINING,
                           static_cast<std::uint32_t>(required(rng)), anchor.x + spread(rng), anchor.y + spread(rng),
                           respawns[respawnPick(rng)], unit(rng) < 0.3f ? unit(rng) : 1.0f,
                           static_cast<std::uint32_t>(copper(rng)));
        if (unit(rng) < 0.2f)
            node.risk.levelsAbove = unit(rng) * 6.0f;
        if (unit(rng) < 0.1f)
            node.risk.eliteShare = unit(rng);
        nodes.push_back(node);
    }
    return nodes;
}

void HandCases()
{
    // Pool share: a 90 % tin vein and an equal-chanced silver vein at one spot; the spot one of 10 in a mother of 3
    Check(Near(Gather::MemberShare({1, 90.0f, 90.0f, 1}), 0.9), "explicit member: its chance");
    Check(Near(Gather::MemberShare({1, 0.0f, 90.0f, 1}), 0.1), "equal member: the rest of the roll");
    Check(Near(Gather::MemberShare({2, 0.0f, 0.0f, 5}), 0.4), "equal pool: MaxLimit / members");
    Check(Near(Gather::MemberShare({8, 0.0f, 0.0f, 5}), 1.0), "a limit above the members: always up");
    Check(Near(Gather::MemberShare({0, 0.0f, 0.0f, 5}), 0.0), "a limit of 0 spawns nothing");
    std::vector<PoolLevel> const chain = {{1, 0.0f, 90.0f, 1}, {3, 0.0f, 0.0f, 10}};
    Check(Near(Gather::PoolShare(chain), 0.03), "the share multiplies up through the mother pool");
    Check(Near(Gather::PoolShare({}), 1.0), "outside a pool: 1");

    // A node's worth: the sale by need, the path's price above the vendor's, a listing's proceeds (WA7a) by need when
    // they are worth more than the path's use; a flush bot's use (its need below its exchange) outweighs a dearer sale
    Gatherer bot = BotWith(100, 100, 100);
    Node node = NodeAt(1, HERBALISM, 50, 100.0f, 0.0f, 300, 1.0f, 50);
    double const skillPoint = 0.25 * bot.rates.minuteValue * Planner::Goals::SKILLUP_MINUTES;  // green: 50 + 50
    Check(Near(Gather::NodeWorth(node, bot), 100.0 + skillPoint), "two units at 50 c plus a green skill point");
    node.yields[0].pathCopper = 80;
    Check(Near(Gather::NodeWorth(node, bot), 160.0 + skillPoint), "the path's price wins over the vendor's");
    node.yields[0].otherCopper = 200;
    Check(Near(Gather::NodeWorth(node, bot), 400.0 + skillPoint), "a listing's proceeds above the path's use count");
    Gatherer flush = bot;
    flush.rates.factor = 0.1f;
    Check(Near(Gather::NodeWorth(node, flush), 160.0 + skillPoint),
          "a flush bot keeps the path's use: 80 c at its exchange outweigh 200 c at a tenth");
    node.required = 150;
    Check(Gather::NodeWorth(node, bot) == 0.0, "a node above the skill is worth nothing");

    // Pass by: the better net, never the farther twin, never a refused place
    Node near = NodeAt(2, MINING, 50, 0.0f, 0.0f, 300, 1.0f, 100);
    Node far = near;
    far.id = 1;
    std::vector<Seen> seen = {{far, 400.0f}, {near, 50.0f}};
    std::size_t const pick = Gather::PassBy(seen, bot);
    Check(pick == 1, "pass by: the nearer of two equal nodes");
    Node deadly = near;
    deadly.id = 0;
    deadly.risk.levelsAbove = 40.0f;
    Check(Gather::PassBy({{deadly, 10.0f}}, bot) == Gather::NO_PICK, "pass by: a refused place is never taken");
    Node poor = NodeAt(3, MINING, 1, 0.0f, 0.0f, 300, 1.0f, 0);
    Check(Gather::PassBy({{poor, 2000.0f}}, BotWith(300, 300, 300)) == Gather::NO_PICK,
          "pass by: a grey node worth nothing is not worth a detour");

    // Skinning: a worthless grey hide is left, a good one taken after the fight with room
    Hide hide;
    hide.creatureLevel = 10;
    hide.yields = {{2318, 1.5, 0, 0, 0}};
    Check(!Gather::SkinPays(hide, BotWith(1, 1, 300), false, Slots(4)), "a worthless grey hide is not skinned");
    hide.yields[0].vendorCopper = 15;
    Check(Gather::SkinPays(hide, BotWith(1, 1, 300), false, Slots(4)), "a hide that sells is skinned");
    Check(!Gather::SkinPays(hide, BotWith(1, 1, 300), true, Slots(4)), "never in a fight");
    Check(!Gather::SkinPays(hide, BotWith(1, 1, 300), false, Slots(0)), "never without room");
    hide.creatureLevel = 40;
    Check(!Gather::SkinPays(hide, BotWith(1, 1, 100), false, Slots(4)), "never above the skill");

    // A circuit: a small square is walked once, a large ring at a fast pace laps
    Point const anchor{0.0f, 0.0f, 0.0f};
    std::vector<Node> square;
    for (std::uint32_t i = 0; i < 4; ++i)
        square.push_back(
            NodeAt(20 + i, HERBALISM, 50, (i & 1) ? 100.0f : -100.0f, (i & 2) ? 100.0f : -100.0f, 900, 1.0f, 60));
    Circuit const small = Gather::BuildCircuit(anchor, square, bot);
    Check(small.stops.size() == 4 && small.laps == 1 && small.once, "a small square: four stops, walked once");
    Check(small.lapYards < 1000.0f, "a small square: a short loop");
    std::vector<Node> ring;
    for (std::uint32_t i = 0; i < 16; ++i)
    {
        float const angle = static_cast<float>(i) * 0.3927f;
        ring.push_back(NodeAt(40 + i, MINING, 50, 300.0f * std::cos(angle), 300.0f * std::sin(angle), 120, 1.0f, 300));
    }
    Circuit const lap = Gather::BuildCircuit(anchor, ring, bot);
    Check(lap.stops.size() == 16 && lap.laps > 1 && !lap.once, "a wide ring of 2-minute nodes laps");
    Check(lap.longestRespawnSecs == 120, "the ring's longest respawn");
    Gatherer low = BotWith(10, 10, 10);
    Check(Gather::BuildCircuit(anchor, ring, low).stops.empty(), "no stop above the skill");
}

// The pass-by gate (WR13c): the cause of a pass, and a pass counted once per status by its last cause
void PassCases()
{
    using Gather::PassCause;
    Gatherer const maxed = BotWith(300, 300, 300);                    // at its maximum: no skill point to gain
    Node sells = NodeAt(10, HERBALISM, 1, 0.0f, 0.0f, 300, 1.0f, 5);  // 2 x 5 copper against 5 at the bot's feet
    Gather::Verdict const near = Gather::JudgeNode({sells, 4.0f}, maxed);
    Check(near.take && near.cause == PassCause::None && near.net > 0.0, "judge: a node that pays near is taken");
    Gather::Verdict const far = Gather::JudgeNode({sells, 2000.0f}, maxed);
    Check(!far.take && far.cause == PassCause::DetourTooLong, "judge: the same node far off is a detour too long");
    Node poor = NodeAt(11, HERBALISM, 1, 0.0f, 0.0f, 300, 1.0f, 0);
    Check(Gather::JudgeNode({poor, 4.0f}, maxed).cause == PassCause::NotWorthIt,
          "judge: a node worth nothing is not worth it, however near");
    Node deadly = sells;
    deadly.risk.levelsAbove = 15.0f;
    Check(Gather::JudgeNode({deadly, 4.0f}, maxed).cause == PassCause::TooDangerous,
          "judge: a node among creatures far above is too dangerous");
    Node high = NodeAt(12, MINING, 200, 0.0f, 0.0f, 300, 1.0f, 50);
    Gather::Verdict const above = Gather::JudgeNode({high, 4.0f}, BotWith(1, 1, 1));
    Check(!above.take && above.cause == PassCause::AboveSkill && !PassedByRule(above.cause),
          "judge: a node above the skill is no pass, counted above the skill");
    Gatherer herbalist = BotWith(1, 1, 1);
    herbalist.skills = {{HERBALISM, 1, 300}};
    Check(Gather::JudgeNode({high, 4.0f}, herbalist).cause == PassCause::None,
          "judge: control: a node of a skill the bot lacks has no cause");
    Check(Gather::JudgeNode({poor, 4.0f}, BotWith(1, 1, 1)).take, "judge: an orange node pays for its skill point");
    for (float const detour : {0.0f, 50.0f, 400.0f, 3000.0f})
    {
        Gather::Verdict const verdict = Gather::JudgeNode({sells, detour}, maxed);
        Check(verdict.take == (Gather::PassBy({{sells, detour}}, maxed) != Gather::NO_PICK),
              "judge: takes what the pass-by pick takes at " + std::to_string(detour) + " yd");
    }

    // PY21b: a node's detour is its way on foot, asked once per place
    std::array<float, 3> const here{0.0f, 0.0f, 0.0f};
    int asks = 0;
    auto const walking = [&asks](std::optional<float> walk)
    {
        return [&asks, walk]
        {
            ++asks;
            return walk;
        };
    };
    Gather::Passes ways;
    float const longWay = ways.WayExtra(21, HERBALISM, here, 64.0f, walking(839.0f));
    Check(longWay == 775.0f && asks == 1, "way: the excess of the way over the straight distance");
    Check(Gather::JudgeNode({sells, 2.0f * 4.0f}, maxed).take &&
              Gather::JudgeNode({sells, 2.0f * (64.0f + longWay)}, maxed).cause == PassCause::DetourTooLong,
          "way: a node at the end of a long way is a detour too long");
    float const noWay = ways.WayExtra(22, HERBALISM, here, 48.0f, walking(std::nullopt));
    Check(Gather::JudgeNode({sells, 48.0f + noWay}, maxed).cause == PassCause::DetourTooLong,
          "way: no way counts as too long");
    Check(ways.WayExtra(23, HERBALISM, here, 20.0f, walking(18.0f)) == 0.0f, "way: a way only adds");
    asks = 0;
    ways.Judge(21, {false, PassCause::DetourTooLong, -1.0}, 900.0f, HERBALISM);
    Check(ways.WayExtra(21, HERBALISM, {29.0f, 0.0f, 0.0f}, 35.0f, walking(40.0f)) == longWay && !asks,
          "way: kept while the bot is near where it asked");
    Check(ways.WayExtra(21, HERBALISM, {31.0f, 0.0f, 0.0f}, 33.0f, walking(40.0f)) == 7.0f && asks == 1,
          "way: asked again once the bot moved on");
    Gather::PassTally const waited = ways.Flush();
    Check(waited.WithinReach() == 1 && waited.Of(PassCause::DetourTooLong) == 1,
          "way: a target only asked about counts nothing");
    ways.WayExtra(21, HERBALISM, {31.0f, 0.0f, 0.0f}, 33.0f, walking(40.0f));
    Check(asks == 2, "way: asked again after the status");

    Hide hide;
    hide.creatureLevel = 10;
    hide.yields = {{2318, 1.5, 0, 15, 0}};
    Check(Gather::JudgeHide(hide, maxed, false, Slots(4)).take, "judge: a hide that sells is skinned");
    Gather::Verdict const fight = Gather::JudgeHide(hide, maxed, true, Slots(4));
    Check(!fight.take && fight.cause == PassCause::Fight, "judge: no hide in a fight, and no pass (judged after)");
    Check(Gather::JudgeHide(hide, maxed, false, Slots(0)).cause == PassCause::NoRoom, "judge: no room is no pass");
    Hide tough = hide;
    tough.creatureLevel = 60;
    Check(Gather::JudgeHide(tough, BotWith(1, 1, 1), false, Slots(4)).cause == PassCause::AboveSkill,
          "judge: a hide above the skill is no pass, counted above the skill");
    Check(Gather::JudgeHide(hide, herbalist, true, Slots(4)).cause == PassCause::None,
          "judge: control: a bot without skinning has no cause, in a fight too");
    hide.yields[0].vendorCopper = 0;
    Check(Gather::JudgeHide(hide, maxed, false, Slots(4)).cause == PassCause::NotWorthIt,
          "judge: a worthless hide is not worth it");
    hide.risk.levelsAbove = 15.0f;
    Check(Gather::JudgeHide(hide, maxed, false, Slots(4)).cause == PassCause::TooDangerous,
          "judge: a hide among creatures far above is too dangerous");

    auto const total = [](Gather::PassTally const& tally) { return tally.Passed(); };
    Gather::Verdict const pass{false, PassCause::NotWorthIt, -1.0};
    Gather::Verdict const pays{true, PassCause::None, 3.0};
    Gather::Passes passes;
    for (int look = 0; look < 5; ++look)
        passes.Judge(1, pass, 10.0f);
    passes.Judge(2, {false, PassCause::DetourTooLong, -1.0}, 90.0f);
    passes.Judge(2, {false, PassCause::TooDangerous, -1.0}, 90.0f);
    passes.Judge(3, pass, 30.0f);
    passes.Judge(3, pays, 12.0f);
    Gather::PassEntry const* taken = passes.Take(3);
    Check(taken && taken->net == 3.0 && taken->detourYards == 12.0f, "ring: the take reads its last judgment");
    Check(!passes.Take(3) && !passes.Take(1) && !passes.Take(99), "ring: a take once, only of a target let through");
    passes.Judge(3, pass, 40.0f);
    Gather::PassTally const first = passes.Flush();
    Check(total(first) == 2 && first.Of(PassCause::NotWorthIt) == 1 && first.Of(PassCause::TooDangerous) == 1,
          "ring: a pass judged often counts once, by its last cause; a take is no pass");
    Check(first.taken == 1 && first.WithinReach() == 3, "ring: within reach, the take counted as taken (WPC29d)");
    Check(total(passes.Flush()) == 0, "ring: a flush starts anew");
    for (std::uint64_t target = 1; target <= Gather::PASS_RING + 5; ++target)
        passes.Judge(target, pass, 10.0f);
    passes.Judge(Gather::PASS_RING + 5, pays, 10.0f);
    Check(total(passes.Flush()) == Gather::PASS_RING + 4, "ring: targets that leave the full ring are counted then");
    Gather::Passes none;
    none.Judge(7, pays, 5.0f);
    none.Judge(8, {}, 5.0f);
    Gather::PassTally const lets = none.Flush();
    Check(total(lets) == 0, "ring: what is let through or no pass counts no pass");
    Check(lets.Of(PassCause::None) == 1 && lets.WithinReach() == 1,
          "ring: let through and never taken counts untaken; a target not the bot's counts nothing (WPC29d)");
    // Economy EC7: a hide another skinned first is a race lost, judged again as not the bot's (GatherPassBy
    // ForgetSkinnedByOther): it counts nothing on the skinning line; control: the hide left as let through is untaken
    std::size_t const skinLine = Gather::PassLine(Gather::SKINNING);
    Gather::Passes race;
    race.Judge(13, pays, 0.0f, Gather::SKINNING);
    race.Judge(14, pays, 0.0f, Gather::SKINNING);
    race.Judge(13, Gather::Verdict{}, 0.0f, Gather::SKINNING);
    Gather::PassTally const raced = race.Flush();
    Check(raced.Of(PassCause::None) == 1 && raced.WithinReach() == 1 &&
              raced.lines[skinLine].Of(PassCause::None) == 1 && raced.lines[skinLine].WithinReach() == 1,
          "ring: a hide another skinned first counts nothing; the one left let through counts untaken (EC7)");
    Gather::Passes kept;
    kept.Judge(13, pays, 0.0f, Gather::SKINNING);
    kept.Judge(14, pays, 0.0f, Gather::SKINNING);
    Check(kept.Flush().lines[skinLine].Of(PassCause::None) == 2,
          "ring: control: both hides left as let through count untaken (EC7)");
    // Economy EC57: each target counted untaken has one trace row: those the ring pushes out and those it holds at the
    // flush are together causes[None]; a look keeps the first let-through and the nearest yards
    Gather::Passes traced;
    std::uint32_t rows = 0;
    for (std::uint64_t target = 1; target <= Gather::PASS_RING + 5; ++target)
        for (float const yards : {80.0f, 60.0f, 70.0f})
        {
            if (Gather::PassEntry const* out = traced.PushedOut(target); out && out->Untaken())
                ++rows;
            traced.Judge(target, target % 4 ? pays : pass, 10.0f, 0, 0, 0,
                         {static_cast<std::uint32_t>(target), yards, Gather::PassStep::Queued});
        }
    traced.Take(Gather::PASS_RING + 5);
    Gather::PassEntry const& seen = traced.ring[(traced.next + Gather::PASS_RING - 1) % Gather::PASS_RING];
    Check(seen.firstLet.yards == 80.0f && seen.nearestYards == 60.0f && seen.last.yards == 70.0f,
          "ring: a target keeps its first let-through, its nearest and its last look (EC57)");
    for (Gather::PassEntry const& entry : traced.ring)
        rows += entry.Untaken() ? 1 : 0;
    Check(rows > 0 && rows == traced.Flush().Of(PassCause::None), "ring: one trace per untaken target (EC57)");
    // Economy EC57: a node another took since it was let through, or that is gone, counts in its own cause; the bot's
    // own stop counts nothing; one that stands is untaken
    using Gather::PassFate;
    Check(Gather::FateOf(7, 5, true) == PassFate::TakenOther && Gather::FateOf(5, 5, false) == PassFate::OwnTake &&
              Gather::FateOf(0, 5, false) == PassFate::Gone && Gather::FateOf(0, 5, true) == PassFate::Stands,
          "fate: another's cast, the bot's own, gone without a taker, still there (EC57)");
    Check(Gather::FateOf(7, 5, false, 20000, 20000 + Gather::LEFT_MS) == PassFate::TakenOther &&
              Gather::FateOf(7, 5, false, 20000, 20001 + Gather::LEFT_MS) == PassFate::Stands &&
              Gather::FateOf(7, 5, true, 20000, 1000) == PassFate::TakenOther,
          "fate: a target another took after the bot had left it stays untaken (EC57)");
    Gather::Passes fates;
    for (std::uint64_t target = 1; target <= 5; ++target)
        fates.Judge(target, pays, 10.0f, Gather::HERBALISM);
    fates.Take(5);
    PassFate const fateOf[] = {PassFate::TakenOther, PassFate::Gone, PassFate::OwnTake, PassFate::Stands,
                               PassFate::TakenOther};
    for (std::size_t i = 0; i < std::size(fateOf); ++i)
        fates.ring[i].Settle(fateOf[i]);
    Gather::PassTally const settled = fates.Flush();
    Check(settled.Of(PassCause::Gone) == 2 && settled.Of(PassCause::None) == 1 && settled.taken == 1 &&
              settled.WithinReach() == 4 && settled.Passed() == 0,
          "fate: taken by another and gone are no untaken targets; a take stays a take (EC57)");
    // Economy EC57: a target in its approach at the status's end is counted once, by the status that ends with it
    auto const lookAt = [&pays](Gather::Passes& ring, std::uint64_t target, std::uint32_t ms)
    { ring.Judge(target, pays, 10.0f, Gather::MINING, 0, 0, {ms, 10.0f, Gather::PassStep::Fetched, 1}); };
    Gather::Passes cut;
    lookAt(cut, 1, 100000);
    lookAt(cut, 2, 90000);
    lookAt(cut, 3, 99000);
    Gather::PassTally const ended = cut.Flush(102000);
    Check(ended.Of(PassCause::None) == 1 && ended.WithinReach() == 1,
          "carry: only the target left before the end counts in the ended status (EC57)");
    Check(cut.Take(1) && !cut.Take(2), "carry: the target in its approach is taken in the next status (EC57)");
    Gather::PassTally const after = cut.Flush(120000);
    Check(after.taken == 1 && after.Of(PassCause::None) == 1 && after.WithinReach() == 2 &&
              cut.Flush(120000).WithinReach() == 0,
          "carry: each carried target counts once, taken or untaken (EC57)");
    // Economy EC57: a hide let through stays known after a fight's refusing look, so it is fetched from farther off
    Gather::Passes hides;
    hides.Judge(1, pays, 0.0f, Gather::SKINNING, 0, 0, {1000, 3.0f, Gather::PassStep::New, 1});
    hides.Judge(1, {false, PassCause::Fight, 0.0}, 0.0f, Gather::SKINNING, 0, 0, {2000, 3.0f});
    hides.Judge(2, {false, PassCause::NotWorthIt, 0.0}, 0.0f, Gather::SKINNING, 0, 0, {2000, 3.0f});
    Check(hides.LetIn(1) && !hides.LetIn(2) && !hides.LetIn(3), "hide: one let through is known until taken (EC57)");
    hides.Judge(1, pays, 0.0f, Gather::SKINNING, 0, 0, {9000, 30.0f});
    Check(hides.Take(1) && !hides.LetIn(1), "hide: after the fight it is taken, once (EC57)");
    Gather::Passes causes;
    causes.Judge(9, {false, PassCause::Fight, 0.0}, 0.0f);
    causes.Judge(9, pass, 0.0f);
    causes.Judge(10, {false, PassCause::Fight, 0.0}, 0.0f);
    causes.Judge(11, {false, PassCause::NoRoom, 0.0}, 0.0f);
    causes.Judge(12, {false, PassCause::AboveSkill, 0.0}, 0.0f);
    Check(!causes.Take(10) && !causes.Take(12), "ring: no take of a target held back by a fight or its skill");
    Gather::PassTally const byCause = causes.Flush();
    Check(byCause.Of(PassCause::NotWorthIt) == 1 && byCause.Of(PassCause::Fight) == 1 &&
              byCause.Of(PassCause::NoRoom) == 1 && byCause.Of(PassCause::AboveSkill) == 1 && total(byCause) == 1 &&
              byCause.WithinReach() == 4,
          "ring: a corpse judged after its fight counts by its last cause; fight, no room and above the skill count "
          "once each, no pass by the rule (WPC29d)");

    // Economy EC2b: the status by gathering line. A mining node above the skill counts on mining, a herb above it on
    // herbalism; a hide without room on skinning with the free slots of the line's first no-room judgement; the lines
    // sum to the totals, which stay as without the lines (the same ring judged without line gives the same tally)
    Node herbHigh = NodeAt(13, HERBALISM, 200, 0.0f, 0.0f, 300, 1.0f, 50);
    Gather::Verdict const mineAbove = Gather::JudgeNode({high, 4.0f}, BotWith(1, 1, 1));
    Gather::Verdict const herbAbove = Gather::JudgeNode({herbHigh, 4.0f}, BotWith(1, 300, 1));
    Gather::Verdict const herbTaken = Gather::JudgeNode({herbHigh, 4.0f}, BotWith(300, 1, 1));
    Gather::Verdict const noRoom = Gather::JudgeHide(hide, maxed, false, Slots(0));
    auto const judgeAll = [&](Gather::Passes& ring, bool lines)
    {
        auto const skillOf = [lines](std::uint16_t skill) { return lines ? skill : std::uint16_t{0}; };
        ring.Judge(20, mineAbove, 0.0f, skillOf(MINING));
        ring.Judge(21, herbAbove, 0.0f, skillOf(HERBALISM));
        ring.Judge(22, herbTaken, 4.0f, skillOf(HERBALISM));
        ring.Take(22);
        ring.Judge(23, pays, 5.0f, skillOf(HERBALISM));
        ring.Judge(24, noRoom, 0.0f, skillOf(SKINNING), 3);
        ring.Judge(25, noRoom, 0.0f, skillOf(SKINNING), 7);
        ring.Judge(26, pass, 10.0f, skillOf(MINING));
    };
    Gather::Passes withLines;
    judgeAll(withLines, true);
    Gather::PassTally const lined = withLines.Flush();
    Gather::Passes withoutLines;
    judgeAll(withoutLines, false);
    Gather::PassTally const plain = withoutLines.Flush();
    Gather::LinePasses const& herbs = lined.lines[Gather::PassLine(HERBALISM)];
    Gather::LinePasses const& ores = lined.lines[Gather::PassLine(MINING)];
    Gather::LinePasses const& skins = lined.lines[Gather::PassLine(SKINNING)];
    Check(mineAbove.cause == PassCause::AboveSkill && herbAbove.cause == PassCause::AboveSkill && herbTaken.take &&
              noRoom.cause == PassCause::NoRoom,
          "by line: the judges' causes (mining and herbalism above the skill, a herb at the skill taken, no room)");
    Check(ores.Of(PassCause::AboveSkill) == 1 && herbs.Of(PassCause::AboveSkill) == 1 && herbs.taken == 1 &&
              herbs.Of(PassCause::None) == 1 && skins.Of(PassCause::NoRoom) == 2 && skins.noRoomFree == 3 &&
              ores.Of(PassCause::NotWorthIt) == 1 && ores.noRoomFree < 0 && herbs.noRoomFree < 0,
          "by line: above the skill on its own line (mining, herbalism), the take and the untaken herb on herbalism, "
          "no room on skinning with the first judgement's free slots; control: a line without no room keeps none");
    std::uint32_t summed = 0;
    std::uint32_t summedUntaken = 0;
    for (Gather::LinePasses const& line : lined.lines)
    {
        summed += line.WithinReach();
        summedUntaken += line.Of(PassCause::None);
    }
    Check(summed == lined.WithinReach() && summedUntaken == lined.Of(PassCause::None) && lined.taken == herbs.taken,
          "by line: the lines sum to the status's totals");
    Check(plain.causes == lined.causes && plain.taken == lined.taken && plain.Passed() == lined.Passed() &&
              plain.WithinReach() == 7 && plain.lines[0].WithinReach() == 0 && plain.lines[2].noRoomFree < 0,
          "by line: the totals are the same without lines (a judge of no line counts only in them; the within_reach "
          "row unchanged)");
}

// Planner-4 PW17: height refuses a target only within reach on the ground (the game's reach is three-dimensional, the
// stack's INTERACTION_DISTANCE of 5.5 yd); a refusing look takes back an earlier let-through; the rows' hostile count
void HeightAndRefusalCases()
{
    using Gather::PassCause;
    constexpr float REACH = 5.5f;  // INTERACTION_DISTANCE, the figure LootObject::IsLootPossible passes
    Check(!Gather::HeightRefuses(40.0f, -3.7f, REACH, false), "height: 3.7 yd below at 40 yd is judged, not refused");
    Check(!Gather::HeightRefuses(1.0f, -3.7f, REACH, false),
          "height: 3.7 yd below at 1 yd is in reach (the old 3.5 yd limit refused it)");
    Check(Gather::HeightRefuses(1.0f, -7.0f, REACH, false), "height: 7 yd below at 1 yd is refused");
    Check(Gather::HeightRefuses(1.0f, 7.0f, REACH, false), "height: 7 yd above at 1 yd is refused too");
    Check(Gather::HeightRefuses(1.0f, -6.0f, REACH, false) && !Gather::HeightRefuses(1.0f, 5.4f, REACH, false),
          "height: the limit is the reach, 6 yd below refused, 5.4 yd above in reach");
    Check(!Gather::HeightRefuses(40.0f, -7.0f, REACH, false) && !Gather::HeightRefuses(5.6f, 9.0f, REACH, false),
          "height: a far target is judged at any height (beyond ground reach, 5.6 yd)");
    Check(Gather::HeightRefuses(REACH, 9.0f, REACH, false), "height: at the edge of ground reach it refuses");
    Check(!Gather::HeightRefuses(1.0f, -7.0f, REACH, true), "height: a chest the chest rule took is never refused");

    Gather::Verdict const pays{true, PassCause::None, 3.0};
    Gather::Verdict const danger{false, PassCause::TooDangerous, -1.0};
    Gather::Passes ring;
    ring.Judge(1, pays, 10.0f, HERBALISM, 0, 0);
    ring.Judge(1, danger, 10.0f, HERBALISM, 0, 3);
    Check(!ring.Take(1), "refused: a target let through and then refused at a later look gives no take");
    ring.Judge(1, pays, 8.0f, HERBALISM, 0, 1);
    Gather::PassEntry const* again = ring.Take(1);
    Check(again && again->hostiles == 1 && again->detourYards == 8.0f,
          "refused: let through again (it became worth it), the take reads that look and its hostile count");
    ring.Judge(2, danger, 20.0f, HERBALISM, 0, 4);
    ring.Judge(2, danger, 20.0f, HERBALISM, 0, 3);
    ring.Judge(3, {}, 20.0f, 0, 0, 9);
    Gather::PassTally const tally = ring.Flush();
    Check(tally.hostiles == 3 && tally.Of(PassCause::TooDangerous) == 1 && tally.taken == 1,
          "hostiles: the status keeps the most a counted target had at its last look; a target not the bot's adds "
          "none");

    // A node refused for height within its reach stays refused for the status (PW17 review): the bot stood under it
    Gather::Passes ledge;
    ledge.Judge(5, pays, 30.0f, HERBALISM, 0, 0);  // seen from afar: a take, walked to
    ledge.Unreachable(5, HERBALISM);               // under it: out of reach above
    Check(!ledge.Take(5), "ledge: refused under it, the far look's let-through is taken back");
    Gather::PassEntry const& far = ledge.Judge(5, pays, 6.0f, HERBALISM, 0, 0);  // the next scan, a step farther off
    Check(!far.admitted && !ledge.Take(5),
          "ledge: a later far look's take does not let it through again (no walk back)");
    ledge.Unreachable(6, HERBALISM);  // refused under it at the first look
    Check(!ledge.Judge(6, pays, 6.0f, HERBALISM, 0, 0).admitted, "ledge: refused at the first look, refused after too");
    Check(ledge.Judge(7, pays, 40.0f, HERBALISM, 0, 0).admitted && ledge.Take(7),
          "ledge: another node far off is still taken");
    ledge.Judge(8, pays, 10.0f, HERBALISM, 0, 0);
    ledge.Take(8);
    ledge.Unreachable(8, HERBALISM);
    Gather::PassTally const ledgeTally = ledge.Flush();
    Check(ledgeTally.taken == 2 && ledgeTally.WithinReach() == 2,
          "ledge: a taken node stays taken; a node refused for height counts nothing (not the bot's)");
    Check(ledge.Judge(5, pays, 30.0f, HERBALISM, 0, 0).admitted && ledge.Take(5),
          "ledge: a new status forgets the refusal (the bot may come to it from another side)");
}

void Search()
{
    std::mt19937 rng(SEED);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    std::uniform_int_distribution<int> skillPick(0, 320);
    Violations v;
    Violations control;
    int circuits = 0;
    int onceCircuits = 0;
    int lapCircuits = 0;
    int picks = 0;
    int noPicks = 0;
    int skins = 0;
    int leaves = 0;
    int pools = 0;
    int sighted = 0;
    for (int world = 0; world < WORLDS; ++world)
    {
        Point const anchor{unit(rng) * 500.0f, unit(rng) * 500.0f, 0.0f};
        Gatherer bot = BotWith(static_cast<std::uint32_t>(skillPick(rng)), static_cast<std::uint32_t>(skillPick(rng)),
                               static_cast<std::uint32_t>(skillPick(rng)));
        bot.rates.runSpeed = unit(rng) < 0.5f ? 7.0f : 14.0f;
        bot.rates.factor = 0.5f + unit(rng) * 2.0f;
        std::vector<Node> const nodes = RandomField(rng, anchor);

        // The circuit: invariants, determinism, independence of the input order
        Circuit const circuit = Gather::BuildCircuit(anchor, nodes, bot);
        CheckCircuit(circuit, nodes, anchor, bot, v);
        std::vector<Node> shuffled = nodes;
        std::shuffle(shuffled.begin(), shuffled.end(), rng);
        Circuit const again = Gather::BuildCircuit(anchor, shuffled, bot);
        if (again.stops != circuit.stops || again.laps != circuit.laps || !Near(again.lapYards, circuit.lapYards))
            ++v.nondeterministic;
        if (circuit.stops.size() >= 2)
        {
            ++circuits;
            circuit.once ? ++onceCircuits : ++lapCircuits;
            // Controls: the same stops in a random order, and laps repeated whatever the respawn
            Circuit scrambled = circuit;
            std::shuffle(scrambled.stops.begin(), scrambled.stops.end(), rng);
            Circuit always = circuit;
            always.laps = std::max<std::uint32_t>(2, circuit.laps);
            CheckCircuit(scrambled, nodes, anchor, bot, control);
            CheckCircuit(always, nodes, anchor, bot, control);
        }

        // What the bot sees and remembers (WR13d): a random part of the nodes seen up, another seen empty or taken
        std::vector<std::uint32_t> up;
        std::vector<std::uint32_t> down;
        for (Node const& node : nodes)
        {
            float const roll = unit(rng);
            if (roll < 0.25f)
                up.push_back(node.id);
            else if (roll < 0.6f)
                down.push_back(node.id);
        }
        if (!down.empty() && unit(rng) < 0.3f)
            up.push_back(down.front());  // a point in both: seen up now
        std::sort(up.begin(), up.end());
        std::sort(down.begin(), down.end());
        std::vector<Node> seenNodes = nodes;
        Gather::ApplySight(seenNodes, up, down);
        Circuit const seenCircuit = Gather::BuildCircuit(anchor, seenNodes, bot);
        CheckCircuit(seenCircuit, seenNodes, anchor, bot, v);
        CheckSight(nodes, seenNodes, up, down, seenCircuit, v);
        sighted += seenCircuit.stops.empty() ? 0 : 1;
        // Controls: the plan blind to what is seen, and the two sets swapped
        CheckSight(nodes, nodes, up, down, circuit, control);
        std::vector<Node> swapped = nodes;
        Gather::ApplySight(swapped, down, up);
        CheckSight(nodes, swapped, up, down, Gather::BuildCircuit(anchor, swapped, bot), control);

        // Pass by: the pick against its farther and its more dangerous twin (a lower id, so ties would favour it)
        std::vector<Seen> seen;
        for (Node const& node : nodes)
            if (seen.size() < 6)
                seen.push_back({node, unit(rng) * 300.0f});
        std::size_t const pick = Gather::PassBy(seen, bot);
        if (pick == Gather::NO_PICK)
            ++noPicks;
        else
        {
            ++picks;
            Gather::SkillValue const* skill = bot.Find(seen[pick].node.skill);
            if (!skill || skill->value < seen[pick].node.required)
                ++v.aboveSkill;
            Seen farther = seen[pick];
            farther.node.id = 0;
            farther.detourYards += 1.0f + unit(rng) * 200.0f;
            Seen riskier = seen[pick];
            riskier.node.id = 0;
            riskier.node.risk.levelsAbove += 0.5f + unit(rng) * 3.0f;
            for (int twin = 0; twin < 2; ++twin)
            {
                std::vector<Seen> withTwin = seen;
                withTwin.push_back(twin ? riskier : farther);
                std::size_t const again = Gather::PassBy(withTwin, bot);
                if (again == withTwin.size() - 1)
                    ++(twin ? v.riskierPreferred : v.fartherPreferred);
                // Control: a pick by the lowest id among positive nets takes the twin
                std::size_t byId = Gather::NO_PICK;
                for (std::size_t i = 0; i < withTwin.size(); ++i)
                    if (Gather::Net(withTwin[i], bot) > 0.0 &&
                        (byId == Gather::NO_PICK || withTwin[i].node.id < withTwin[byId].node.id))
                        byId = i;
                if (byId == withTwin.size() - 1)
                    ++(twin ? control.riskierPreferred : control.fartherPreferred);
            }
        }

        // Skinning: a worthless hide (no price, a grey level for the bot) is never skinned
        Hide hide;
        hide.creatureLevel = static_cast<std::uint32_t>(1 + skillPick(rng) % 80);
        std::uint32_t const price = unit(rng) < 0.4f ? 0u : static_cast<std::uint32_t>(unit(rng) * 500.0f);
        hide.yields = {{4304, 1.0 + unit(rng), 0, price, 0}};
        bool const skin = Gather::SkinPays(hide, bot, unit(rng) < 0.1f, Slots(unit(rng) < 0.1f ? 0u : 3u));
        skin ? ++skins : ++leaves;
        Gather::SkillValue const* skinning = bot.Find(SKINNING);
        std::uint32_t const skinValue = skinning ? skinning->value : 0;
        std::uint32_t const skinNeed = SkillPath::SkinRequirement(hide.creatureLevel);
        bool const grey = SkillPath::GatherChancePerMille(skinValue, skinNeed, SKINNING, bot.server) <= 0;
        bool const worthless = price == 0 && grey;
        if (skin && worthless)
            ++v.worthlessSkinned;
        if (skin && (!skinning || skinValue < skinNeed))
            ++v.aboveSkill;
        // Control: skinning whatever the skill allows takes worthless hides
        if (worthless && skinning && skinValue >= skinNeed)
            ++control.worthlessSkinned;

        // Pool shares: within [0, 1], their sum within the limit, an added equal member never raises a share
        std::uint32_t const limit = static_cast<std::uint32_t>(skillPick(rng) % 6);
        std::uint32_t const equal = static_cast<std::uint32_t>(skillPick(rng) % 8);
        std::vector<float> chances;
        float explicitSum = 0.0f;
        for (int i = skillPick(rng) % 3; i > 0; --i)
        {
            float const chance = unit(rng) * (100.0f - explicitSum);
            chances.push_back(chance);
            explicitSum += chance;
        }
        double sum = 0.0;
        for (float const chance : chances)
            sum += Gather::MemberShare({limit, chance, explicitSum, equal});
        float const equalShare = Gather::MemberShare({limit, 0.0f, explicitSum, equal});
        sum += equalShare * equal;
        if (sum > std::max(1.0, static_cast<double>(limit)) + 1e-5 || equalShare < 0.0f || equalShare > 1.0f ||
            (equal && Gather::MemberShare({limit, 0.0f, explicitSum, equal + 1}) > equalShare + 1e-6f))
            ++v.poolOverLimit;
        ++pools;
    }

    std::cout << "search: " << WORLDS << " worlds (seed " << SEED << "), " << circuits << " circuits of 2+ stops ("
              << onceCircuits << " walked once, " << lapCircuits << " lapped), pass-by " << picks << " picks / "
              << noPicks << " none, skinning " << skins << " skinned / " << leaves << " left, " << pools << " pools, "
              << sighted << " sighted circuits\n";
    Check(circuits > 0 && onceCircuits > 0 && lapCircuits > 0, "the search builds circuits walked once and lapped");
    Check(picks > 0 && noPicks > 0 && skins > 0 && leaves > 0, "the search picks and refuses, skins and leaves");
    Check(v.revisit == 0, "no spawn revisited before its respawn: " + std::to_string(v.revisit));
    Check(v.shortLapRepeated == 0,
          "a lap shorter than its respawn is walked once: " + std::to_string(v.shortLapRepeated));
    Check(v.longerThanNearest == 0, "no loop longer than nearest-first: " + std::to_string(v.longerThanNearest));
    Check(v.aboveSkill == 0, "no node above the skill: " + std::to_string(v.aboveSkill));
    Check(v.fartherPreferred == 0, "a farther node never preferred: " + std::to_string(v.fartherPreferred));
    Check(v.riskierPreferred == 0, "a more dangerous node never preferred: " + std::to_string(v.riskierPreferred));
    Check(v.worthlessSkinned == 0, "no worthless hide skinned: " + std::to_string(v.worthlessSkinned));
    Check(v.poolOverLimit == 0, "pool shares within their limit: " + std::to_string(v.poolOverLimit));
    Check(v.nondeterministic == 0, "deterministic and order-free: " + std::to_string(v.nondeterministic));
    Check(sighted > 0, "the search builds circuits from what the bot sees");
    Check(v.seenDownOnLoop == 0, "no stop seen empty or taken on the loop: " + std::to_string(v.seenDownOnLoop));
    Check(v.shareNotKept == 0, "seen up counts 1, unseen keeps its share: " + std::to_string(v.shareNotKept));
    std::cout << "controls: random order " << control.longerThanNearest << ", laps always " << control.revisit << "/"
              << control.shortLapRepeated << ", pick by id " << control.fartherPreferred << "/"
              << control.riskierPreferred << ", skin by skill " << control.worthlessSkinned << ", blind plan "
              << control.seenDownOnLoop << ", sets swapped " << control.shareNotKept << '\n';
    Check(control.longerThanNearest > 0, "control: a random order is caught");
    Check(control.revisit > 0 && control.shortLapRepeated > 0, "control: laps always repeated are caught");
    Check(control.fartherPreferred > 0 && control.riskierPreferred > 0, "control: a pick by id is caught");
    Check(control.worthlessSkinned > 0, "control: skinning by skill alone is caught");
    Check(control.seenDownOnLoop > 0, "control: a plan blind to what is seen is caught");
    Check(control.shareNotKept > 0, "control: the up and down sets swapped are caught");
}

// Creature stops (WR20b): the rule's stated margins, by hand (Materials::FightRefused's), so the checker does not
// call the rule it checks
constexpr std::uint32_t CREATURE_SEED = 20261125;
constexpr int CREATURE_WORLDS = 800;
constexpr std::uint8_t ALLIANCE = 1;
constexpr std::uint8_t HORDE = 2;
constexpr std::uint32_t LINEN = 2589;
constexpr std::uint32_t WOOL = 2592;
constexpr std::uint32_t SILK = 4306;
constexpr std::uint32_t LIGHT_LEATHER = 2318;
constexpr std::uint32_t MEDIUM_LEATHER = 2319;
constexpr std::uint32_t HEAVY_LEATHER = 4234;
constexpr std::uint32_t BOAR_MEAT = 769;
constexpr std::uint32_t WOLF_MEAT = 2672;
constexpr std::uint32_t GREY_LOOT = 4865;
constexpr std::uint32_t COPPER_ORE = 2770;

using Gather::Camp;
using Gather::StopKind;

Gatherer FighterWith(std::uint32_t level, std::uint32_t herb, std::uint32_t skin, bool shortOfGold)
{
    Gatherer bot = BotWith(herb, 0, skin);
    bot.level = level;
    bot.side = ALLIANCE;
    bot.shortOfGold = shortOfGold;
    return bot;
}

Node CreatureAt(std::uint32_t id, float x, float y, std::uint32_t minLevel, std::uint32_t maxLevel, float xp,
                std::vector<Yield> loot, std::vector<Yield> hide = {}, double coins = 20.0)
{
    Node node;
    node.kind = StopKind::Creature;
    node.id = id;
    node.at = {x, y, 0.0f};
    node.respawnSecs = 300;
    node.yields = std::move(loot);
    node.creature = {minLevel, maxLevel, 0.0f, 0, xp, coins, std::move(hide)};
    return node;
}

std::uint32_t TopLevel(Node const& node) { return std::max(node.creature.minLevel, node.creature.maxLevel); }

bool MayFightByHand(Node const& node, Gatherer const& bot)
{
    std::uint32_t const level = std::max<std::uint32_t>(bot.level, 1);
    if (node.creature.friendlyTo & bot.side)
        return false;
    if (TopLevel(node) > level + Materials::FIGHT_LEVELS_ABOVE)
        return false;
    return !(node.creature.eliteShare >= Materials::ELITE_SHARE_REFUSED && bot.rates.groupSize <= 1 &&
             TopLevel(node) + Materials::ELITE_LEVELS_BELOW > level);
}

bool CanSkinByHand(Node const& node, Gatherer const& bot)
{
    Gather::SkillValue const* skin = bot.Find(SKINNING);
    return skin && skin->value >= SkillPath::SkinRequirement(TopLevel(node));
}

bool AnyWanted(std::vector<Yield> const& yields)
{
    return std::any_of(yields.begin(), yields.end(),
                       [](Yield const& yield) { return yield.perNode > 0.0 && yield.pathCopper > 0; });
}

// Lenient on purpose: a hide at the skill counts as wanted even where it does not pay
bool WantedByHand(Node const& node, Gatherer const& bot)
{
    return AnyWanted(node.yields) || (CanSkinByHand(node, bot) && AnyWanted(node.creature.hide));
}

struct CreatureViolations
{
    int wantsNothing = 0;     // a creature stop for a bot that wants nothing from them and has gold enough
    int mayNotFight = 0;      // a creature stop above the margin, an elite near the level alone, a friendly one
    int hideCounted = 0;      // a hide counted (worth, minutes or the option) without the skill
    int lessRanksHigher = 0;  // more of a wanted material ranked lower
    int riskierRanksHigher = 0;
    int nondeterministic = 0;
    int duplicateStop = 0;
};

void CheckCreatureCircuit(Circuit const& circuit, std::vector<Node> const& nodes, Gatherer const& bot,
                          CreatureViolations& v)
{
    bool anyCreature = false;
    bool anyWanted = false;
    for (std::uint32_t const key : circuit.stops)
    {
        Node const* node = FindNode(nodes, key);
        if (node->kind != StopKind::Creature)
            continue;
        anyCreature = true;
        anyWanted = anyWanted || WantedByHand(*node, bot);
        if (!MayFightByHand(*node, bot))
            ++v.mayNotFight;
    }
    if (anyCreature && !anyWanted && !bot.shortOfGold)
        ++v.wantsNothing;
    std::vector<std::uint32_t> keys = circuit.stops;
    std::sort(keys.begin(), keys.end());
    if (std::adjacent_find(keys.begin(), keys.end()) != keys.end())
        ++v.duplicateStop;
}

// The worth, minutes and option by `rule` against the hide-stripped stops by `real`, for the stops `real` cannot skin
int HideCounted(Circuit const& circuit, std::vector<Node> const& nodes, Gatherer const& rule, Gatherer const& real)
{
    std::vector<Node> stripped = nodes;
    for (Node& node : stripped)
        if (node.kind == StopKind::Creature && !CanSkinByHand(node, real))
            node.creature.hide.clear();
    int counted = 0;
    for (std::size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].kind == StopKind::Creature && !CanSkinByHand(nodes[i], real) &&
            (!Near(Gather::NodeWorth(nodes[i], rule), Gather::NodeWorth(stripped[i], real)) ||
             !Near(Gather::StopMinutes(nodes[i], rule), Gather::StopMinutes(stripped[i], real))))
            ++counted;
    Planner::Goals::GatherNode const a = Gather::CircuitOption(circuit, nodes, rule, 0);
    Planner::Goals::GatherNode const b = Gather::CircuitOption(circuit, stripped, real, 0);
    if (!Near(a.copperWorth, b.copperWorth) || !Near(a.itemWorth, b.itemWorth) || !Near(a.skillPoints, b.skillPoints))
        ++counted;
    return counted;
}

// a below b beyond rounding; nothing is below a refused rate
bool Below(double a, double b) { return b != Gather::REFUSED && a < b - 1e-9 * std::max(1.0, std::abs(b)); }

Yield* WantedLoot(Node& node)
{
    for (Yield& yield : node.yields)
        if (yield.pathCopper > 0 && yield.perNode > 0.0)
            return &yield;
    return nullptr;
}

struct CreatureWorld
{
    Gatherer bot;
    std::vector<Camp> camps;
    std::vector<Node> nodes;  // the camps' spawns and some herbs, ids overlapping on purpose
};

CreatureWorld RandomCreatureWorld(std::mt19937& rng)
{
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    std::uniform_int_distribution<int> levelPick(1, 80);
    std::uniform_int_distribution<int> skillPick(1, 300);
    std::uniform_int_distribution<int> kindsPick(1, 4);
    std::uniform_int_distribution<int> spawnsPick(1, 8);
    std::uniform_int_distribution<int> offset(-8, 6);
    std::uniform_int_distribution<int> respawnPick(0, 3);
    std::uint32_t const respawns[] = {60, 120, 300, 600};
    CreatureWorld world;
    std::uint32_t const level = static_cast<std::uint32_t>(levelPick(rng));
    world.bot = FighterWith(level, unit(rng) < 0.3f ? static_cast<std::uint32_t>(skillPick(rng)) : 0u,
                            unit(rng) < 0.5f ? static_cast<std::uint32_t>(skillPick(rng)) : 0u, unit(rng) < 0.3f);
    world.bot.side = unit(rng) < 0.5f ? ALLIANCE : HORDE;
    world.bot.rates.factor = 0.5f + unit(rng) * 2.0f;
    world.bot.rates.minuteValue = 5.0f + unit(rng) * 60.0f;
    world.bot.rates.runSpeed = 7.0f;
    world.bot.rates.groupSize = unit(rng) < 0.8f ? 1 : static_cast<std::uint8_t>(2 + unit(rng) * 3.0f);
    int const kinds = kindsPick(rng);
    for (int k = 0; k < kinds; ++k)
    {
        Camp camp;
        camp.anchor = {unit(rng) * 1500.0f, unit(rng) * 1500.0f, 0.0f};
        camp.spacingYards = 20.0f + unit(rng) * 60.0f;
        std::uint32_t const minLevel =
            static_cast<std::uint32_t>(std::clamp(static_cast<int>(level) + offset(rng), 1, 83));
        std::uint32_t const maxLevel = minLevel + static_cast<std::uint32_t>(unit(rng) * 2.99f);
        std::vector<Yield> loot;
        if (unit(rng) < 0.4f)
            loot.push_back({LINEN + static_cast<std::uint32_t>(k), 0.05 + unit(rng) * 0.55,
                            10u + static_cast<std::uint32_t>(unit(rng) * 110.0f),
                            5u + static_cast<std::uint32_t>(unit(rng) * 25.0f), 0});
        if (unit(rng) < 0.7f)
            loot.push_back({GREY_LOOT + static_cast<std::uint32_t>(k), 0.2 + unit(rng) * 0.8, 0,
                            1u + static_cast<std::uint32_t>(unit(rng) * 100.0f), 0});
        std::vector<Yield> hide;
        if (unit(rng) < 0.5f)
            hide.push_back({LIGHT_LEATHER + static_cast<std::uint32_t>(k), 1.0,
                            unit(rng) < 0.3f ? 20u + static_cast<std::uint32_t>(unit(rng) * 60.0f) : 0u,
                            5u + static_cast<std::uint32_t>(unit(rng) * 55.0f), 0});
        Node kind = CreatureAt(0, 0.0f, 0.0f, minLevel, maxLevel, unit(rng) * 400.0f, loot, hide, unit(rng) * 150.0);
        if (unit(rng) < 0.15f)
            kind.creature.eliteShare = 0.3f + unit(rng) * 0.7f;
        if (unit(rng) < 0.1f)
            kind.creature.friendlyTo = static_cast<std::uint8_t>(1 + static_cast<int>(unit(rng) * 2.99f));
        kind.risk.levelsAbove = std::max(0.0f, static_cast<float>(maxLevel) - static_cast<float>(level));
        if (unit(rng) < 0.2f)
            kind.risk.deathsPerHour = unit(rng) * 0.5f;
        kind.respawnSecs = respawns[respawnPick(rng)];
        int const spawns = spawnsPick(rng);
        for (int i = 0; i < spawns; ++i)
        {
            Node spawn = kind;
            spawn.id = static_cast<std::uint32_t>(10 + i * 7 + k * 100);
            spawn.at = {camp.anchor.x + (unit(rng) - 0.5f) * 300.0f, camp.anchor.y + (unit(rng) - 0.5f) * 300.0f, 0.0f};
            world.nodes.push_back(spawn);
        }
        kind.id = static_cast<std::uint32_t>(10 + k * 100);
        camp.creature = kind;
        world.camps.push_back(camp);
    }
    std::vector<Node> herbs = RandomField(rng, world.camps.front().anchor);
    herbs.resize(std::min<std::size_t>(herbs.size(), 8));
    world.nodes.insert(world.nodes.end(), herbs.begin(), herbs.end());
    return world;
}

bool SameCircuit(Circuit const& a, Circuit const& b)
{
    return a.stops == b.stops && a.laps == b.laps && Near(a.lapYards, b.lapYards);
}

// The pick by the lowest key among camps the rule does not refuse (the twin carries the lowest key)
std::size_t PickByKey(std::vector<Camp> const& camps, Gatherer const& bot)
{
    std::size_t pick = Gather::NO_PICK;
    for (std::size_t i = 0; i < camps.size(); ++i)
        if (Gather::WeighCamp(camps[i], bot).rate != Gather::REFUSED &&
            (pick == Gather::NO_PICK || Gather::Key(camps[i].creature) < Gather::Key(camps[pick].creature)))
            pick = i;
    return pick;
}

void CreatureSearch()
{
    std::mt19937 rng(CREATURE_SEED);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    CreatureViolations v;
    CreatureViolations control;
    Violations circuitV;
    Violations circuitControl;
    int creatureCircuits = 0;
    int mixed = 0;
    int gatedRich = 0;
    int skinnedStops = 0;
    int unskilledHides = 0;
    int picks = 0;
    int refusedCamps = 0;
    int wantedTwins = 0;
    int riskyTwins = 0;
    for (int w = 0; w < CREATURE_WORLDS; ++w)
    {
        CreatureWorld const world = RandomCreatureWorld(rng);
        Gatherer const& bot = world.bot;
        std::size_t const pick = Gather::PickCamp(world.camps, bot);
        Point const anchor = world.camps[pick == Gather::NO_PICK ? 0 : pick].anchor;

        // The circuit: the gate, the fight, the hide, the respawn, determinism
        Circuit const circuit = Gather::BuildCircuit(anchor, world.nodes, bot);
        CheckCircuit(circuit, world.nodes, anchor, bot, circuitV);
        CheckCreatureCircuit(circuit, world.nodes, bot, v);
        v.hideCounted += HideCounted(circuit, world.nodes, bot, bot);
        bool hasCreature = false;
        bool hasNode = false;
        for (std::uint32_t const key : circuit.stops)
        {
            Node const* node = FindNode(world.nodes, key);
            (Gather::IsCreatureStop(key) ? hasCreature : hasNode) = true;
            skinnedStops += Gather::Skins(*node, bot) ? 1 : 0;
        }
        creatureCircuits += hasCreature ? 1 : 0;
        mixed += hasCreature && hasNode ? 1 : 0;
        for (Node const& node : world.nodes)
            unskilledHides +=
                node.kind == StopKind::Creature && !node.creature.hide.empty() && !CanSkinByHand(node, bot);
        std::vector<Node> shuffled = world.nodes;
        std::shuffle(shuffled.begin(), shuffled.end(), rng);
        if (!SameCircuit(Gather::BuildCircuit(anchor, world.nodes, bot), circuit) ||
            !SameCircuit(Gather::BuildCircuit(anchor, shuffled, bot), circuit))
            ++v.nondeterministic;

        // Controls: the gate always open, a bot that thinks itself stronger, skinning at any level, laps always
        // repeated, a circuit over the input's first half
        Gatherer open = bot;
        open.shortOfGold = true;
        CreatureViolations gate;
        CheckCreatureCircuit(Gather::BuildCircuit(anchor, world.nodes, open), world.nodes, bot, gate);
        control.wantsNothing += gate.wantsNothing;
        gatedRich += gate.wantsNothing;
        Gatherer strong = bot;
        strong.level += 10;
        strong.rates.groupSize = 5;
        strong.side = 0;
        CheckCreatureCircuit(Gather::BuildCircuit(anchor, world.nodes, strong), world.nodes, bot, control);
        Gatherer skinner = bot;
        skinner.skills = {{SKINNING, 300, 300}};
        control.hideCounted += HideCounted(circuit, world.nodes, skinner, bot);
        if (hasCreature && circuit.once)
        {
            Circuit always = circuit;
            always.laps = std::max<std::uint32_t>(2, circuit.laps);
            CheckCircuit(always, world.nodes, anchor, bot, circuitControl);
        }
        std::size_t const half = world.nodes.size() / 2;
        std::vector<Node> const firstHalf(world.nodes.begin(), world.nodes.begin() + static_cast<std::ptrdiff_t>(half));
        std::vector<Node> const shuffledHalf(shuffled.begin(), shuffled.begin() + static_cast<std::ptrdiff_t>(half));
        if (!SameCircuit(Gather::BuildCircuit(anchor, firstHalf, bot), Gather::BuildCircuit(anchor, shuffledHalf, bot)))
            ++control.nondeterministic;

        // Camps: each against its twin with more of a wanted material and its more dangerous twin
        for (Camp const& camp : world.camps)
        {
            double const rate = Gather::WeighCamp(camp, bot).rate;
            refusedCamps += rate == Gather::REFUSED ? 1 : 0;
            Camp more = camp;
            if (Yield* wanted = WantedLoot(more.creature))
                wanted->perNode += 0.05 + unit(rng) * 0.5;
            else
                more.creature.yields.push_back({LINEN, 0.05 + unit(rng) * 0.5, 30, 13, 0});
            if (Below(Gather::WeighCamp(more, bot).rate, rate))
                ++v.lessRanksHigher;
            Camp riskier = camp;
            riskier.creature.risk.levelsAbove =
                std::max(riskier.creature.risk.levelsAbove, 0.0f) + 0.5f + unit(rng) * 3;
            riskier.creature.risk.deathsPerHour += unit(rng) * 0.5f;
            riskier.creature.creature.eliteShare =
                std::min(1.0f, riskier.creature.creature.eliteShare + 0.05f + unit(rng) * 0.3f);
            if (Below(rate, Gather::WeighCamp(riskier, bot).rate))
                ++v.riskierRanksHigher;
        }
        if (pick == Gather::NO_PICK)
            continue;
        ++picks;
        Camp const& picked = world.camps[pick];
        Camp less = picked;
        less.creature.id = 0;  // the lowest key: a tie would favour the twin
        if (Yield* wanted = WantedLoot(less.creature))
        {
            ++wantedTwins;
            wanted->perNode *= 0.5;
            std::vector<Camp> withTwin = world.camps;
            withTwin.push_back(less);
            if (Gather::PickCamp(withTwin, bot) == withTwin.size() - 1)
                ++v.lessRanksHigher;
            if (PickByKey(withTwin, bot) == withTwin.size() - 1)
                ++control.lessRanksHigher;
        }
        Camp riskier = picked;
        riskier.creature.id = 0;
        riskier.creature.risk.levelsAbove = std::max(riskier.creature.risk.levelsAbove, 0.0f) + 0.5f + unit(rng) * 3;
        riskier.creature.creature.eliteShare =
            std::min(1.0f, riskier.creature.creature.eliteShare + 0.05f + unit(rng) * 0.3f);
        std::vector<Camp> withTwin = world.camps;
        withTwin.push_back(riskier);
        ++riskyTwins;
        if (Gather::PickCamp(withTwin, bot) == withTwin.size() - 1)
            ++v.riskierRanksHigher;
        if (PickByKey(withTwin, bot) == withTwin.size() - 1)
            ++control.riskierRanksHigher;
    }

    std::cout << "creature search: " << CREATURE_WORLDS << " worlds (seed " << CREATURE_SEED << "), "
              << creatureCircuits << " circuits with kills (" << mixed << " with nodes too), " << skinnedStops
              << " skinned stops, " << unskilledHides << " hides without the skill, " << picks << " camps picked, "
              << refusedCamps << " camps refused, twins " << wantedTwins << " wanted / " << riskyTwins << " riskier\n";
    Check(creatureCircuits > 0 && mixed > 0 && skinnedStops > 0 && unskilledHides > 0,
          "the creature search builds circuits with kills, mixed ones and skins, and meets hides without the skill");
    Check(picks > 0 && refusedCamps > 0 && wantedTwins > 0 && gatedRich > 0,
          "the creature search picks and refuses camps and meets bots the gate holds back");
    Check(v.wantsNothing == 0,
          "no creature circuit for a bot that wants nothing and has gold enough: " + std::to_string(v.wantsNothing));
    Check(v.lessRanksHigher == 0,
          "more of a wanted material never ranks a camp lower: " + std::to_string(v.lessRanksHigher));
    Check(v.riskierRanksHigher == 0,
          "a more dangerous camp never ranks higher: " + std::to_string(v.riskierRanksHigher));
    Check(v.mayNotFight == 0, "no stop the bot may not fight: " + std::to_string(v.mayNotFight));
    Check(v.hideCounted == 0, "no hide counted without the skill: " + std::to_string(v.hideCounted));
    Check(circuitV.revisit == 0 && circuitV.shortLapRepeated == 0,
          "no stop revisited before its respawn: " + std::to_string(circuitV.revisit + circuitV.shortLapRepeated));
    Check(circuitV.aboveSkill == 0 && circuitV.longerThanNearest == 0,
          "creature circuits: no node above the skill, no loop longer than nearest-first");
    Check(v.nondeterministic == 0, "the same input gives the same circuit: " + std::to_string(v.nondeterministic));
    Check(v.duplicateStop == 0,
          "a node and a creature of one spawn id stay two stops: " + std::to_string(v.duplicateStop));
    std::cout << "creature controls: gate open " << control.wantsNothing << ", stronger bot " << control.mayNotFight
              << ", pick by key " << control.lessRanksHigher << "/" << control.riskierRanksHigher
              << ", skin at any level " << control.hideCounted << ", laps always " << circuitControl.revisit << "/"
              << circuitControl.shortLapRepeated << ", first half " << control.nondeterministic << '\n';
    Check(control.wantsNothing > 0, "control: the gate always open is caught");
    Check(control.lessRanksHigher > 0, "control: a pick by key against more of a wanted material is caught");
    Check(control.riskierRanksHigher > 0, "control: a pick by key against the safer camp is caught");
    Check(control.mayNotFight > 0, "control: a bot that thinks itself stronger is caught");
    Check(control.hideCounted > 0, "control: skinning at any level is caught");
    Check(circuitControl.revisit > 0 && circuitControl.shortLapRepeated > 0,
          "control: creature laps always repeated are caught");
    Check(control.nondeterministic > 0, "control: a circuit over the input's first half is caught");
}

// Creature stops on hand cases (WR20b)
void CreatureCases()
{
    Gatherer const tailor = FighterWith(20, 0, 0, false);
    std::vector<Yield> const cloth = {{LINEN, 0.3, 30, 13, 0}};
    std::vector<Yield> const junk = {{GREY_LOOT, 0.6, 0, 15, 0}};
    Check(Gather::MayFight(CreatureAt(1, 0, 0, 22, 23, 100, junk), tailor), "fight: three levels above is a stop");
    Check(!Gather::MayFight(CreatureAt(1, 0, 0, 23, 24, 100, junk), tailor), "fight: four levels above is no stop");
    Node elite = CreatureAt(1, 0, 0, 15, 16, 100, junk);
    elite.creature.eliteShare = 1.0f;
    Check(!Gather::MayFight(elite, tailor), "fight: an elite near the level is no stop for a bot alone");
    elite.creature.maxLevel = 15;
    Check(Gather::MayFight(elite, tailor), "fight: an elite five levels below is");
    Node friendly = CreatureAt(1, 0, 0, 20, 20, 100, cloth);
    friendly.creature.friendlyTo = ALLIANCE;
    Check(!Gather::MayFight(friendly, tailor) && Gather::NodeWorth(friendly, tailor) == 0.0,
          "fight: a creature friendly to the side is no stop and worth nothing");

    // The gate: a camp of junk for a rich bot, the same bot short of gold, the camp with cloth
    Point const anchor{0.0f, 0.0f, 0.0f};
    std::vector<Node> camp;
    for (std::uint32_t i = 0; i < 5; ++i)
        camp.push_back(CreatureAt(40 + i, 30.0f * static_cast<float>(i), 20.0f, 19, 20, 140, junk));
    auto const kills = [](Circuit const& circuit)
    { return std::count_if(circuit.stops.begin(), circuit.stops.end(), Gather::IsCreatureStop); };
    Check(kills(Gather::BuildCircuit(anchor, camp, tailor)) == 0, "gate: XP and junk alone build no circuit");
    Check(kills(Gather::BuildCircuit(anchor, camp, FighterWith(20, 0, 0, true))) > 0,
          "gate: the same camp for a bot short of gold");
    std::vector<Node> clothCamp = camp;
    clothCamp[2].yields.push_back(cloth.front());
    Circuit const clothCircuit = Gather::BuildCircuit(anchor, clothCamp, tailor);
    Check(kills(clothCircuit) >= 1, "gate: one stop that gives a wanted material opens the circuit");

    // Grey: no XP at or below the grey level (30: 22)
    Gatherer const thirty = FighterWith(30, 0, 0, false);
    Check(Gather::KillXp(CreatureAt(1, 0, 0, 22, 22, 50, junk), thirty) == 0.0 &&
              Gather::KillXp(CreatureAt(1, 0, 0, 23, 23, 50, junk), thirty) == 50.0,
          "grey: no XP at the grey level, all of it above");

    // A hide without the skill counts nothing; with it, its worth, minutes and a skill point
    Node beast = CreatureAt(60, 40.0f, 0.0f, 19, 20, 140, junk, {{LIGHT_LEATHER, 1.0, 0, 30, 0}});
    Node bare = beast;
    bare.creature.hide.clear();
    Gatherer const skinner = FighterWith(20, 0, 100, false);
    Check(Near(Gather::NodeWorth(beast, tailor), Gather::NodeWorth(bare, tailor)) &&
              Near(Gather::StopMinutes(beast, tailor), Gather::StopMinutes(bare, tailor)),
          "hide: without the skill neither worth nor minutes");
    Check(Gather::NodeWorth(beast, skinner) > Gather::NodeWorth(bare, skinner) &&
              Gather::StopMinutes(beast, skinner) > Gather::StopMinutes(bare, skinner),
          "hide: with the skill its worth and its minutes");

    // One spawn id, a herb and a creature: two stops, two keys; the memory keeps them apart
    std::vector<Node> both = {NodeAt(77, HERBALISM, 1, 50.0f, 0.0f, 300, 1.0f, 200),
                              CreatureAt(77, 0.0f, 60.0f, 19, 20, 140, cloth)};
    Gatherer const herbTailor = FighterWith(20, 100, 0, false);
    Circuit const pair = Gather::BuildCircuit(anchor, both, herbTailor);
    Check(pair.stops.size() == 2 && pair.stops[0] != pair.stops[1], "keys: a herb and a creature of one id, two stops");
    Gather::Memory memory;
    memory.Note(Gather::StopKey(true, 77), 1000, 300000);
    Check(memory.Away(Gather::StopKey(true, 77), 2000) && !memory.Away(Gather::StopKey(false, 77), 2000),
          "keys: the memory keeps a creature apart from the node of its id");

    // The option's split: coins and vendor loot as copper, the path's price as item worth, the skin's skill points,
    // the kills' XP
    Gatherer const lw = FighterWith(20, 0, 100, false);
    std::vector<Node> beasts;
    for (std::uint32_t i = 0; i < 4; ++i)
    {
        Node node = CreatureAt(80 + i, 30.0f * static_cast<float>(i), 30.0f, 19, 20, 140, junk,
                               {{LIGHT_LEATHER, 1.0, 40, 10, 0}});
        node.respawnSecs = 600;
        beasts.push_back(node);
    }
    Circuit const beastCircuit = Gather::BuildCircuit(anchor, beasts, lw);
    Planner::Goals::GatherNode const option = Gather::CircuitOption(beastCircuit, beasts, lw, 0);
    Check(beastCircuit.stops.size() == 4 && option.copperWorth > 0.0f && option.itemWorth > 0.0f &&
              option.skillPoints > 0.0f && option.xpWorth > 0.0f && option.skill == SKINNING &&
              Gather::IsCreatureStop(option.id),
          "option: copper, item worth, skin points and XP, the skin its skill");
    // The estimate the start row carries (WR25a), counted by hand: takes are the shares' sum over the laps, units the
    // yields per take, the fight minutes the kills' fight estimates
    double fightByHand = 0.0;
    for (Node const& beast : beasts)
        fightByHand +=
            Materials::FightMinutes((beast.creature.minLevel + beast.creature.maxLevel) / 2.0, lw.level, 0.0);
    Check(Near(option.takes, 4.0) && Near(option.fightMinutes, fightByHand) && option.fightMinutes > 0.0f,
          "estimate: four kills, the fight minutes of each");
    {
        std::vector<Node> herbs = {NodeAt(90, HERBALISM, 1, 40.0f, 0.0f, 300, 1.0f, 200),
                                   NodeAt(91, HERBALISM, 1, 80.0f, 0.0f, 300, 0.5f, 200),
                                   NodeAt(92, HERBALISM, 1, 120.0f, 0.0f, 300, 1.0f, 200)};
        Gatherer const herbalist = FighterWith(20, 100, 0, false);
        Circuit const herbCircuit = Gather::BuildCircuit(anchor, herbs, herbalist);
        Planner::Goals::GatherNode const herbOption = Gather::CircuitOption(herbCircuit, herbs, herbalist, 0);
        double const laps = std::max(herbCircuit.laps, 1u);
        Check(herbCircuit.stops.size() == 3 && Near(herbOption.takes, 2.5 * laps) &&
                  Near(herbOption.units, 5.0 * laps) && herbOption.fightMinutes == 0.0f,
              "estimate: herbs of share 1, 0.5 and 1 give 2.5 takes and 2 units a take, over the laps, no fight");
        Check(herbOption.herbStops == 3 && option.herbStops == 0,
              "row's way: three herb stops of the herb circuit, none of the beasts'");
    }
    Check(beastCircuit.once && beastCircuit.laps == 1, "respawn: a short lap of 10-minute spawns is walked once");
    for (Node& node : beasts)
        node.respawnSecs = 10;
    Check(Gather::BuildCircuit(anchor, beasts, lw).laps > 1, "respawn: quick respawns lap");
}

// The step's printed decisions (`--decisions`): five bots, each beside its camps, every camp weighed, the circuit at
// each camp it may farm and the choice. Rates are the planner's own for a bot of that level and purse (NeedFor with
// the harness's reserve, level x level x 15 copper); XP per kill is the core's base gain
float BaseXp(std::uint32_t player, double mob)
{
    double const level = static_cast<double>(player);
    double const base = level * 5.0 + 45.0;
    if (mob >= level)
        return static_cast<float>((base * (20.0 + std::min(mob - level, 4.0)) / 10.0 + 1.0) / 2.0);
    if (mob <= Planner::Goals::GreyLevel(player))
        return 0.0f;
    std::uint32_t const zd = player < 8    ? 5
                             : player < 10 ? 6
                             : player < 12 ? 7
                             : player < 16 ? 8
                             : player < 20 ? 9
                             : player < 30 ? 11
                             : player < 40 ? 12
                             : player < 45 ? 13
                             : player < 50 ? 14
                             : player < 55 ? 15
                             : player < 60 ? 16
                                           : 17;
    return static_cast<float>(base * (zd + mob - level) / zd);
}

struct Scenario
{
    std::string title;
    Gatherer bot;
    std::vector<std::string> campNames;
    std::vector<Camp> camps;
    std::vector<Node> stops;  // every stop near: the camps' spawns and nodes
    Point here;
    std::string prices;  // what the path pays for each wanted material
};

Gatherer PlannerBot(std::uint32_t level, std::uint32_t money, std::vector<Gather::SkillValue> skills)
{
    Planner::Snapshot snapshot;
    snapshot.level = static_cast<std::uint8_t>(level);
    snapshot.money = money;
    Planner::Goals::Weights const weights = Planner::Goals::FromTraits(snapshot);
    std::uint64_t const reserve = static_cast<std::uint64_t>(level) * level * 15;
    Planner::Goals::Need const need =
        Planner::Goals::NeedFor(snapshot, weights, reserve, Planner::Goals::BandEarnCopperPerMinute(snapshot.level));
    Gatherer bot;
    bot.skills = std::move(skills);
    bot.level = level;
    bot.side = ALLIANCE;
    bot.shortOfGold = need.shortOfReserve;
    bot.rates.exchange = need.exchange;
    bot.rates.factor = need.factor;
    bot.rates.minuteValue = Planner::Goals::BAND_XP_PER_MINUTE[WorldTravel::LevelBand(level)];
    bot.rates.cautionWeight = Planner::Goals::CautionWeight(weights);
    bot.rates.runSpeed = 7.0f;
    return bot;
}

// A camp of `count` spawns in a ring round its anchor, the spawns the camp's stops
void AddCamp(Scenario& s, std::string name, Point anchor, Node kind, std::uint32_t count, float spacing)
{
    kind.risk.levelsAbove = std::max(0.0f, static_cast<float>(TopLevel(kind)) - static_cast<float>(s.bot.level));
    kind.risk.eliteShare = kind.creature.eliteShare;
    kind.creature.xpPerKill = BaseXp(s.bot.level, (kind.creature.minLevel + kind.creature.maxLevel) / 2.0);
    std::uint32_t const base = 1000 * static_cast<std::uint32_t>(s.camps.size() + 1);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        float const angle = 6.2831853f * static_cast<float>(i) / static_cast<float>(count);
        Node spawn = kind;
        spawn.id = base + i;
        spawn.at = {anchor.x + spacing * 1.2f * std::cos(angle), anchor.y + spacing * 1.2f * std::sin(angle), 0.0f};
        s.stops.push_back(spawn);
    }
    kind.id = base;
    s.campNames.push_back(std::move(name));
    s.camps.push_back({anchor, kind, spacing});
}

// What the bot's path pays for a wanted material, as WR20a-2 prices it: the cheapest drop row of the scenario's camps
// (Materials::DropCost, the shared fight estimate) in neutral copper; set on every yield of the item
void PricePath(Scenario& s, std::vector<std::uint32_t> const& wanted)
{
    Materials::Bot priced;
    priced.rates = s.bot.rates;
    priced.level = s.bot.level;
    priced.side = s.bot.side;
    for (Gather::SkillValue const& skill : s.bot.skills)
        priced.skills[skill.skill] = skill.value;
    for (std::uint32_t const item : wanted)
    {
        double best = std::numeric_limits<double>::max();
        for (Camp const& camp : s.camps)
        {
            Node const& kind = camp.creature;
            auto const offer = [&](std::vector<Yield> const& yields, Recipes::DropKind dropKind)
            {
                for (Yield const& yield : yields)
                    if (yield.item == item)
                    {
                        Recipes::DropRow row;
                        row.zone = 1;
                        row.kind = dropKind;
                        row.entry = kind.id;
                        row.item = item;
                        row.spawns = 8;
                        row.spacing = camp.spacingYards;
                        row.minLevel = kind.creature.minLevel;
                        row.maxLevel = kind.creature.maxLevel;
                        row.eliteShare = kind.creature.eliteShare;
                        row.friendlyTo = kind.creature.friendlyTo;
                        row.skill = dropKind == Recipes::DropKind::Skin ? SKINNING : 0;
                        row.perKill = yield.perNode;
                        row.respawnSecs = kind.respawnSecs;
                        priced.anyZone = kind.risk;
                        Materials::Cost const cost = Materials::DropCost(row, priced);
                        if (!cost.Blocked())
                            best = std::min(best, cost.value);
                    }
            };
            offer(kind.yields, Recipes::DropKind::Corpse);
            offer(kind.creature.hide, Recipes::DropKind::Skin);
        }
        std::uint32_t const copper = best < std::numeric_limits<double>::max()
                                         ? static_cast<std::uint32_t>(std::ceil(best / s.bot.rates.exchange))
                                         : 0u;
        s.prices += (s.prices.empty() ? "" : ", ") + std::to_string(item) + " " + std::to_string(copper) + " c";
        auto const set = [item, copper](std::vector<Yield>& yields)
        {
            for (Yield& yield : yields)
                if (yield.item == item)
                    yield.pathCopper = copper;
        };
        for (Camp& camp : s.camps)
        {
            set(camp.creature.yields);
            set(camp.creature.creature.hide);
        }
        for (Node& node : s.stops)
        {
            set(node.yields);
            set(node.creature.hide);
        }
    }
}

void AddVeins(Scenario& s, std::uint16_t skill, std::uint32_t required, std::uint32_t item, Point at,
              std::uint32_t count)
{
    for (std::uint32_t i = 0; i < count; ++i)
    {
        Node node = NodeAt(500 + i, skill, required, at.x + 140.0f * static_cast<float>(i), at.y, 900, 1.0f, 10);
        node.yields = {{item, 2.0, 0, 10, 0}};
        s.stops.push_back(node);
    }
}

std::string Fixed(double value, int digits = 1)
{
    char text[64];
    std::snprintf(text, sizeof(text), "%.*f", digits, value);
    return text;
}

void PrintCircuit(std::string const& where, Point const& anchor, Scenario const& s)
{
    Circuit const circuit = Gather::BuildCircuit(anchor, s.stops, s.bot);
    Planner::Goals::GatherNode const option = Gather::CircuitOption(circuit, s.stops, s.bot, 0);
    std::size_t const kills =
        static_cast<std::size_t>(std::count_if(circuit.stops.begin(), circuit.stops.end(), Gather::IsCreatureStop));
    std::cout << "- circuit " << where << ": ";
    if (circuit.stops.empty())
    {
        std::cout << "none (no stop pays)\n";
        return;
    }
    std::cout << circuit.stops.size() << " stops (" << kills << " kills, " << circuit.stops.size() - kills
              << " nodes), lap " << Fixed(circuit.lapYards, 0) << " yd / " << Fixed(circuit.lapMinutes) << " min, "
              << (circuit.once ? std::string("walked once")
                               : std::to_string(circuit.laps) + (circuit.laps == 1 ? " lap" : " laps"))
              << "; option: " << Fixed(option.gatherMinutes) << " min, copper " << Fixed(option.copperWorth, 0)
              << ", item worth " << Fixed(option.itemWorth, 0) << " c, skill points " << Fixed(option.skillPoints, 2)
              << ", XP " << Fixed(option.xpWorth, 0) << "; to the planner a gather goal\n";
}

void PrintScenario(Scenario const& s)
{
    std::cout << "\n## " << s.title << "\n\n";
    std::cout << "Level " << s.bot.level << ", " << (s.bot.shortOfGold ? "short of gold" : "gold enough")
              << "; a minute is worth " << Fixed(s.bot.rates.minuteValue, 0) << ", a copper "
              << Fixed(s.bot.rates.factor, 2) << " (value units, the planner's XP scale). Skills:";
    for (Gather::SkillValue const& skill : s.bot.skills)
        std::cout << ' ' << skill.skill << '=' << skill.value;
    std::cout << ". The path pays: " << (s.prices.empty() ? std::string("nothing") : s.prices);
    std::cout << "\n\n| camp | levels | verdict | kill worth: loot / hide / XP | min per kill | minute cost | rate |\n"
              << "|---|---|---|---|---|---|---|\n";
    for (std::size_t i = 0; i < s.camps.size(); ++i)
    {
        Gather::CampWeight const weight = Gather::WeighCamp(s.camps[i], s.bot);
        Node const& kind = s.camps[i].creature;
        std::cout << "| " << s.campNames[i] << " | " << kind.creature.minLevel << '-' << kind.creature.maxLevel
                  << (kind.creature.eliteShare > 0.0f ? " elite" : "") << " | "
                  << (weight.refusal.empty() ? std::string(weight.skinned ? "weighed, skinned" : "weighed")
                                             : std::string(weight.refusal))
                  << " | ";
        if (weight.refusal.empty())
            std::cout << Fixed(weight.worth.loot) << " / " << Fixed(weight.worth.hide) << " / "
                      << Fixed(weight.worth.xp) << " | " << Fixed(weight.minutes, 2) << " | "
                      << Fixed(weight.minuteCost) << " | " << Fixed(weight.rate) << " |\n";
        else
            std::cout << "- | - | - | - |\n";
    }
    std::cout << '\n';
    PrintCircuit("from where it stands", s.here, s);
    for (std::size_t i = 0; i < s.camps.size(); ++i)
        if (Gather::WeighCamp(s.camps[i], s.bot).refusal.empty())
            PrintCircuit("at the " + s.campNames[i], s.camps[i].anchor, s);
    std::size_t const pick = Gather::PickCamp(s.camps, s.bot);
    std::cout << "- choice: "
              << (pick == Gather::NO_PICK ? std::string("no camp; the planner gets the circuit from where it stands")
                                          : "the " + s.campNames[pick] + "; the planner weighs its circuit")
              << "\n";
}

void PrintDecisions()
{
    std::cout << "# WR20b printed decisions (gather-rules-selftest --decisions)\n\n"
              << "Camps are weighed by what a kill earns a minute above the bot's minute cost (rate, value units a "
                 "minute; below 0 means under the bot's usual pace, which the planner then weighs against its other "
                 "goals). Refusals: no_fight (more than 3 levels above, an elite near the level alone, friendly), "
                 "wants_nothing (no material the bot's path wants and gold enough), place_refused. A wanted material "
                 "is priced as the path prices it (WR20a-2: the cheapest camp's kill cost per unit, in neutral "
                 "copper) and counts at the bot's exchange; sold loot and coins count by its need for copper. The "
                 "circuit at a camp is what the planner would be offered; nodes join where they pay.\n";
    std::vector<Yield> const junk = {{GREY_LOOT, 0.6, 0, 15, 0}};
    Point const here{0.0f, 0.0f, 0.0f};

    Scenario tailor{
        "A level-20 tailor beside a camp of humanoids", PlannerBot(20, 30000, {{197, 110, 150}}), {}, {}, {}, here, {}};
    AddCamp(tailor, "humanoid camp", {120.0f, 80.0f, 0.0f},
            CreatureAt(0, 0, 0, 18, 19, 0, {{LINEN, 0.3, 0, 13, 0}, {WOOL, 0.12, 0, 33, 0}, junk.front()}, {}, 25.0), 8,
            35.0f);
    AddCamp(tailor, "wolf den", {-300.0f, 250.0f, 0.0f},
            CreatureAt(0, 0, 0, 19, 20, 0, {{WOLF_MEAT, 0.4, 0, 6, 0}}, {{LIGHT_LEATHER, 1.0, 0, 15, 0}}, 0.0), 6,
            40.0f);
    AddCamp(tailor, "ogre camp", {600.0f, -200.0f, 0.0f},
            CreatureAt(0, 0, 0, 23, 24, 0, {{WOOL, 0.3, 0, 33, 0}}, {}, 60.0), 6, 30.0f);
    Node elites = CreatureAt(0, 0, 0, 20, 21, 0, {{LINEN, 0.3, 0, 13, 0}}, {}, 80.0);
    elites.creature.eliteShare = 1.0f;
    AddCamp(tailor, "elite keep", {-700.0f, -500.0f, 0.0f}, elites, 5, 25.0f);
    PricePath(tailor, {LINEN, WOOL});
    PrintScenario(tailor);

    Scenario lw{"A level-35 leatherworker with skinning",
                PlannerBot(35, 300000, {{SKINNING, 180, 225}, {165, 175, 225}}),
                {},
                {},
                {},
                here,
                {}};
    AddCamp(lw, "beast range", {150.0f, -100.0f, 0.0f},
            CreatureAt(0, 0, 0, 33, 34, 0, junk, {{HEAVY_LEATHER, 1.0, 0, 15, 0}}, 0.0), 8, 45.0f);
    AddCamp(lw, "humanoid camp", {-250.0f, 200.0f, 0.0f},
            CreatureAt(0, 0, 0, 34, 35, 0, {{SILK, 0.3, 0, 38, 0}, junk.front()}, {}, 80.0), 8, 30.0f);
    AddCamp(lw, "beasts above the skill", {450.0f, 300.0f, 0.0f},
            CreatureAt(0, 0, 0, 36, 37, 0, junk, {{HEAVY_LEATHER, 1.0, 0, 15, 0}}, 0.0), 6, 45.0f);
    AddCamp(lw, "high beasts", {-600.0f, -400.0f, 0.0f},
            CreatureAt(0, 0, 0, 38, 39, 0, junk, {{HEAVY_LEATHER, 1.0, 0, 15, 0}}, 0.0), 6, 45.0f);
    PricePath(lw, {HEAVY_LEATHER});
    PrintScenario(lw);

    Scenario cook{"A cook (level 12, cooking 60)", PlannerBot(12, 5000, {{185, 60, 75}}), {}, {}, {}, here, {}};
    AddCamp(cook, "boar field", {100.0f, 100.0f, 0.0f},
            CreatureAt(0, 0, 0, 9, 10, 0, {{BOAR_MEAT, 0.5, 0, 4, 0}}, {{LIGHT_LEATHER, 1.0, 0, 15, 0}}, 5.0), 8,
            40.0f);
    AddCamp(cook, "wolf hills", {-200.0f, 150.0f, 0.0f},
            CreatureAt(0, 0, 0, 7, 8, 0, {{WOLF_MEAT, 0.4, 0, 6, 0}}, {{LIGHT_LEATHER, 1.0, 0, 15, 0}}, 3.0), 6, 45.0f);
    AddCamp(cook, "kobold mine", {300.0f, -250.0f, 0.0f},
            CreatureAt(0, 0, 0, 11, 12, 0, {{LINEN, 0.3, 0, 13, 0}, junk.front()}, {}, 12.0), 8, 25.0f);
    PricePath(cook, {BOAR_MEAT, WOLF_MEAT});
    PrintScenario(cook);

    for (bool const poor : {true, false})
    {
        Scenario skinner{poor ? "A poor skinner (level 25, skinning and mining, no leatherworking)"
                              : "A rich skinner (the same bot with 20 gold)",
                         PlannerBot(25, poor ? 1000 : 200000, {{SKINNING, 125, 150}, {MINING, 120, 150}}),
                         {},
                         {},
                         {},
                         here,
                         {}};
        AddCamp(skinner, "beast hills", {150.0f, 120.0f, 0.0f},
                CreatureAt(0, 0, 0, 23, 24, 0, junk, {{MEDIUM_LEATHER, 1.0, 0, 15, 0}}, 0.0), 8, 40.0f);
        AddCamp(skinner, "humanoid camp", {-250.0f, 150.0f, 0.0f},
                CreatureAt(0, 0, 0, 24, 25, 0, {{WOOL, 0.3, 0, 33, 0}, junk.front()}, {}, 60.0), 8, 30.0f);
        AddVeins(skinner, MINING, 65, COPPER_ORE, {-100.0f, -150.0f, 0.0f}, 5);
        PrintScenario(skinner);
    }
}
}  // namespace

// The diagnosis words of a stop found down (WR13d): each fact alone gives its word, and the precedence holds
void DownCases()
{
    using Gather::DownFacts;
    auto cause = [](DownFacts const& facts) { return std::string(Gather::DownCause(facts)); };
    Check(cause({.ownTake = true, .otherTake = true, .pooled = true, .poolUp = true}) == "down_own_take",
          "down: the bot's own take comes first");
    Check(cause({.otherTake = true, .pooled = true, .held = true}) == "down_taken_other",
          "down: another bot's take before the pool");
    Check(cause({.pooled = true, .poolUp = true}) == "down_pool_other", "down: the pool's node at another point");
    Check(cause({.pooled = true}) == "down_no_node", "down: no point of the pool up");
    Check(cause({}) == "down_no_node", "down: outside a pool, no object of the spawn");
    Check(cause({.pooled = true, .held = true, .poolUp = true}) == "down_unknown",
          "down: the pool holds its node here, taken unseen");
    Check(cause({.held = true}) == "down_unknown", "down: outside a pool, an object respawning, taken unseen");
    Check(cause({.pooled = true, .held = true, .notReady = true}) == "down_not_ready",
          "down: an object held here but not ready");
    // The stop's take (WPC13b): the cast inside the status counts, whether it went before the status targeted the
    // stop (scn-261126125954: cast 2 s ago, the status 7 s old, the stop targeted only now) or after; a cast before
    // the status and an earlier lap's are not this stop's take
    Check(Gather::OwnTakeInStatus(2000, 7000, 300000), "take: the cast before the stop was targeted counts");
    Check(Gather::OwnTakeInStatus(0, 0, 300000), "take: a cast in the status's first moment counts");
    Check(!Gather::OwnTakeInStatus(8000, 7000, 300000), "take: a cast before the status is an earlier take");
    Check(!Gather::OwnTakeInStatus(310000, 900000, 300000), "take: an earlier lap's cast, past the respawn");
}

// The respawn memory and the sight on hand cases (WR13d)
void SightCases()
{
    Gather::Memory memory;
    memory.Note(7, 1000, 300000);
    Check(memory.Away(7, 1000 + 299999) && !memory.Away(7, 1000 + 300000), "memory: away until its respawn");
    Check(!memory.Away(8, 1000) && !memory.Away(0, 1000), "memory: a spawn not noted is not away");
    memory.Note(9, 0xFFFFFF00u, 1000);
    Check(memory.Away(9, 0x100u) && !memory.Away(9, 0x400u), "memory: the clock's wrap");
    memory.Note(7, 500000, 300000);
    Check(memory.Away(7, 700000), "memory: a new note of the spawn replaces the old");
    for (std::uint32_t spawn = 100; spawn < 100 + Gather::Memory::SIZE - 2; ++spawn)
        memory.Note(spawn, 500000, 300000);
    Check(memory.Away(7, 700000) && memory.Away(9, 0x100u), "memory: a full ring keeps its newest");
    memory.Note(500, 500000, 300000);
    Check(!memory.Away(7, 700000) && memory.Away(500, 700000), "memory: one more overwrites the ring's next slot");

    // Four equal pooled veins in a row from the anchor (share 0.25): the nearest seen empty, the next taken within
    // its respawn (both in the down set), the third seen up, the fourth beyond the sight keeps its share
    Gatherer const bot = BotWith(0, 100, 0);
    Point const anchor{0.0f, 0.0f, 0.0f};
    std::vector<Node> nodes;
    for (std::uint32_t i = 0; i < 4; ++i)
        nodes.push_back(NodeAt(20 + i, MINING, 1, 30.0f + 40.0f * static_cast<float>(i), 0.0f, 300, 0.25f, 200));
    std::vector<Node> seen = nodes;
    Gather::ApplySight(seen, {22}, {20, 21});
    Circuit const circuit = Gather::BuildCircuit(anchor, seen, bot);
    auto const onLoop = [&circuit](std::uint32_t id)
    { return std::find(circuit.stops.begin(), circuit.stops.end(), id) != circuit.stops.end(); };
    Check(!onLoop(20), "sight: a point seen empty is not on the loop");
    Check(!onLoop(21), "sight: a point taken within its respawn is not on the loop");
    Check(onLoop(22) && seen[2].share == 1.0f, "sight: a point seen up counts whole");
    Check(seen[3].share == 0.25f, "sight: a point beyond the sight keeps its pool share");
    Circuit const blind = Gather::BuildCircuit(anchor, nodes, bot);
    Check(circuit.worthPerLap > 0.0 && circuit.worthPerLap != blind.worthPerLap,
          "sight: the yield counts what is left");
}

// WPC9: the bags, and the stops the record of failed attempts refuses. Written first:
// a live place entry within 10 yd on the stop's map drops it whatever its cause, the next nearest is taken, and after
// the entry's expiry the stop returns
void RefusalCases()
{
    Check(Gather::BagUsedPercent(16, 3) == 81 && Gather::BagUsedPercent(48, 10) == 79 &&
              Gather::BagUsedPercent(0, 0) == 0 && Gather::BagUsedPercent(16, 20) == 0,
          "bags: the percent is truncated as the bag space value's");

    constexpr std::uint32_t MAP = 0;
    Gatherer const bot = BotWith(0, 100, 0);
    Point const anchor{0.0f, 0.0f, 0.0f};
    std::vector<Node> const nodes = {NodeAt(20, MINING, 1, 30.0f, 0.0f, 300, 1.0f, 200),
                                     NodeAt(21, MINING, 1, 70.0f, 0.0f, 300, 1.0f, 200)};
    auto const planned = [&](FailedAttempts::Record const& record, std::uint32_t nowMs)
    {
        std::vector<Node> offered = nodes;
        Gather::DropRefused(offered, MAP, Gather::RefusedPlaces(record, nowMs));
        return Gather::BuildCircuit(anchor, offered, bot).stops;
    };
    auto const noted = [](char const* word, std::uint32_t map, float x)
    {
        FailedAttempts::Record record;
        FailedAttempts::Failure failure;
        failure.leg = FailedAttempts::Leg::LocalPiece;  // a walk's no_walk keys by leg
        failure.goal = {map, x, 0.0f, 0.0f};
        FailedAttempts::NoteFailure(record, word, failure, 1000, 600000);
        return record;
    };
    auto const has = [](auto const& stops, std::uint32_t id)
    { return std::find(stops.begin(), stops.end(), id) != stops.end(); };
    {
        // World PvP WP68: the ground the bot gave up takes its stops along, and no more
        std::vector<Node> offered = nodes;
        Gather::DropLeft(offered, MAP, {{MAP, -90.0f, 0.0f, 0.0f}});
        Check(offered.size() == 1 && offered[0].id == 21,
              "left: the stop within 150 yd is dropped, not the one beyond");
        Gather::DropLeft(offered, MAP, {{MAP + 1, 70.0f, 0.0f, 0.0f}});
        Gather::DropLeft(offered, MAP, {});
        Check(offered.size() == 1, "left: another map's ground, or none, drops nothing");
    }
    for (char const* word : {"gather_no_walk", "no_walk"})
    {
        auto const stops = planned(noted(word, MAP, 38.0f), 2000);
        Check(!has(stops, 20) && has(stops, 21), "refused: a live entry 8 yd off drops the stop, the next is taken");
    }
    Check(has(planned(noted("gather_no_walk", MAP, 42.0f), 2000), 20), "refused: an entry 12 yd off drops nothing");
    Check(has(planned(noted("gather_no_walk", 1, 30.0f), 2000), 20), "refused: another map's entry drops nothing");
    Check(has(planned(noted("gather_no_walk", MAP, 30.0f), 1000 + 600000), 20), "refused: after expiry it returns");

    // The local piece's no_walk entry comes first: the later note leaves it and its cause
    FailedAttempts::Record record = noted("no_walk", MAP, 30.0f);
    FailedAttempts::Failure failure;
    failure.goal = {MAP, 30.0f, 0.0f, 0.0f};
    auto const second = FailedAttempts::NoteFailure(record, "gather_no_walk", failure, 1500, 600000);
    Check(second == FailedAttempts::Noted::AlreadyLive && record.count == 1 && record.entries[0].cause == "no_walk" &&
              !has(planned(record, 2000), 20),
          "refused: a live entry keeps its first cause and still drops the stop");
}

// WPC10: no creature stop without a weapon in the main hand. Written first: unarmed or fights held leaves no
// creature stop and every node stop; an armed bot that may fight keeps the list; only unarmed refusals are counted
void UnarmedCases()
{
    Node creature = NodeAt(31, MINING, 1, 40.0f, 0.0f, 300, 1.0f, 200);
    creature.kind = Gather::StopKind::Creature;
    std::vector<Node> const nodes = {NodeAt(30, MINING, 1, 30.0f, 0.0f, 300, 1.0f, 200), creature};
    for (bool const fightsHeld : {false, true})
        for (bool const unarmed : {false, true})
        {
            std::vector<Node> stops = nodes;
            std::uint32_t const refused = Gather::DropCreatureStops(stops, fightsHeld, unarmed);
            bool const dropped = fightsHeld || unarmed;
            Check(stops.size() == (dropped ? 1u : 2u) && stops[0].id == 30, "unarmed: only creature stops are dropped");
            Check(refused == (unarmed ? 1u : 0u), "unarmed: the count is the missing weapon's refusals");
        }
    std::vector<Node> only = {nodes[0]};
    Check(Gather::DropCreatureStops(only, false, true) == 0 && only.size() == 1, "unarmed: nothing to refuse, no row");
}

// The walk's watch (WR13d-2): movement against an anchor, not the distance to the stop. Ticks of 1 s; `walk` steps
// the bot by `step` yards a tick for `ticks` ticks along x and says whether the watch fired on any of them; `fresh`
// starts a new stop's walk
void WalkCases()
{
    std::array<float, 3> anchor{};
    std::uint32_t stalled = 0;
    std::array<float, 3> at{};
    bool first = true;
    auto const fresh = [&]()
    {
        anchor = {};
        stalled = 0;
        at = {100.0f, 0.0f, 0.0f};
        first = true;
    };
    auto const walk = [&](float step, int ticks, std::uint32_t tickMs = 1000)
    {
        bool fired = false;
        for (int i = 0; i < ticks; ++i)
        {
            at[0] += step;
            fired = Gather::WalkStalled(anchor, stalled, first, tickMs, at) || fired;
            first = false;
        }
        return fired;
    };
    // A detour: the stop lies at x = 0, the bot walks away from it (x grows) for two minutes at 2 yd a tick, then back
    fresh();
    Check(!walk(2.0f, 120) && !walk(-2.0f, 120), "walk: a detour away from the stop is never given up");
    fresh();
    Check(!walk(0.0f, 30), "walk: 29 s standing after the first tick is not yet a stall");
    Check(walk(0.0f, 1), "walk: 30 s standing still is a stall (negative control: a frozen bot ends)");
    fresh();
    // EC12 (replaces "a 6 s pause is not counted, the clock is held"): a pause counts, at most WALK_GAP_MS
    Check(!walk(0.0f, 21) && !walk(0.0f, 1, 6000) && !walk(0.0f, 4) && walk(0.0f, 1),
          "walk: a 6 s pause counts as the 5 s gap cap, not zero and not 6 s");
    fresh();
    Check(!walk(0.0f, 25) && !walk(6.0f, 1) && !walk(0.0f, 29) && walk(0.0f, 1),
          "walk: moving 5 yd from the anchor restarts the clock");
    fresh();
    Check(!walk(1.0f, 30) && walk(0.0f, 30),
          "walk: steps of 1 yd that add up to 5 yd move the anchor; standing stalls");
    fresh();
    // EC12 (replaces "ticks far apart never count toward the stall"): each far tick counts the gap cap, so a bot
    // standing across sparse ticks still stalls
    Check(!walk(0.0f, 1) && !walk(0.0f, 5, 20000) && walk(0.0f, 1, 20000),
          "walk: control: ticks far apart count the 5 s gap cap each, a bot standing across them stalls");
    fresh();
    Check(!walk(0.0f, 25) && !walk(6.0f, 1, 20000) && !walk(0.0f, 29) && walk(0.0f, 1),
          "walk: a far tick with 5 yd of movement credits it: the clock restarts (fails on the old gap rule)");
    fresh();
    Check(!walk(6.0f, 12, 20000) && !walk(0.0f, 29) && walk(0.0f, 1),
          "walk: sparse ticks with movement between them, then dense standing, give no early stall");
    // AS18b: the ticks while the steering layer goes round a creature for the walk are a pause
    fresh();
    bool steeredFired = walk(0.0f, 25);
    for (int i = 0; i < 120; ++i)
    {
        at[1] = static_cast<float>(i % 3);
        steeredFired = Gather::WalkStalled(anchor, stalled, false, 1000, at, true) || steeredFired;
    }
    Check(!steeredFired && !walk(0.0f, 5) && walk(0.0f, 1),
          "walk: two minutes the layer steers count nothing; the clock goes on from its balance and still runs out");
}

// The server's rates (WR29): a take's skill points are the chance times the gathering step, at most to the cap, the
// economy reference's gathering and skinning skill values met; a kill's coins are its gold range's mean times the money
// rate
void RateCases()
{
    using EconomyCases::At;
    constexpr std::uint32_t MANGY_WOLF_LEVEL = 6;  // creature 525, levels 5-6
    std::vector<EconomyCases::Case> const cases = {
        {"gather_nodes",
         {{"Configured expected points at pure gathering skill 35", "points", At::Ours, 3.0 / 2.0}},
         [](Recipes::ServerRates const& rates)
         {
             return std::map<std::string, double>{
                 {"points", Gather::ExpectedPoints({HERBALISM, 35, 75}, 0, rates)}};  // Lock 29: skill 0
         }},
        {"skinning",
         {{"Configured expected skill gain at pure skill 50", "points", At::Ours, 1.0 / 2.0}},
         [](Recipes::ServerRates const& rates)
         {
             return std::map<std::string, double>{
                 {"points",
                  Gather::ExpectedPoints({SKINNING, 50, 75}, SkillPath::SkinRequirement(MANGY_WOLF_LEVEL), rates)}};
         }},
    };
    EconomyCases::Run(cases, Check);
    Recipes::ServerRates const ours = EconomyCases::Ours();
    Check(Gather::ExpectedPoints({HERBALISM, 74, 75}, 0, ours) == 0.25 &&
              Gather::ExpectedPoints({HERBALISM, 75, 75}, 0, ours) == 0.0,
          "a skill-up's points stop at the cap");
    Gatherer bot;
    bot.rates.minuteValue = 10.0f;
    bot.skills = {{HERBALISM, 35, 75}};
    double const stockWorth = Gather::SkillPointWorth(bot.skills[0], 0, bot);
    bot.server = ours;
    Check(stockWorth > 0.0 && std::abs(Gather::SkillPointWorth(bot.skills[0], 0, bot) - 2.0 * stockWorth) < 1e-9,
          "a take's skill worth doubles with a gathering step of two");
    Check(Gather::CoinsPerKill(10, 20, 2.0f) == 30.0 && Gather::CoinsPerKill(20, 20, 1.0f) == 20.0 &&
              Gather::CoinsPerKill(30, 20, 2.0f) == 40.0 && Gather::CoinsPerKill(0, 0, 2.0f) == 0.0,
          "a kill's coins: the gold range's mean times the money rate (a single or inverted range: its top)");
}

// WA7a (PLAN 3.7): a listing's proceeds as the yields' other outlet. Over random yields, rates (a poor bot's need
// above its exchange, a flush one's below) and typical prices: without a typical price a node is worth its vendor-only
// worth; a node's worth and a hide's net never fall as an item's typical price rises (the catch's worth is the same
// YieldsWorth). Control: the outlet taken by the most copper before weighing (the flat maximum), which lets a flush
// bot's dearer sale displace its own use
void MarketSearch()
{
    std::mt19937 rng(20261126);
    auto const range = [&rng](std::uint32_t low, std::uint32_t high)
    { return std::uniform_int_distribution<std::uint32_t>(low, high)(rng); };
    auto const flat = [](std::vector<Yield> const& yields, Materials::Rates const& rates)
    {
        double worth = 0.0;
        for (Yield const& yield : yields)
        {
            std::uint32_t const each = std::max({yield.pathCopper, yield.vendorCopper, yield.otherCopper});
            bool const used = yield.pathCopper > yield.vendorCopper && each == yield.pathCopper;
            worth += std::max(yield.perNode, 0.0) * each * std::max(used ? rates.exchange : rates.factor, 0.0f);
        }
        return worth;
    };
    constexpr int WORLDS = 3000;
    std::uint32_t changed = 0;
    std::uint32_t fell = 0;
    std::uint32_t hideFell = 0;
    std::uint32_t rose = 0;
    std::uint32_t listed = 0;
    std::uint32_t caught = 0;
    for (int world = 0; world < WORLDS; ++world)
    {
        Gatherer bot = BotWith(range(1, 300), 100, range(1, 300));
        bot.rates.factor = static_cast<float>(range(1, 30)) / 10.0f;  // 0.1 (flush) to 3 (broke) x the exchange
        Node node = NodeAt(1, HERBALISM, range(1, 100), 0.0f, 0.0f, 300, 1.0f, 0);
        std::size_t const count = range(1, 3);
        node.yields.clear();
        std::vector<AuctionIndex::TypicalPrice> low(count);
        std::vector<AuctionIndex::TypicalPrice> high(count);
        for (std::size_t at = 0; at < count; ++at)
        {
            node.yields.push_back({static_cast<std::uint32_t>(1000 + at), range(1, 30) / 10.0,
                                   range(0, 2) ? 0u : range(1, 400), range(0, 200), 0});
            low[at] = {range(0, 3) ? range(1, 1500) : 0u, range(1, 10), static_cast<double>(range(1, 10))};
            high[at] = low[at];
            high[at].unitPrice += range(1, 800);
        }
        auto const priced = [&node](std::vector<AuctionIndex::TypicalPrice> const& prices)
        {
            Node copy = node;
            for (std::size_t at = 0; at < copy.yields.size(); ++at)
                copy.yields[at].otherCopper = static_cast<std::uint32_t>(
                    Market::ProceedsEach(prices[at], {}, copy.yields[at].vendorCopper, Market::MAX_LOT, {}, {}));
            return copy;
        };
        Node const none = priced(std::vector<AuctionIndex::TypicalPrice>(count));
        changed += Gather::NodeWorth(none, bot) != Gather::NodeWorth(node, bot) ? 1 : 0;
        Node const a = priced(low);
        Node const b = priced(high);
        double const worthA = Gather::NodeWorth(a, bot);
        double const worthB = Gather::NodeWorth(b, bot);
        fell += worthB < worthA ? 1 : 0;
        rose += worthB > worthA ? 1 : 0;
        listed += std::any_of(b.yields.begin(), b.yields.end(), [](Yield const& yield) { return yield.otherCopper; });
        Hide const hideA{20, a.yields, {}};
        Hide const hideB{20, b.yields, {}};
        hideFell +=
            Gather::JudgeHide(hideB, bot, false, Slots(1)).net < Gather::JudgeHide(hideA, bot, false, Slots(1)).net ? 1
                                                                                                                    : 0;
        caught += flat(b.yields, bot.rates) < flat(a.yields, bot.rates) ||
                          flat(a.yields, bot.rates) < flat(none.yields, bot.rates)
                      ? 1
                      : 0;
    }
    std::cout << "market search (seed 20261126, " << WORLDS << " nodes): " << listed << " with proceeds, " << rose
              << " worth more at a dearer price; counterexamples: " << changed << " changed without a price, " << fell
              << " node worth fell, " << hideFell << " hide net fell; control flat maximum: " << caught << " fell\n";
    Check(changed == 0 && fell == 0 && hideFell == 0 && rose > 0 && listed > 0,
          "search: proceeds never lower a node's or a hide's worth, and without a price it is the vendor-only one");
    Check(caught > 0, "control flat maximum: the most copper before weighing lets a dearer price lower a worth");
}

// ---- the server's gain and the market's price in a lap (economy ED7) ----
void LiveInputCases()
{
    auto const lapOf = [](Gatherer const& bot, Node const& node)
    {
        std::vector<Node> const nodes{node};
        Circuit const circuit = Gather::BuildCircuit({0.0f, 0.0f, 0.0f}, nodes, bot);
        return Gather::CircuitOption(circuit, nodes, bot, 0);
    };
    Gatherer const prices = BotWith(1, 0, 0);
    Recipes::ServerRates server;
    Gatherer stock = prices;
    Gather::SetRates(stock, prices.rates, server, 7.0f);
    server.gatherStep = 2;
    Gatherer doubled = prices;
    Gather::SetRates(doubled, prices.rates, server, 7.0f);
    Node const herb = NodeAt(1, HERBALISM, 1, 10.0f, 0.0f, 300, 1.0f, 0);
    float const one = lapOf(stock, herb).skillPoints;
    Check(one > 0.0f && Near(lapOf(doubled, herb).skillPoints, 2.0 * one),
          "live inputs: with the server's gain of 2 a lap for skill gives twice the points");
    Check(Near(doubled.rates.runSpeed, 7.0), "live inputs: the gatherer runs at the bot's speed");

    // herbalism at its cap and no vendor price: only a listing pays
    Gatherer const capped = BotWith(300, 0, 0);
    auto const lapAt = [&](std::uint32_t unitPrice)
    {
        AuctionIndex::Snapshot snapshot;
        snapshot.items[2447].typical.unitPrice = unitPrice;
        snapshot.items[2447].typical.sample = 4;
        snapshot.items[2447].typical.weight = 4.0;
        Market::View const market{std::make_shared<AuctionIndex::Snapshot const>(snapshot), {}, {}, {}};
        Node node = herb;
        node.yields = {Gather::PricedYield(2447, 1.0, 0, 0, market)};
        return lapOf(capped, node);
    };
    Check(lapAt(500).id == 1 && lapAt(500).copperWorth > 0.0f,
          "live inputs: a lap that pays only by the market is kept");
    Check(!lapAt(0).id, "live inputs: at a market price of 0 that lap is pruned");
}

// ---- minutes per take as bots get them (WPC13b) ----
using GatherRate::Book;
using GatherRate::Span;
using GatherRate::Way;

constexpr std::uint32_t RATE_ZONES = 4;
constexpr int RATE_WORLDS = 300;
constexpr int RATE_SPANS = 48;
constexpr int RATE_FADE_EVERY = 8;
constexpr double RATE_EPS = 1e-9;
constexpr double MINUTES_PER_HOUR = 60.0;

struct RateViolations
{
    int unobserved{0};  // no observation, yet an estimate other than the prior or read as observed
    int outside{0};     // outside the prior and the observed rate, or not nearer the observed after more takes
    int crossTalk{0};   // a span changed another zone's or way's estimate
    int cutCounted{0};  // a span cut at once, or of mixed ways, changed an estimate
    int takeless{0};    // a span without a take did not raise its estimate
    int fadeAway{0};    // a fade moved an estimate away from its prior, or not nearer it
};

std::size_t RateSlot(std::uint32_t zone, std::size_t way) { return (zone - 1) * GatherRate::WAYS + way; }

std::vector<double> RateEstimates(Book const& book, std::vector<double> const& priors)
{
    GatherRate::View const view{book.Publish()};
    std::vector<double> estimates;
    for (std::uint32_t zone = 1; zone <= RATE_ZONES; ++zone)
        for (std::size_t way = 0; way < GatherRate::WAYS; ++way)
            estimates.push_back(view.Of(zone, static_cast<Way>(way), priors[RateSlot(zone, way)]).minutes);
    return estimates;
}

RateViolations RateSearch(std::uint32_t seed)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    RateViolations v;
    std::size_t const slots = RATE_ZONES * GatherRate::WAYS;
    for (int world = 0; world < RATE_WORLDS; ++world)
    {
        Book book;
        std::vector<double> priors(slots);
        for (double& prior : priors)
            prior = 0.2 + 3.0 * unit(rng);
        std::vector<GatherRate::Tally> mirror(slots);  // the test's own faded sums of the spans that count

        GatherRate::View const view{book.Publish()};
        for (std::uint32_t zone = 1; zone <= RATE_ZONES; ++zone)
            for (std::size_t way = 0; way < GatherRate::WAYS; ++way)
            {
                GatherRate::Estimate const estimate = view.Of(zone, static_cast<Way>(way), priors[RateSlot(zone, way)]);
                v.unobserved += estimate.minutes != priors[RateSlot(zone, way)] || estimate.observed ? 1 : 0;
            }
        Check(GatherRate::View{}.Of(1, Way::Mining, 1.5).minutes == 1.5, "an empty view is the static rule");

        for (int step = 0; step < RATE_SPANS; ++step)
        {
            std::vector<double> const before = RateEstimates(book, priors);
            if (step % RATE_FADE_EVERY == RATE_FADE_EVERY - 1)
            {
                double const minutes = 10.0 + 230.0 * unit(rng);
                book.Fade(minutes);
                double const keep = std::exp2(-minutes / GatherRate::FADE_HALF_LIFE_MINUTES);
                for (GatherRate::Tally& tally : mirror)
                    tally = {tally.minutes * keep, tally.takes * keep};
                std::vector<double> const after = RateEstimates(book, priors);
                for (std::size_t at = 0; at < slots; ++at)
                {
                    double const was = std::abs(before[at] - priors[at]);
                    double const now = std::abs(after[at] - priors[at]);
                    v.fadeAway += now > was + RATE_EPS || (was > RATE_EPS && !(now < was)) ? 1 : 0;
                }
                continue;
            }
            Span span;
            span.zone = 1 + static_cast<std::uint32_t>(rng() % RATE_ZONES);
            std::uint32_t const pick = rng() % 10;
            span.way = pick == 0 ? Way::None : static_cast<Way>(pick % GatherRate::WAYS);
            bool const quick = rng() % 5 == 0;
            span.milliseconds = quick ? 1 + rng() % GatherRate::CUT_MS : GatherRate::CUT_MS + 1 + rng() % 2400000;
            span.takes = rng() % 4 == 0 ? 0 : 1 + rng() % 12;
            span.resolved = quick && rng() % 2 ? 0 : span.takes + rng() % 3;
            bool const counts = span.way != Way::None && !GatherRate::CutAtOnce(span);
            book.Observe(span);
            std::vector<double> const after = RateEstimates(book, priors);
            std::size_t const own = counts ? RateSlot(span.zone, static_cast<std::size_t>(span.way)) : slots;
            if (counts)
            {
                GatherRate::Tally& tally = mirror[own];
                tally.minutes += span.milliseconds / GatherRate::MS_PER_MINUTE;
                tally.takes += span.takes;
            }
            for (std::size_t at = 0; at < slots; ++at)
            {
                if (!counts)
                    v.cutCounted += after[at] != before[at] ? 1 : 0;
                else if (at != own)
                    v.crossTalk += after[at] != before[at] ? 1 : 0;
                else if (!span.takes)
                    v.takeless += after[at] > before[at] ? 0 : 1;
                GatherRate::Tally const& tally = mirror[at];
                if (tally.takes > 0.0)
                {
                    double const observed = tally.minutes / tally.takes;
                    double const low = std::min(priors[at], observed);
                    double const high = std::max(priors[at], observed);
                    v.outside += after[at] < low * (1.0 - 1e-9) || after[at] > high * (1.0 + 1e-9) ? 1 : 0;
                }
            }
        }

        // One key fed at a steady rate: every span brings the estimate nearer the observed, never past it
        Book steady;
        double const rate = 0.2 + 10.0 * unit(rng);
        double const prior = priors[0];
        double last = prior;
        for (int span = 0; span < 12; ++span)
        {
            std::uint32_t const takes = 1 + rng() % 6;
            steady.Observe({1, Way::Herbalism, static_cast<std::uint32_t>(rate * takes * GatherRate::MS_PER_MINUTE),
                            takes, takes});
            double const estimate = GatherRate::View{steady.Publish()}.Of(1, Way::Herbalism, prior).minutes;
            bool const between = estimate >= std::min(prior, rate) - 1e-6 && estimate <= std::max(prior, rate) + 1e-6;
            v.outside += !between || std::abs(estimate - rate) > std::abs(last - rate) + 1e-9 ? 1 : 0;
            last = estimate;
        }
    }
    return v;
}

void GatherRateSearch()
{
    RateViolations const v = RateSearch(20261126);
    std::cout << "rate search (seed 20261126, " << RATE_WORLDS << " worlds): counterexamples " << v.unobserved
              << " unobserved moved, " << v.outside << " outside, " << v.crossTalk << " cross talk, " << v.cutCounted
              << " cut counted, " << v.takeless << " takeless not raised, " << v.fadeAway << " fade away\n";
    Check(v.unobserved == 0, "no observation leaves every estimate the prior");
    Check(v.outside == 0, "the estimate stays between the prior and the observed, nearer the observed with more takes");
    Check(v.crossTalk == 0, "a zone's or a way's spans never change another's estimate");
    Check(v.cutCounted == 0, "a span cut at once or of mixed ways changes nothing");
    Check(v.takeless == 0, "a span without a take raises the minutes per take");
    Check(v.fadeAway == 0, "fading brings an estimate back toward its prior");

    Check(GatherRate::WayOf(4, 0, 4) == Way::Creatures && GatherRate::WayOf(4, 1, 3) == Way::None &&
              GatherRate::WayOf(4, 4, 0) == Way::Herbalism && GatherRate::WayOf(4, 0, 0) == Way::Mining &&
              GatherRate::WayOf(4, 2, 0) == Way::None && GatherRate::WayOf(0, 0, 0) == Way::None,
          "a circuit's way is part 4's: all creatures, all herbs, no herb; a mix is none");
    Check(GatherRate::CutAtOnce({1, Way::Mining, GatherRate::CUT_MS, 0, 0}) &&
              !GatherRate::CutAtOnce({1, Way::Mining, GatherRate::CUT_MS, 0, 1}) &&
              !GatherRate::CutAtOnce({1, Way::Mining, GatherRate::CUT_MS + 1, 0, 0}),
          "cut at once: at most CUT_MS with no stop resolved");
    Book book;
    book.Observe({1, Way::Mining, 30 * 60000, 3, 3});
    GatherRate::Tally const tally = book.tallies.begin()->second;
    Check(Near(GatherRate::EstimateOf(tally, 1.0).minutes,
               (GatherRate::PRIOR_TAKES + 30.0) / (GatherRate::PRIOR_TAKES + 3.0)) &&
              !GatherRate::EstimateOf({30.0, GatherRate::PRIOR_TAKES - 1.0}, 1.0).observed &&
              GatherRate::EstimateOf({50.0, GatherRate::PRIOR_TAKES}, 1.0).observed,
          "the estimate: (prior x weight + minutes) / (weight + takes), observed from PRIOR_TAKES takes");
    book.Fade(GatherRate::FADE_HALF_LIFE_MINUTES);
    Check(Near(book.tallies.begin()->second.takes, 1.5), "a half-life halves the takes");
    book.Fade(100.0 * GatherRate::FADE_HALF_LIFE_MINUTES);
    Check(book.tallies.empty(), "a tally faded to nothing is forgotten");
}

// The readers by hand: a node row's and a drop row's minutes per unit and a circuit's lap take the estimate over
// their own static minutes; another zone or way leaves them as they were
void GatherRateReaders()
{
    constexpr std::uint32_t ZONE = 7;
    constexpr std::uint32_t OTHER_ZONE = 8;
    Book book;
    book.Observe({ZONE, Way::Herbalism, 60 * 60000, 12, 12});
    book.Observe({ZONE, Way::Creatures, 45 * 60000, 9, 9});
    GatherRate::View const view{book.Publish()};
    GatherRate::Tally const herbs = book.tallies.at(GatherRate::KeyOf(ZONE, Way::Herbalism));
    GatherRate::Tally const kills = book.tallies.at(GatherRate::KeyOf(ZONE, Way::Creatures));

    Materials::Bot materials;
    materials.skills[HERBALISM] = 100;
    materials.skills[MINING] = 100;
    materials.rates = BotWith(100, 100, 100).rates;
    materials.level = 10;
    Recipes::NodeRow herb{ZONE, HERBALISM, 0, 1617, 5, 120.0f, 765, 2.0};
    Recipes::NodeRow ore = herb;
    ore.skill = MINING;
    Recipes::NodeRow elsewhere = herb;
    elsewhere.zone = OTHER_ZONE;
    Materials::Bot observed = materials;
    observed.gatherRates = view;
    double const herbPrior = Materials::NodeCost(herb, materials).minutes * herb.perNode;
    Check(Near(Materials::NodeCost(herb, observed).minutes,
               GatherRate::EstimateOf(herbs, herbPrior).minutes / herb.perNode) &&
              Materials::NodeCost(herb, observed).minutes > Materials::NodeCost(herb, materials).minutes,
          "Gathered: the zone's herbalism estimate over the unit's yield");
    Check(Materials::NodeCost(ore, observed).minutes == Materials::NodeCost(ore, materials).minutes &&
              Materials::NodeCost(elsewhere, observed).minutes == Materials::NodeCost(elsewhere, materials).minutes,
          "Gathered: another way's or zone's observations leave it static");

    Recipes::DropRow row;
    row.zone = ZONE;
    row.entry = 525;
    row.item = 750;
    row.spawns = 8;
    row.spacing = 40.0f;
    row.minLevel = 9;
    row.maxLevel = 10;
    row.perKill = 0.5;
    Recipes::DropRow far = row;
    far.zone = OTHER_ZONE;
    Materials::Cost const staticDrop = Materials::DropCost(row, materials);
    Materials::Cost const ratedDrop = Materials::DropCost(row, observed);
    Check(!staticDrop.Blocked() &&
              Near(ratedDrop.minutes,
                   GatherRate::EstimateOf(kills, staticDrop.minutes * row.perKill).minutes / row.perKill),
          "DropCost: the zone's creature estimate over the units a kill gives");
    Check(Materials::DropCost(far, observed).minutes == Materials::DropCost(far, materials).minutes,
          "DropCost: another zone's observations leave it static");

    // A one-way circuit whose stops all pay at any factor: its lap's minutes per take are the estimate
    Gatherer bot = BotWith(100, 100, 100);
    bot.zone = ZONE;
    std::vector<Node> nodes;
    for (std::uint32_t i = 0; i < 5; ++i)
        nodes.push_back(NodeAt(100 + i, HERBALISM, 50, 60.0f * (i + 1), 40.0f * (i % 2), 300, 1.0f, 50000));
    Point const anchor{0.0f, 0.0f, 0.0f};
    Circuit const plain = Gather::BuildCircuit(anchor, nodes, bot);
    bot.gatherRates = view;
    Circuit const scaled = Gather::BuildCircuit(anchor, nodes, bot);
    double const takes = static_cast<double>(nodes.size());
    double const prior = plain.lapMinutes / takes;
    Check(plain.stops.size() == nodes.size() && scaled.stops == plain.stops &&
              Near(scaled.lapMinutes / takes, GatherRate::EstimateOf(herbs, prior).minutes) && scaled.observed &&
              !plain.observed,
          "circuit: a one-way lap's minutes per take are the zone's estimate, read as observed");
    Check(scaled.laps == (scaled.once ? 1u
                                      : std::max(1u, static_cast<std::uint32_t>(
                                                         std::floor(Gather::SESSION_MINUTES / scaled.lapMinutes)))) &&
              scaled.laps <= plain.laps,
          "circuit: the laps follow the longer lap");
    Gatherer away = bot;
    away.zone = OTHER_ZONE;
    Circuit const there = Gather::BuildCircuit(anchor, nodes, away);
    Check(there.lapMinutes == plain.lapMinutes && !there.observed, "circuit: another zone's observations leave it");
    Check(
        Gather::CircuitOption(scaled, nodes, bot, 0).observed && !Gather::CircuitOption(plain, nodes, bot, 0).observed,
        "the option carries the observed flag");

    // A mixed circuit: each stop's share of the lap by its own way's factor; not every way observed
    std::vector<Node> mixed = nodes;
    for (std::uint32_t i = 0; i < 3; ++i)
        mixed.push_back(NodeAt(200 + i, MINING, 50, 60.0f * (i + 1), -50.0f, 300, 1.0f, 50000));
    bot.gatherRates = {};
    Circuit const mixedPlain = Gather::BuildCircuit(anchor, mixed, bot);
    bot.gatherRates = view;
    Circuit const mixedScaled = Gather::BuildCircuit(anchor, mixed, bot);
    double const mixedPrior = mixedPlain.lapMinutes / static_cast<double>(mixed.size());
    double const factor = GatherRate::EstimateOf(herbs, mixedPrior).minutes / mixedPrior;
    Check(mixedScaled.stops == mixedPlain.stops &&
              Near(mixedScaled.lapMinutes, mixedPlain.lapMinutes * (5.0 * factor + 3.0) / 8.0) && !mixedScaled.observed,
          "circuit: a mixed lap scales each way's share by its factor and is not observed");

    // Economy EC57: the takes per stop bots show (4 of 40 stops against 1 planned) replace the plan's where it is off
    // by more than twice; the minutes per take stay the estimate, so the lap's minutes shrink with its takes
    Book few;
    few.Observe({ZONE, Way::Herbalism, 40 * 60000, 4, 40});
    bot.gatherRates = {few.Publish()};
    Circuit const seldom = Gather::BuildCircuit(anchor, nodes, bot);
    GatherRate::Tally const fewHerbs = few.tallies.at(GatherRate::KeyOf(ZONE, Way::Herbalism));
    double const share = (GatherRate::PRIOR_STOPS + 4.0) / (GatherRate::PRIOR_STOPS + 40.0);
    Check(seldom.stops == plain.stops && Near(seldom.takes[0], share) &&
              Near(Gather::CircuitOption(seldom, nodes, bot, 0).takes / seldom.laps, takes * share) &&
              Near(seldom.lapMinutes / (takes * share), GatherRate::EstimateOf(fewHerbs, prior).minutes) &&
              seldom.worthPerLap < plain.worthPerLap,
          "circuit: 4 takes of 40 stops lower a plan of one a stop, at the estimate's minutes per take (EC57)");
    Check(
        GatherRate::TakeScale({40.0, 15.0, 40.0}, 0.6) == 1.0 && GatherRate::TakeScale({40.0, 4.0, 0.0}, 1.0) == 1.0 &&
            Near(GatherRate::TakeScale({40.0, 40.0, 40.0}, 0.1), 8.2),
        "the take's scale: within twice of the plan, or without a resolved stop, the plan's; else the measured (EC57)");

    // A measured share above twice the plan's: a stop's take ends at one, and the lap's worth follows the takes
    std::vector<Node> rare = nodes;
    for (std::size_t i = 1; i < rare.size(); ++i)
        rare[i].share = 0.1f;
    Book often;
    often.Observe({ZONE, Way::Herbalism, 40 * 60000, 40, 40});
    bot.gatherRates = {};
    Circuit const planned = Gather::BuildCircuit(anchor, rare, bot);
    bot.gatherRates = {often.Publish()};
    Circuit const richer = Gather::BuildCircuit(anchor, rare, bot);
    auto const takesOf = [](Circuit const& circuit)
    { return std::accumulate(circuit.takes.begin(), circuit.takes.end(), 0.0); };
    Check(richer.stops == planned.stops && takesOf(richer) > takesOf(planned) &&
              std::abs(richer.worthPerLap / planned.worthPerLap - takesOf(richer) / takesOf(planned)) < 1e-3,
          "circuit: a take capped at one adds no worth beyond it (EC57)");

    // The pruning by the same factor: at a slow enough observed rate no stop pays
    Book slow;
    slow.Observe({ZONE, Way::Herbalism, 4000000000u, 100, 100});  // 666 minutes per take
    for (Node& node : nodes)
        node.yields[0].vendorCopper = 50;
    bot.gatherRates = {};
    Circuit const cheapPlain = Gather::BuildCircuit(anchor, nodes, bot);
    bot.gatherRates = {slow.Publish()};
    Circuit const cheapSlow = Gather::BuildCircuit(anchor, nodes, bot);
    Check(!cheapPlain.stops.empty() && cheapSlow.stops.size() < cheapPlain.stops.size(),
          "circuit: a stop that pays at the static rule is pruned at a slow observed rate");
}

struct NightRow
{
    int hour{0};
    std::uint32_t zone{0};
    Way way{Way::None};
    double minutes{0.0};
    double takes{0.0};
    double pmin{0.0};
    double ptakes{0.0};
};

double Median(std::vector<double> values)
{
    if (values.empty())
        return 0.0;
    std::sort(values.begin(), values.end());
    std::size_t const middle = values.size() / 2;
    return values.size() % 2 ? values[middle] : (values[middle - 1] + values[middle]) / 2.0;
}

constexpr double NIGHT_PAIR_TAKES = 20.0;  // estimate_pairs_off judges the pairs of at least this many takes
constexpr double NIGHT_PAIR_OFF = 2.0;     // and counts those off by more than this factor

// The night's part 4 rows through the rule: each hour's spans observed, an hour's fade between; the prior of a zone
// and way is the planned minutes per take its rows carried
void NightTable(std::string const& repo, bool everyPair)
{
    std::string const path = repo + "/tests/fixtures/gather-rate-night.tsv";
    std::ifstream in(path);
    Check(in.good(), "the night's rows are read: " + path);
    std::vector<NightRow> rows;
    std::string line;
    while (std::getline(in, line))
    {
        if (line.empty() || line[0] == '#' || line.rfind("hour", 0) == 0)
            continue;
        std::istringstream fields(line);
        NightRow row;
        std::string way;
        double spans = 0.0;
        fields >> row.hour >> row.zone >> way >> spans >> row.minutes >> row.takes >> row.pmin >> row.ptakes;
        row.way = way == "herbalism" ? Way::Herbalism : way == "mining" ? Way::Mining : Way::Creatures;
        rows.push_back(row);
    }
    Check(rows.size() > 100, "the night holds its rows: " + std::to_string(rows.size()));
    std::map<std::uint64_t, std::pair<double, double>> planned;  // key -> planned minutes, takes
    std::map<std::uint64_t, std::pair<double, double>> night;    // key -> observed minutes, takes
    for (NightRow const& row : rows)
    {
        std::uint64_t const key = GatherRate::KeyOf(row.zone, row.way);
        planned[key].first += row.pmin;
        planned[key].second += row.ptakes;
        night[key].first += row.minutes;
        night[key].second += row.takes;
    }
    char const* const names[] = {"herbalism", "mining", "creatures"};
    std::array<int, 3> const hours = {1, 3, 6};
    std::map<std::uint64_t, std::array<GatherRate::Estimate, 3>> table;
    int outside = 0;
    // WPC27b-2: per hour mark, the pairs of at least NIGHT_PAIR_TAKES takes in the night whose estimate is off the
    // night's own minutes per take by more than NIGHT_PAIR_OFF (estimate_pairs_off's judgement), and the pairs read
    // observed
    std::array<int, 3> off{};
    std::array<int, 3> observedAll{};
    for (std::size_t at = 0; at < hours.size(); ++at)
    {
        Book book;
        for (int hour = 0; hour < hours[at]; ++hour)
        {
            if (hour)
                book.Fade(MINUTES_PER_HOUR);
            for (NightRow const& row : rows)
                if (row.hour == hour)
                    book.Observe({row.zone, row.way,
                                  static_cast<std::uint32_t>(std::lround(row.minutes * GatherRate::MS_PER_MINUTE)),
                                  static_cast<std::uint32_t>(row.takes), 1});
        }
        GatherRate::View const view{book.Publish()};
        std::array<std::vector<double>, 3> ratio;
        std::array<int, 3> pairs{};
        std::array<int, 3> observedPairs{};
        for (auto const& [key, sums] : planned)
        {
            if (!(sums.second > 0.0) || !(sums.first > 0.0))
                continue;
            std::uint32_t const zone = static_cast<std::uint32_t>(key >> 8);
            Way const way = static_cast<Way>(key & 0xFF);
            double const prior = sums.first / sums.second;
            GatherRate::Estimate const estimate = view.Of(zone, way, prior);
            observedAll[at] += estimate.observed ? 1 : 0;
            if (auto const& [nightMinutes, nightTakes] = night[key];
                nightTakes >= NIGHT_PAIR_TAKES && nightMinutes > 0.0)
            {
                double const share = estimate.minutes / (nightMinutes / nightTakes);
                off[at] += share > NIGHT_PAIR_OFF || share < 1.0 / NIGHT_PAIR_OFF ? 1 : 0;
            }
            table[key][at] = estimate;
            std::size_t const w = static_cast<std::size_t>(way);
            ++pairs[w];
            observedPairs[w] += estimate.observed ? 1 : 0;
            ratio[w].push_back(estimate.minutes / prior);
            if (GatherRate::Tally const* tally = view.snapshot->Find(zone, way); tally && tally->takes > 0.0)
            {
                double const rate = tally->minutes / tally->takes;
                outside +=
                    estimate.minutes < std::min(prior, rate) - 1e-9 || estimate.minutes > std::max(prior, rate) + 1e-9
                        ? 1
                        : 0;
            }
        }
        for (std::size_t w = 0; w < 3; ++w)
            std::cout << "night after " << hours[at] << " h, " << names[w] << ": " << pairs[w] << " pairs, "
                      << observedPairs[w] << " observed, estimate/prior median " << Fixed(Median(ratio[w]), 2) << '\n';
    }
    std::cout << "night pairs off the night's rate by more than " << NIGHT_PAIR_OFF << "x (of " << NIGHT_PAIR_TAKES
              << "+ takes) after 1 h, 3 h, 6 h at weight " << GatherRate::PRIOR_TAKES << ": " << off[0] << ", "
              << off[1] << ", " << off[2] << "; observed pairs " << observedAll[0] << ", " << observedAll[1] << ", "
              << observedAll[2] << '\n';
    Check(outside == 0, "the night's estimates stay between prior and observed: " + std::to_string(outside));
    if (!everyPair)
        return;
    std::cout << "zone way prior | estimate (o = observed) after 1 h, 3 h, 6 h | the night's minutes per take, takes\n";
    for (auto const& [key, estimates] : table)
    {
        double const prior = planned[key].first / planned[key].second;
        std::cout << (key >> 8) << ' ' << names[key & 0xFF] << ' ' << Fixed(prior, 2) << " |";
        for (GatherRate::Estimate const& estimate : estimates)
            std::cout << ' ' << Fixed(estimate.minutes, 2) << (estimate.observed ? " o" : " -");
        auto const& [minutes, takes] = night[key];
        std::cout << " | " << (takes > 0.0 ? Fixed(minutes / takes, 2) : std::string("-")) << ' ' << takes << '\n';
    }
}

// WPC27b: the points of one pool are alternatives. The takes a circuit expects at a pool's points, the pool at any
// level of their chains (pool 0: at all its stops)
bool InPool(Node const& node, std::uint32_t pool)
{
    return std::any_of(node.pools.begin(), node.pools.end(),
                       [pool](Gather::PoolLink const& link) { return link.id && link.id == pool; });
}

double TakesOf(Circuit const& circuit, std::vector<Node> const& nodes, std::uint32_t pool)
{
    double takes = 0.0;
    for (std::size_t i = 0; i < circuit.stops.size() && i < circuit.takes.size(); ++i)
        if (Node const* node = FindNode(nodes, circuit.stops[i]); node && (!pool || InPool(*node, pool)))
            takes += circuit.takes[i];
    return takes;
}

bool Close(double a, double b) { return std::abs(a - b) <= 1e-3 * std::max(1.0, std::abs(b)); }

// Five points of a pool that holds one node (the core's equal roll: a fifth each), near the anchor and worth a stop
std::vector<Node> PoolOfFive(std::uint32_t pool)
{
    std::vector<Node> nodes;
    for (std::uint32_t i = 0; i < 5; ++i)
    {
        Node node = NodeAt(200 + i, HERBALISM, 1, 20.0f + 8.0f * static_cast<float>(i), 10.0f, 600, 0.2f, 400);
        node.pools[0] = {pool, 1};
        nodes.push_back(node);
    }
    return nodes;
}

// A mother pool of one node over five spots, each spot a child pool of one node over two same-spot points (the world
// DB's ore and herb groups: pool_pool over pools of one): a tenth each
std::vector<Node> MotherOfFive(std::uint32_t mother)
{
    std::vector<Node> nodes;
    for (std::uint32_t spot = 0; spot < 5; ++spot)
        for (std::uint32_t i = 0; i < 2; ++i)
        {
            Node node =
                NodeAt(300 + spot * 2 + i, MINING, 1, 20.0f + 40.0f * static_cast<float>(spot), 10.0f, 600, 0.1f, 400);
            node.pools[0] = {mother + 1 + spot, 1};
            node.pools[1] = {mother, 1};
            nodes.push_back(node);
        }
    return nodes;
}

void PoolCases()
{
    Point const anchor{0.0f, 0.0f, 0.0f};
    Gatherer const bot = BotWith(100, 100, 0);
    std::vector<Node> const nodes = PoolOfFive(7);
    Circuit const blind = Gather::BuildCircuit(anchor, nodes, bot);
    Check(Close(TakesOf(blind, nodes, 7), 1.0), "five points of a pool of one node count as one expected node");
    std::vector<Node> seen = nodes;
    Gather::ApplySight(seen, {Gather::Key(nodes[3])}, {});
    Circuit const sighted = Gather::BuildCircuit(anchor, seen, bot);
    Check(Close(TakesOf(sighted, seen, 7), 1.0) && sighted.stops == std::vector<std::uint32_t>{Gather::Key(nodes[3])},
          "one of the five seen holding the node: one expected node, that point the pool's only stop");
    Planner::Goals::GatherNode const option = Gather::CircuitOption(sighted, seen, bot, 0);
    Check(Close(option.takes, TakesOf(sighted, seen, 0) * option.laps), "the option's takes are the circuit's");
    // Two levels: five spots of a mother pool of one node count as one expected node, blind and with one point seen up
    std::vector<Node> const spots = MotherOfFive(70);
    Check(Close(TakesOf(Gather::BuildCircuit(anchor, spots, bot), spots, 70), 1.0),
          "five spots of a mother pool of one node count as one expected node");
    std::vector<Node> spotSeen = spots;
    Gather::ApplySight(spotSeen, {Gather::Key(spots[5])}, {});
    Circuit const spotSighted = Gather::BuildCircuit(anchor, spotSeen, bot);
    Check(Close(TakesOf(spotSighted, spotSeen, 70), 1.0) &&
              spotSighted.stops == std::vector<std::uint32_t>{Gather::Key(spots[5])},
          "a point of one spot seen holding the mother's node: one expected node, that point the only stop");
    // The pool whose other points hold no node after a take: the outermost level of one node
    Gather::PoolLinks chain{};
    Check(Gather::OneNodePool(chain) == 0, "outside a pool: no pool of one node");
    chain[0] = {11, 1};
    Check(Gather::OneNodePool(chain) == 11, "a pool of one node: itself");
    chain[1] = {12, 1};
    Check(Gather::OneNodePool(chain) == 12, "a spot under a mother of one node: the mother");
    chain[1] = {12, 3};
    Check(Gather::OneNodePool(chain) == 11, "a spot under a mother of three nodes: the spot's own pool");
    chain[0] = {11, 2};
    Check(Gather::OneNodePool(chain) == 0, "a pool of two nodes: none");
}

struct PoolViolations
{
    int overLive = 0;   // a pool's stops (at any level) expect more takes than it holds live nodes
    int optionOff = 0;  // the option's takes differ from the circuit's
    int pooledStops = 0;
    int motherStops = 0;  // stops under a mother pool
    int circuits = 0;
};

// Random fields with pools of 1 to 3 live nodes over 2 to 8 points beside unpooled nodes, a part of them mother pools
// over 2 to 8 spots of 1 to 3 same-spot points each (the spot a child pool of one node), a random part seen up or
// empty: a lap never expects more takes at a pool, at any level, than it holds live nodes
PoolViolations PoolSearch(std::uint32_t seed)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    std::uniform_int_distribution<int> skillPick(1, 300);
    std::uniform_int_distribution<int> livePick(1, 3);
    std::uniform_int_distribution<int> pointsPick(2, 8);
    PoolViolations v;
    for (int world = 0; world < WORLDS; ++world)
    {
        Point const anchor{unit(rng) * 500.0f, unit(rng) * 500.0f, 0.0f};
        Gatherer bot =
            BotWith(static_cast<std::uint32_t>(skillPick(rng)), static_cast<std::uint32_t>(skillPick(rng)), 0);
        std::vector<Node> nodes = RandomField(rng, anchor);
        std::vector<std::pair<std::uint32_t, std::uint32_t>> lives;  // every pool of the field and its live nodes
        int const pools = 1 + static_cast<int>(unit(rng) * 4.0f);
        std::uint32_t nextId = 5000;
        for (int p = 0; p < pools; ++p)
        {
            std::uint32_t const pool = static_cast<std::uint32_t>(900 + p * 16);
            std::uint32_t const live = static_cast<std::uint32_t>(livePick(rng));
            int const points = pointsPick(rng);
            bool const mother = unit(rng) < 0.5f;
            float const spread = 50.0f + unit(rng) * 550.0f;
            Point const center{anchor.x + (unit(rng) - 0.5f) * 1200.0f, anchor.y + (unit(rng) - 0.5f) * 1200.0f, 0.0f};
            std::uint16_t const skill = unit(rng) < 0.5f ? HERBALISM : MINING;
            float const pointShare = std::min(1.0f, static_cast<float>(live) / static_cast<float>(points));
            for (int i = 0; i < points; ++i)
            {
                float const x = center.x + (unit(rng) - 0.5f) * spread;
                float const y = center.y + (unit(rng) - 0.5f) * spread;
                int const sameSpot = mother ? livePick(rng) : 1;
                std::uint32_t const child = pool + 1 + static_cast<std::uint32_t>(i);
                for (int k = 0; k < sameSpot; ++k)
                {
                    Node node = NodeAt(nextId++, skill, 1, x, y, 600, pointShare / static_cast<float>(sameSpot), 300);
                    if (mother)
                    {
                        node.pools[0] = {child, 1};
                        node.pools[1] = {pool, live};
                    }
                    else
                        node.pools[0] = {pool, live};
                    nodes.push_back(node);
                }
                if (mother)
                    lives.emplace_back(child, 1);
            }
            lives.emplace_back(pool, live);
        }
        std::vector<std::uint32_t> up;
        std::vector<std::uint32_t> down;
        for (Node const& node : nodes)
        {
            float const roll = unit(rng);
            if (roll < 0.2f)
                up.push_back(Gather::Key(node));
            else if (roll < 0.4f)
                down.push_back(Gather::Key(node));
        }
        std::sort(up.begin(), up.end());
        std::sort(down.begin(), down.end());
        Gather::ApplySight(nodes, up, down);
        Circuit const circuit = Gather::BuildCircuit(anchor, nodes, bot);
        if (circuit.stops.empty())
            continue;
        ++v.circuits;
        for (auto const& [pool, live] : lives)
            if (TakesOf(circuit, nodes, pool) > live + 1e-4)
                ++v.overLive;
        for (std::uint32_t const stop : circuit.stops)
        {
            Node const* node = FindNode(nodes, stop);
            v.pooledStops += node->pools[0].id ? 1 : 0;
            v.motherStops += node->pools[1].id ? 1 : 0;
        }
        Planner::Goals::GatherNode const option = Gather::CircuitOption(circuit, nodes, bot, 0);
        if (!Close(option.takes, TakesOf(circuit, nodes, 0) * option.laps))
            ++v.optionOff;
    }
    return v;
}

void PoolSearchChecks()
{
    PoolViolations const v = PoolSearch(20261215);
    std::cout << "pools: " << v.circuits << " circuits, " << v.pooledStops << " pooled stops (" << v.motherStops
              << " under a mother); over live " << v.overLive << ", option off " << v.optionOff << "\n";
    Check(v.pooledStops > 0 && v.motherStops > 0, "the pool search plans pooled stops, under mother pools too");
    Check(v.overLive == 0, "a lap never expects more takes at a pool, at any level, than it holds live nodes");
    Check(v.optionOff == 0, "the option's takes are the circuit's takes times its laps");
}

// WPC27c: circuits given up for danger one after another, in a field larger than any bounded list of stops (60 herb
// points in a row, the bot at one end). Every 7 s for 15 minutes the bot plans in its zone, takes elsewhere (a respawn
// note each plan) and every circuit it gets is refused for danger
enum class DangerRule : std::uint8_t
{
    ZoneStall,  // the rule: the book of failures refuses the zone, which plans no circuit
    RingHold    // control: every stop of the refused circuit held in the respawn ring (WPC27c's first repair)
};

struct RefusalTrace
{
    std::size_t refusals{0};
    std::size_t repeats{0};  // plans within the block time that hold a stop of a circuit refused in it
    bool back{false};        // a plan after the block time holds the first refused circuit's stops again
    bool sightHeld{true};    // within it, every point seen up: still no stop of the last refused circuit
    bool otherZone{true};    // within it, a plan in another zone gets its circuit
};

// The entry Planner::NoteGatherDanger writes
Planner::FailureBook::Added NoteZoneDanger(Planner::FailureBook::Book& book, std::uint32_t zone, std::uint32_t nowMs)
{
    Planner::FailureBook::Failure failure;
    failure.subject = {Planner::FailureBook::SubjectKind::Zone, zone};
    failure.cause = Planner::FailureBook::Cause::GatherDanger;
    return Planner::FailureBook::Add(book, failure, nowMs);
}

bool ZoneRefused(Planner::FailureBook::Book const& book, std::uint32_t zone, std::uint32_t nowMs)
{
    std::vector<std::uint32_t> const zones = Planner::FailureBook::ZonesRefused(book, 0, nowMs);
    return std::binary_search(zones.begin(), zones.end(), zone);
}

// The plan's order (GatherLive.cpp FillGatherSight, FillGatherCircuit): a stalled zone plans no circuit, before sight
std::vector<std::uint32_t> PlanInZone(std::vector<Node> const& nodes, Gather::Memory const& memory,
                                      Planner::FailureBook::Book const& book, std::uint32_t zone,
                                      std::vector<std::uint32_t> const& up, std::uint32_t nowMs)
{
    if (ZoneRefused(book, zone, nowMs))
        return {};
    std::vector<std::uint32_t> down;
    for (Gather::Memory::Entry const& entry : memory.ring)
        if (memory.Away(entry.spawn, nowMs))
            down.push_back(entry.spawn);
    std::sort(down.begin(), down.end());
    std::vector<Node> seen = nodes;
    Gather::ApplySight(seen, up, down);
    return Gather::BuildCircuit({0.0f, 0.0f, 0.0f}, seen, BotWith(100, 0, 0)).stops;
}

RefusalTrace RefusalLoop(DangerRule rule)
{
    std::uint32_t constexpr START = 1000000;
    std::uint32_t constexpr BLOCK = 600000;
    std::uint32_t constexpr STEP = 7000;
    std::uint32_t constexpr END = START + BLOCK + 300000;
    std::vector<Node> nodes;
    std::vector<std::uint32_t> all;
    for (std::uint32_t i = 0; i < 60; ++i)
    {
        nodes.push_back(NodeAt(400 + i, HERBALISM, 1, 30.0f + 30.0f * static_cast<float>(i), 0.0f, 600, 1.0f, 400));
        all.push_back(400 + i);
    }
    auto const shares = [](std::vector<std::uint32_t> const& plan, std::vector<std::uint32_t> const& stops)
    {
        return std::any_of(plan.begin(), plan.end(), [&stops](std::uint32_t stop)
                           { return std::find(stops.begin(), stops.end(), stop) != stops.end(); });
    };
    std::uint32_t constexpr ZONE = 17;
    RefusalTrace trace;
    Gather::Memory memory;
    Planner::FailureBook::Book book;
    std::vector<std::pair<std::uint32_t, std::vector<std::uint32_t>>> refused;
    for (std::uint32_t now = START; now < END; now += STEP)
    {
        std::vector<std::uint32_t> const plan = PlanInZone(nodes, memory, book, ZONE, {}, now);
        for (auto const& [atMs, stops] : refused)
            if (now - atMs < BLOCK && shares(plan, stops))
                ++trace.repeats;
        if (!refused.empty() && now - refused.front().first >= BLOCK && shares(plan, refused.front().second))
            trace.back = true;
        if (!refused.empty() && now - refused.back().first < BLOCK)
        {
            trace.sightHeld =
                trace.sightHeld && !shares(PlanInZone(nodes, memory, book, ZONE, all, now), refused.back().second);
            trace.otherZone = trace.otherZone && !PlanInZone(nodes, memory, book, ZONE + 1, {}, now).empty();
        }
        memory.Note(90000 + now / STEP, now, BLOCK);  // a take elsewhere: a respawn note
        if (plan.empty())
            continue;
        refused.emplace_back(now, plan);
        ++trace.refusals;
        if (rule == DangerRule::ZoneStall)
            NoteZoneDanger(book, ZONE, now);
        else
            for (std::uint32_t const stop : plan)
                memory.Note(stop, now, BLOCK);
    }
    return trace;
}

void DangerCases()
{
    RefusalTrace const stall = RefusalLoop(DangerRule::ZoneStall);
    Check(stall.refusals > 1, "the refusal loop is planned more than once over 15 minutes");
    Check(stall.repeats == 0,
          "circuits refused one after another in a field of 60: no plan within the block time holds a stop of one");
    Check(stall.back, "after the block time the refused circuit's stops come back");
    Check(stall.sightHeld, "within the block time a refused circuit stays out with all its points seen up");
    Check(stall.otherZone, "within the block time another zone's circuit is planned");
    Planner::FailureBook::Book book;
    std::uint32_t constexpr FIRST = Planner::FailureBook::FIRST_PAUSE_MS;
    NoteZoneDanger(book, 17, 1000);
    NoteZoneDanger(book, 18, 2000);
    Check(ZoneRefused(book, 17, 3000) && ZoneRefused(book, 18, 3000), "two dangerous zones are both refused");
    std::uint32_t const again = 1000 + FIRST;
    NoteZoneDanger(book, 17, again);
    Check(ZoneRefused(book, 17, again + 2 * FIRST - 1) && !ZoneRefused(book, 17, again + 2 * FIRST),
          "the second refusal of a zone holds 20 minutes");
    RefusalTrace const ring = RefusalLoop(DangerRule::RingHold);
    Check(ring.repeats > 0,
          "control: held in the respawn ring of 32, a refused circuit's stops come back within the "
          "block time after the next refusal");
}

// Economy EC5 (DECISIONS EC.11): room for a single take. The rule invariants take the rule as an argument, so each has
// a negative control: a broken rule fails it
using RoomRule = Gather::RoomFor (*)(Gather::Room const&, double);
using Gather::RoomFor;

// Full bags that may push out an item of this worth
Gather::Room FullBags(std::uint32_t victimWorth, std::uint32_t marginPercent, bool inInstance = false)
{
    Gather::Room room;
    room.pushOut = {true, inInstance, victimWorth, marginPercent};
    return room;
}

// (1) a take that stacks is never refused for room, whatever the bags and the take's worth
bool StacksNeverRefused(RoomRule rule)
{
    std::mt19937 rng(SEED + 5);
    std::uniform_int_distribution<std::uint32_t> slots(0, 2);
    std::uniform_int_distribution<std::uint32_t> worth(0, 5000);
    for (int at = 0; at < 2000; ++at)
    {
        Gather::Room room = FullBags(worth(rng), worth(rng) % 200, at % 3 == 0);
        room.pushOut.may = at % 2 == 0;
        room.freeSlots = slots(rng);
        room.stacks = true;
        if (rule(room, static_cast<double>(worth(rng))) == RoomFor::None)
            return false;
    }
    return true;
}

// (2) a take never pushes out an item worth more than it: a push-out's take beats the item, in the world by the
// margin; vacuous without any push-out
bool NeverPushesOutWorthier(RoomRule rule)
{
    std::mt19937 rng(SEED + 6);
    std::uniform_int_distribution<std::uint32_t> victim(0, 5000);
    std::uniform_int_distribution<std::uint32_t> margin(0, 200);
    std::uniform_real_distribution<double> worth(0.0, 9000.0);
    int pushes = 0;
    for (int at = 0; at < 4000; ++at)
    {
        Gather::Room const room = FullBags(victim(rng), margin(rng), at % 4 == 0);
        double const take = worth(rng);
        if (rule(room, take) != RoomFor::PushOut)
            continue;
        ++pushes;
        double const needed = room.pushOut.inInstance
                                  ? room.pushOut.victimWorth
                                  : room.pushOut.victimWorth * (100.0 + room.pushOut.marginPercent) / 100.0;
        if (!(take > needed))
            return false;
    }
    return pushes > 0;
}

// (3) a take worth no more than the lowest-worth item held is refused (no_room)
bool RefusesLesserTake(RoomRule rule)
{
    std::mt19937 rng(SEED + 7);
    std::uniform_int_distribution<std::uint32_t> victim(1, 5000);
    std::uniform_real_distribution<double> share(0.0, 1.0);
    for (int at = 0; at < 2000; ++at)
    {
        Gather::Room const room = FullBags(victim(rng), at % 100, at % 5 == 0);
        if (rule(room, share(rng) * room.pushOut.victimWorth) != RoomFor::None)
            return false;
    }
    return true;
}

// Negative controls: a rule that does not see a held stack, and one that pushes out whatever the worth
RoomFor IgnoresStacks(Gather::Room const& room, double worth)
{
    Gather::Room blind = room;
    blind.stacks = false;
    return Gather::TakeRoom(blind, worth);
}

RoomFor PushesAnything(Gather::Room const& room, double worth)
{
    if (!room.stacks && !room.freeSlots && room.pushOut.may)
        return RoomFor::PushOut;
    return Gather::TakeRoom(room, worth);
}

void RoomCases()
{
    Check(StacksNeverRefused(&Gather::TakeRoom), "room: a take that stacks is never refused for room");
    Check(!StacksNeverRefused(&IgnoresStacks), "room: control: a rule blind to held stacks fails the stack invariant");
    Check(NeverPushesOutWorthier(&Gather::TakeRoom), "room: a take never pushes out an item worth more than it");
    Check(!NeverPushesOutWorthier(&PushesAnything),
          "room: control: a rule that pushes out anything fails the worth invariant");
    Check(RefusesLesserTake(&Gather::TakeRoom), "room: a take worth less than every item held is refused");
    Check(!RefusesLesserTake(&PushesAnything), "room: control: a rule that pushes out anything takes the lesser take");

    // One free slot is room at any bag fill
    Check(Gather::TakeRoom(Slots(1), 0.0) == RoomFor::Slot, "room: one free slot takes even a worthless take");

    // Economy EC56: the lap's room. Written first: with a free slot every stop stays at any bag fill; without one only
    // a node whose main yield a held stack takes. The control is the old 80 % limit
    auto const stopsLeft = [](auto const& keep, std::uint32_t free, std::vector<std::uint32_t> const& stacks)
    {
        Node node = NodeAt(20, MINING, 1, 30.0f, 0.0f, 300, 1.0f, 200);
        node.yields = {{2770, 2.0, 0, 5, 0}, {2835, 0.2, 0, 1, 0}};
        std::vector<Node> offered{node};
        keep(offered, free, stacks);
        return offered.size();
    };
    auto const lapRoom = [&stopsLeft](auto const& keep)
    {
        return stopsLeft(keep, 2, {}) == 1 && stopsLeft(keep, 0, {}) == 0 && stopsLeft(keep, 0, {2835}) == 0 &&
               stopsLeft(keep, 0, {2770}) == 1;
    };
    Check(lapRoom(Gather::KeepRoomy), "room: a lap with a free slot or a held stack of the main yield keeps its stop");
    auto const oldLimit = [](std::vector<Node>& nodes, std::uint32_t free, std::vector<std::uint32_t> const&)
    {
        if (Gather::BagUsedPercent(20, free) > 80)
            nodes.clear();
    };
    Check(!lapRoom(oldLimit), "room: control: the old 80 % limit refuses a lap at 90 % with two free slots");
    Check(Gather::TakeRoom(Slots(0), 1.0e6) == RoomFor::None, "room: full bags that may push out nothing refuse");
    Check(Gather::NoSlotFree(Gather::BagUsedPercent(96, 0)) && !Gather::NoSlotFree(Gather::BagUsedPercent(150, 1)),
          "room: no slot free reads 100 %, one free slot of 150 does not");
    Check(Gather::TakeRoom(FullBags(100, 50), 151.0) == RoomFor::PushOut &&
              Gather::TakeRoom(FullBags(100, 50), 150.0) == RoomFor::None &&
              Gather::TakeRoom(FullBags(100, 50, true), 101.0) == RoomFor::PushOut,
          "room: the take beats the item by the margin in the world, by any amount in an instance");
    Gather::Room priceless = FullBags(WorldTravel::WORTH_PRICELESS, 0, true);
    Check(Gather::TakeRoom(priceless, 1.0e12) == RoomFor::None, "room: a priceless item is never pushed out");

    // The skill point counts: a hide below the cap beats an item that the same hide at the cap does not
    Hide hide;
    hide.creatureLevel = 10;
    hide.yields = {{2318, 1.0, 0, 15, 0}};
    Gatherer const capped = BotWith(1, 1, 300);
    Gatherer learner = BotWith(1, 1, 1);
    learner.skills[2].max = 75;
    double const cappedWorth = Gather::HideCopper(hide, capped);
    double const learnerWorth = Gather::HideCopper(hide, learner);
    auto const lowest = static_cast<std::uint32_t>(std::ceil(cappedWorth)) + 1;
    Check(learnerWorth * 100.0 > lowest * 150.0,
          "room: the learner's skill point lifts the hide by half above the capped hide (" +
              std::to_string(cappedWorth) + " -> " + std::to_string(learnerWorth) + ")");
    Gather::Room const full = FullBags(lowest, 50);
    Check(Gather::JudgeHide(hide, capped, false, full).cause == Gather::PassCause::NoRoom &&
              !Gather::SkinPays(hide, capped, false, full),
          "room: a hide without a skill point, worth less than every item held, is no room");
    Check(Gather::JudgeHide(hide, learner, false, full).take, "room: the same hide with a skill point pushes out");
    Check(Gather::JudgeHide(hide, learner, false, FullBags(1000000, 50)).cause == Gather::PassCause::NoRoom,
          "room: the hide never pushes out an item worth more than it with its skill point");
    Gather::Room stack;
    stack.stacks = true;
    Check(Gather::JudgeHide(hide, capped, false, stack).take, "room: a hide that stacks onto a held one is skinned");

    // A node's take: its material and its skill point, as the pass-by gate reads it (GatherPassBy::TakeCopper)
    Node herb;
    herb.skill = HERBALISM;
    herb.required = 1;
    herb.yields = {{2447, 1.0, 0, 10, 0}};
    Gatherer herbalist = BotWith(1, 1, 1);
    herbalist.skills[0].max = 75;
    double const capWorth = Gather::NodeCopper(herb, BotWith(300, 1, 1));
    double const herbWorth = Gather::NodeCopper(herb, herbalist);
    auto const junk = static_cast<std::uint32_t>(std::floor(capWorth / 2.0));
    Check(Gather::TakeRoom(FullBags(junk, 50), capWorth) == RoomFor::PushOut,
          "room: a node's take pushes out junk worth a third of it");
    auto const worthier = static_cast<std::uint32_t>(std::ceil(herbWorth)) + 1;
    Check(Gather::TakeRoom(FullBags(worthier, 50), herbWorth) == RoomFor::None,
          "room: a node's take, skill point and all, pushes out nothing worth more");
}

// CN20e1: full bags weigh a take as the loot step weighs its loot, copper against copper, whatever the bot's need of
// copper makes a value unit worth
using CopperOf = double (*)(std::vector<Yield> const&, Gatherer const&);

double HideTake(std::vector<Yield> const& yields, Gatherer const& bot)
{
    return Gather::HideCopper({10, yields, {}}, bot);
}
double NodeTake(std::vector<Yield> const& yields, Gatherer const& bot)
{
    Node node = NodeAt(1, MINING, 1, 0.0f, 0.0f, 300, 1.0f, 0);
    node.yields = yields;
    return Gather::NodeCopper(node, bot);
}
double WayTake(std::vector<Yield> const& yields, Gatherer const& bot)
{
    std::vector<Yield> wanted = yields;
    for (Yield& yield : wanted)
        yield.pathCopper = 1;  // the path lacks it, a vendor pays more
    return Gather::WayKillCopper(CreatureAt(1, 0, 0, 10, 10, 300, wanted, wanted), bot);
}
// Negative control: the value units of before
double ValueTake(std::vector<Yield> const& yields, Gatherer const& bot)
{
    return Gather::HideWorth({10, yields, {}}, bot);
}

// A bot at its skills' cap, so a take is worth its units alone
Gatherer BotAtRates(float factor, float exchange)
{
    Gatherer bot = BotWith(300, 300, 300);
    bot.rates.factor = factor;
    bot.rates.exchange = exchange;
    return bot;
}

bool VerdictIsTheLootSteps(CopperOf take, std::uint32_t times)
{
    std::mt19937 rng(SEED + 9);
    std::uniform_int_distribution<std::uint32_t> units(1, 6);
    std::uniform_int_distribution<std::uint32_t> price(2, 400);
    std::uniform_int_distribution<std::uint32_t> victim(1, 2000);
    int pushes = 0;
    int refusals = 0;
    for (int at = 0; at < 4000; ++at)
    {
        std::uint32_t const count = units(rng);
        std::uint32_t const each = price(rng);
        Gather::Room const room = FullBags(victim(rng), 50, at % 4 == 0);
        WorldTravel::DestroyForSpaceInput loot;
        loot.InInstance = room.pushOut.inInstance;
        loot.LootWorth = count * each * times;
        loot.VictimWorth = room.pushOut.victimWorth;
        loot.MarginPercent = room.pushOut.marginPercent;
        bool const takes = WorldTravel::ShouldDestroyFor(loot);
        ++(takes ? pushes : refusals);
        std::vector<Yield> const yields = {{2318, static_cast<double>(count), 0, each, 0}};
        for (Gatherer const& bot : {BotAtRates(6.0f, 2.0f), BotAtRates(0.05f, 0.3f), BotAtRates(1.0f, 0.0f)})
            if ((Gather::TakeRoom(room, take(yields, bot)) == RoomFor::PushOut) != takes)
                return false;
    }
    return pushes > 0 && refusals > 0;
}

void RoomInCopperCases()
{
    Check(VerdictIsTheLootSteps(&HideTake, 1), "room: a hide gets the loot step's verdict, poor bot or rich");
    Check(VerdictIsTheLootSteps(&NodeTake, 1), "room: a node gets the loot step's verdict, poor bot or rich");
    Check(VerdictIsTheLootSteps(&WayTake, 2), "room: a kill's loot and hide get the loot step's verdict");
    Check(!VerdictIsTheLootSteps(&ValueTake, 1), "room: control: value units give another verdict");

    // A take worth only its skill point counts it, by the exchange; at an exchange of 0 it is worth nothing
    Hide grey;
    grey.creatureLevel = 10;
    grey.yields = {{2318, 1.0, 0, 0, 0}};
    Gatherer learner = BotWith(1, 1, 1);
    learner.skills[2].max = 75;
    double const atOne = Gather::HideCopper(grey, learner);
    Check(atOne > 0.0 && Near(atOne, Gather::HideWorth(grey, learner)), "room: a skill point alone has a copper worth");
    Check(Gather::TakeRoom(FullBags(static_cast<std::uint32_t>(atOne / 2.0), 50), atOne) == RoomFor::PushOut,
          "room: and pushes out what is worth less");
    learner.rates.exchange = 4.0f;
    Check(Near(Gather::HideCopper(grey, learner), atOne / 4.0), "room: the exchange turns its value units into copper");
    learner.rates.exchange = 0.0f;
    Check(Gather::HideCopper(grey, learner) == 0.0, "room: no exchange, no copper for the skill point");
    Node high = NodeAt(1, MINING, 200, 0.0f, 0.0f, 300, 1.0f, 500);
    Check(Gather::NodeCopper(high, learner) == 0.0, "room: a node above the skill is no take");
}

// ---- Economy EC6a: the catch-up trip (CatchUpRules.h) ----
namespace
{
using CatchUp::Spot;
using CatchUp::Tier;
constexpr std::uint32_t HOME = 10;    // the bot's zone
constexpr std::uint32_t PLAYED = 20;  // a zone it plays
constexpr float RUN = 7.0f;           // yards per second

SessionRules::SkillState LineAt(std::uint16_t skill, std::uint32_t value, std::uint32_t reference)
{
    SessionRules::SkillState line;
    line.skill = skill;
    line.value = value;
    line.max = 75;
    line.reference = reference;
    line.nodesAboveShare = value < reference ? 1.0f : 0.0f;
    return line;
}

Spot SpotAt(std::uint16_t skill, std::uint32_t required, std::uint32_t zone, float x, std::uint32_t map = 0)
{
    Spot spot;
    spot.skill = skill;
    spot.required = required;
    spot.zone = zone;
    spot.map = map;
    spot.at = {x, 0.0f, 0.0f};
    return spot;
}

CatchUp::Input TrappedMiner()
{
    CatchUp::Input in;
    in.zone = HOME;
    in.played = {PLAYED};
    in.lines = {LineAt(MINING, 1, 70)};
    in.runSpeed = RUN;
    in.spots = {SpotAt(MINING, 65, HOME, 500.0f)};  // its zone's veins all ask 65
    return in;
}

CatchUp::Plan const* PlanOf(std::vector<CatchUp::Plan> const& plans, std::uint16_t skill)
{
    for (CatchUp::Plan const& plan : plans)
        if (plan.skill == skill)
            return &plan;
    return nullptr;
}

void TripCases()
{
    // 1. trapped, an easier zone in reach: a trip there, its travel the straight yards at the run speed
    CatchUp::Input trapped = TrappedMiner();
    trapped.spots.push_back(SpotAt(MINING, 1, 30, 3000.0f));
    std::vector<CatchUp::Plan> plans = CatchUp::Plans(trapped);
    CatchUp::Plan const* trip = PlanOf(plans, MINING);
    Check(trip && trip->cause == SessionRules::Cause::None && trip->zone == 30 && trip->tier == Tier::Nearest &&
              std::fabs(trip->travelMinutes - 3000.0 / RUN / 60.0) < 1e-6 && trip->expectedPoints > 0.0,
          "EC6a 1: a trapped miner gets a trip to the easier zone, travel > 0");
    CatchUp::Input even = trapped;
    even.lines = {LineAt(MINING, 70, 70)};
    SessionRules::SessionInput none;
    none.ordersSinceSession = 10;
    none.skills = even.lines;
    Check(CatchUp::Plans(even).empty() && SessionRules::Decide(none).reason == SessionRules::Reason::AtReference,
          "EC6a 1 control: at the reference no trip, at_reference");
    // 2. no zone fits the skill: no_zone; a node at the skill in a played zone: a trip
    plans = CatchUp::Plans(TrappedMiner());
    Check(plans.size() == 1 && plans[0].cause == SessionRules::Cause::NoZone, "EC6a 2: no zone fits: no_zone");
    CatchUp::Input withPlayed = TrappedMiner();
    withPlayed.spots.push_back(SpotAt(MINING, 1, PLAYED, 4000.0f));
    plans = CatchUp::Plans(withPlayed);
    Check(plans.size() == 1 && plans[0].cause == SessionRules::Cause::None && plans[0].zone == PLAYED &&
              plans[0].tier == Tier::Played,
          "EC6a 2 control: one node at the skill in a played zone: a trip there");
    // 3. a line that does not lag gets none (the lagging one beside it still does)
    CatchUp::Input mixed = withPlayed;
    mixed.lines.push_back(LineAt(HERBALISM, 50, 50));
    mixed.spots.push_back(SpotAt(HERBALISM, 1, PLAYED, 100.0f));
    plans = CatchUp::Plans(mixed);
    Check(plans.size() == 1 && !PlanOf(plans, HERBALISM), "EC6a 3: a line that does not lag gets no trip");
    // 4. the bound: a zone past TRIP_TRAVEL_MINUTES is not chosen, a nearer one is; a route dearer than the straight
    // line counts, and the searches stop at TRIP_SEARCHES
    double const boundYards = SessionRules::TRIP_TRAVEL_MINUTES * 60.0 * RUN;
    CatchUp::Input bounded = TrappedMiner();
    bounded.spots.push_back(SpotAt(MINING, 1, 31, static_cast<float>(boundYards + 300.0)));
    plans = CatchUp::Plans(bounded);
    Check(plans.size() == 1 && plans[0].cause == SessionRules::Cause::NoZone, "EC6a 4: a zone past the bound: none");
    bounded.spots.push_back(SpotAt(MINING, 1, 32, static_cast<float>(boundYards - 300.0)));
    plans = CatchUp::Plans(bounded);
    Check(plans.size() == 1 && plans[0].zone == 32 && plans[0].travelMinutes <= SessionRules::TRIP_TRAVEL_MINUTES,
          "EC6a 4 control: the nearer zone within the bound is chosen");
    CatchUp::Input routed = bounded;
    routed.travel = [](Spot const& spot) { return std::fabs(spot.at.x) * 1.2 / RUN / 60.0; };
    plans = CatchUp::Plans(routed);
    Check(plans.size() == 1 && plans[0].cause == SessionRules::Cause::NoZone,
          "EC6a 4: a route 1.2 x the straight line past the bound is no trip");
    std::size_t asked = 0;
    CatchUp::Input noWay = TrappedMiner();
    for (std::uint32_t zone = 40; zone < 46; ++zone)
        noWay.spots.push_back(SpotAt(MINING, 1, zone, 1000.0f + 100.0f * static_cast<float>(zone)));
    noWay.travel = [&asked](Spot const&)
    {
        ++asked;
        return -1.0;
    };
    plans = CatchUp::Plans(noWay);
    Check(plans.size() == 1 && plans[0].cause == SessionRules::Cause::NoZone && asked == CatchUp::TRIP_SEARCHES,
          "EC6a 4: no way to any spot: no_zone after TRIP_SEARCHES searches");
    // 5. two lagging lines: two trips; one lagging: one
    CatchUp::Input both = withPlayed;
    both.lines.push_back(LineAt(HERBALISM, 1, 60));
    both.spots.push_back(SpotAt(HERBALISM, 1, 33, 2000.0f));
    plans = CatchUp::Plans(both);
    Check(plans.size() == 2 && PlanOf(plans, MINING) && PlanOf(plans, HERBALISM) &&
              PlanOf(plans, HERBALISM)->zone == 33 && PlanOf(plans, MINING)->zone == PLAYED,
          "EC6a 5: two lagging lines get two trips, each its own zone");
    both.lines[1] = LineAt(HERBALISM, 60, 60);
    Check(CatchUp::Plans(both).size() == 1, "EC6a 5 control: one lagging line, one trip");
    // 5b. a circuit's option per line: the line's skill, not its first stop's
    Gatherer const two = BotWith(20, 20, 0);
    std::vector<Node> const mixedNodes = {NodeAt(1, MINING, 1, 10.0f, 0.0f, 300, 1.0f, 10),
                                          NodeAt(2, HERBALISM, 1, 20.0f, 0.0f, 300, 1.0f, 10)};
    Circuit const circuit = Gather::BuildCircuit({0.0f, 0.0f, 0.0f}, mixedNodes, two);
    Planner::Goals::GatherNode const herbs = Gather::CircuitOption(circuit, mixedNodes, two, 0, HERBALISM);
    Planner::Goals::GatherNode const mines = Gather::CircuitOption(circuit, mixedNodes, two, 0, MINING);
    Planner::Goals::GatherNode const first = Gather::CircuitOption(circuit, mixedNodes, two, 0);
    Check(circuit.stops.size() == 2 && herbs.skill == HERBALISM && mines.skill == MINING && herbs.required == 1 &&
              herbs.skillPoints > 0.0f && herbs.skillPoints < first.skillPoints,
          "EC6a 5: a circuit gives each line its own option, its points the line's alone");
    // EC6b (EC6a review): with a line given, the target and place are the line's first usable stop; a line with no
    // stop in the circuit is no option (control: without a line the first stop names it)
    std::uint32_t const herbKey = 2;
    std::uint32_t const mineKey = 1;
    Gatherer const herbsOnly = BotWith(20, 0, 0);
    Planner::Goals::GatherNode const noMines = Gather::CircuitOption(circuit, mixedNodes, herbsOnly, 0, MINING);
    Check(herbs.id == herbKey && herbs.place.x == 20.0f && mines.id == mineKey && mines.place.x == 10.0f &&
              noMines.id == 0 && (first.id == herbKey || first.id == mineKey),
          "EC6b: a line's option takes its target and place from the line's stops only; none without one (herbs " +
              std::to_string(herbs.id) + ", mines " + std::to_string(mines.id) + ", none " +
              std::to_string(noMines.id) + ")");
    // EC6b review: the executor runs a circuit only when its first stop is the goal's target (PlannerStart.cpp
    // StartGoal), so a line's option walks its circuit from its own first stop; the circuit's stops all kept. Mutant:
    // the circuit's order unrotated (one of the two lines then starts at the other's stop)
    auto const startsAtTarget = [&circuit](Planner::Goals::GatherNode const& option)
    {
        return !option.stops.empty() && option.stops.front() == option.id &&
               option.stops.size() == circuit.stops.size() &&
               std::is_permutation(option.stops.begin(), option.stops.end(), circuit.stops.begin());
    };
    Check(startsAtTarget(herbs) && startsAtTarget(mines) && startsAtTarget(first),
          "EC6b review: each line's option starts its circuit at its target (herbs first " +
              std::to_string(herbs.stops.empty() ? 0 : herbs.stops.front()) + ", mines first " +
              std::to_string(mines.stops.empty() ? 0 : mines.stops.front()) + ")");
    std::uint16_t const firstStop = circuit.stops.empty() ? 0 : (circuit.stops[0] == 1 ? MINING : HERBALISM);
    Check(first.skill == firstStop && first.skill != (firstStop == MINING ? HERBALISM : MINING),
          "EC6a 5 control: without a line one option, named by its first stop's skill");
    // EC6b review (NOTE): a skinning trip's circuit is creature stops alone, and BuildCircuit keeps creature stops only
    // when one gives a material the skill path wants or the bot is short of gold. What the rule does: a level-25
    // skinner at skill 1 with gold whose path wants no hide (no leatherworking) gets no circuit at the trip's place,
    // so no trip (OfferTrips: no option, cause no_zone); short of gold it gets one, and so does a skinner whose path
    // wants the hide (controls). An open design point for the planner (NOTES), not widened here
    Yield const hide{2318, 1.0, 0, 15, 15};         // item, per kill, the path's copper (none), vendor, market
    Yield const wantedHide{2318, 1.0, 40, 15, 15};  // the path pays 40 copper a hide (a leatherworker's)
    std::vector<Node> const beasts = {CreatureAt(0x80000001u, 30.0f, 0.0f, 8, 9, 100.0f, {}, {hide}),
                                      CreatureAt(0x80000002u, 60.0f, 0.0f, 8, 9, 100.0f, {}, {hide})};
    std::vector<Node> wantedBeasts = beasts;
    for (Node& node : wantedBeasts)
        node.creature.hide = {wantedHide};
    float const stay = static_cast<float>(SessionRules::TRIP_STAY_MINUTES);
    auto const skinTrip = [stay](std::vector<Node> const& nodes, Gatherer const& bot)
    {
        Circuit const trip = Gather::BuildCircuit({0.0f, 0.0f, 0.0f}, nodes, bot, Gather::CIRCUIT_YARDS, stay);
        return Gather::CircuitOption(trip, nodes, bot, 0, SKINNING);
    };
    Planner::Goals::GatherNode const rich = skinTrip(beasts, FighterWith(25, 0, 1, false));
    Planner::Goals::GatherNode const poor = skinTrip(beasts, FighterWith(25, 0, 1, true));
    Planner::Goals::GatherNode const leather = skinTrip(wantedBeasts, FighterWith(25, 0, 1, false));
    Check(rich.id == 0 && poor.id != 0 && poor.skillPoints > 0.0f && leather.id != 0,
          "EC6b review: a skinner with gold and no path use for hides gets no trip circuit (id " +
              std::to_string(rich.id) + "); short of gold (" + std::to_string(poor.id) + ") or wanting the hide (" +
              std::to_string(leather.id) + ") it gets one (controls)");
    // ED5b: a skinner behind its level needs no gold and no path use for hides (EC.11); a hide above its skill, no
    // hide or a hide grey for it is no reason
    Gatherer behind = FighterWith(25, 0, 1, false);
    behind.skinningLags = true;
    Planner::Goals::GatherNode const lagTrip = skinTrip(beasts, behind);
    Circuit const lagLap = Gather::BuildCircuit({0.0f, 0.0f, 0.0f}, beasts, behind);
    Circuit const richLap = Gather::BuildCircuit({0.0f, 0.0f, 0.0f}, beasts, FighterWith(25, 0, 1, false));
    Check(lagTrip.id != 0 && lagTrip.skillPoints > 0.0f && !lagLap.stops.empty() && richLap.stops.empty(),
          "ED5b: a lagging skinner with gold and no leatherworking gets a lap and a trip (stops " +
              std::to_string(lagLap.stops.size()) + "); one at its level gets none (" +
              std::to_string(richLap.stops.size()) + ")");
    std::vector<Node> const noPoint = {CreatureAt(0x80000021u, 30.0f, 0.0f, 11, 12, 100.0f, {}, {hide}),
                                       CreatureAt(0x80000022u, 60.0f, 0.0f, 8, 9, 100.0f, {}, {})};
    Gatherer greyHide = FighterWith(25, 0, 300, false);
    greyHide.skinningLags = true;
    Check(Gather::BuildCircuit({0.0f, 0.0f, 0.0f}, noPoint, behind).stops.empty() &&
              Gather::BuildCircuit({0.0f, 0.0f, 0.0f}, beasts, greyHide).stops.empty(),
          "ED5b: hides above the skill, no hide or grey hides make no lap of a lagging skinner");
    Gatherer const atLevel = FighterWith(25, 0, 1, false);
    Check(Gather::ChoosesKind(false, true, false, behind) && !Gather::ChoosesKind(false, false, false, behind) &&
              !Gather::ChoosesKind(false, true, false, atLevel) && Gather::ChoosesKind(false, true, true, atLevel) &&
              Gather::ChoosesKind(true, false, false, atLevel) &&
              Gather::ChoosesKind(false, false, false, FighterWith(25, 0, 1, true)),
          "ED5b: a lagging skinner's circuit takes the skin kinds; at its level a material, gold need or a trip does");
    // EC6b run 4 (Cenelor, skill 1, short of gold): the skinning trip's stops were troggs and spiders without a hide,
    // 15 kills and no skin. A skinning line's stops keep only kinds skinnable at the skill: a beast without a hide and
    // a level-11 beast (asks 10) go, a level-9 beast stays (control); at skill 10 the level-11 beast stays (control)
    std::vector<Node> lineStops = {CreatureAt(0x80000011u, 30.0f, 0.0f, 11, 12, 100.0f, {}, {}),
                                   CreatureAt(0x80000012u, 40.0f, 0.0f, 10, 11, 100.0f, {}, {hide}),
                                   CreatureAt(0x80000013u, 50.0f, 0.0f, 8, 9, 100.0f, {}, {hide})};
    std::vector<Node> atOne = lineStops;
    Gather::KeepSkinnableAtSkill(atOne, FighterWith(25, 0, 1, true));
    std::vector<Node> atTen = lineStops;
    Gather::KeepSkinnableAtSkill(atTen, FighterWith(25, 0, 10, true));
    Check(atOne.size() == 1 && atOne[0].id == 0x80000013u && atTen.size() == 2 && atTen[0].id == 0x80000012u,
          "EC6b run 4: a skinning line's stops keep the kinds skinnable at the skill (skill 1: " +
              std::to_string(atOne.size()) + " of 3, the level-9 beast; skill 10: " + std::to_string(atTen.size()) +
              ", the level-11 beast too); no hide never stays");
    // 6. tier order: the bot's zone (past the lap's radius) beats a played zone beats the nearest zone
    CatchUp::Input tiers = TrappedMiner();
    tiers.spots = {SpotAt(MINING, 1, HOME, 2500.0f), SpotAt(MINING, 1, PLAYED, 1500.0f), SpotAt(MINING, 1, 34, 600.0f)};
    plans = CatchUp::Plans(tiers);
    Check(plans.size() == 1 && plans[0].tier == Tier::Zone && plans[0].zone == HOME,
          "EC6a 6: a node in its own zone past the lap's radius comes first");
    tiers.spots.erase(tiers.spots.begin());
    plans = CatchUp::Plans(tiers);
    Check(plans.size() == 1 && plans[0].tier == Tier::Played, "EC6a 6: then a played zone, though farther");
    tiers.spots.erase(tiers.spots.begin());
    plans = CatchUp::Plans(tiers);
    Check(plans.size() == 1 && plans[0].tier == Tier::Nearest && plans[0].zone == 34, "EC6a 6: then the nearest zone");
    // 7. only the bot's map: the gather status ends map_changed on a trip that changes map
    CatchUp::Input otherMap = TrappedMiner();
    otherMap.spots.push_back(SpotAt(MINING, 1, 35, 100.0f, 1));
    Check(CatchUp::Plans(otherMap)[0].cause == SessionRules::Cause::NoZone, "EC6a 7: a spot on another map: no trip");
    otherMap.spots.back().map = 0;
    Check(CatchUp::Plans(otherMap)[0].zone == 35, "EC6a 7 control: the same spot on its map: a trip");
    // 8. a grey spot gives no point: no trip there
    CatchUp::Input grey = TrappedMiner();
    grey.lines = {LineAt(MINING, 150, 175)};
    grey.lines[0].max = 225;
    grey.spots = {SpotAt(MINING, 1, 36, 100.0f)};
    Check(CatchUp::Plans(grey)[0].cause == SessionRules::Cause::NoZone, "EC6a 8: a grey vein is no trip");
    grey.spots.push_back(SpotAt(MINING, 125, 37, 900.0f));
    Check(CatchUp::Plans(grey)[0].zone == 37, "EC6a 8 control: an iron vein at 150 is");
    // 9. the session takes the trip: its travel counts, past the 6-minute walk limit
    SessionRules::SessionInput session;
    session.ordersSinceSession = 10;
    session.skills = trapped.lines;
    for (CatchUp::Plan const& plan : CatchUp::Plans(trapped))
        session.candidates.push_back(CatchUp::CandidateOf(plan));
    SessionRules::SessionVerdict const verdict = SessionRules::Decide(session);
    Check(verdict.chosen && session.candidates[0].walkMinutes > SessionRules::WALK_LIMIT_MINUTES &&
              session.candidates[0].zone == 30,
          "EC6a 9: the session chooses the trip past the 6-minute walk limit");
}

// A seeded search: a trip's travel never exceeds the bound, its points never the lag or the room, only usable spots
// of the bot's map are taken (the trip's spot is one of the input's on the bot's map), and the same input gives the
// same plans, field by field. Control: the nearest usable spot without the bound must be caught by the same checker
bool TripHolds(CatchUp::Input const& in, std::vector<CatchUp::Plan> const& plans)
{
    for (CatchUp::Plan const& plan : plans)
    {
        if (plan.cause != SessionRules::Cause::None)
            continue;
        SessionRules::SkillState const* line = nullptr;
        for (SessionRules::SkillState const& held : in.lines)
            if (held.skill == plan.skill)
                line = &held;
        bool const onMap = std::any_of(in.spots.begin(), in.spots.end(),
                                       [&](Spot const& spot)
                                       {
                                           return spot.map == in.map && spot.zone == plan.zone &&
                                                  spot.skill == plan.skill && spot.required == plan.required &&
                                                  spot.at.x == plan.at.x && spot.at.y == plan.at.y;
                                       });
        if (!line || !onMap || plan.travelMinutes > SessionRules::TRIP_TRAVEL_MINUTES || plan.travelMinutes < 0.0 ||
            plan.required > line->value ||
            plan.expectedPoints > static_cast<double>(SessionRules::Lag(line->reference, line->value)) + 1e-9)
            return false;
    }
    return true;
}

void TripSearch()
{
    std::mt19937 rng(SEED + 6);
    auto roll = [&](std::uint32_t n) { return static_cast<std::uint32_t>(rng() % n); };
    int broken = 0;
    int caught = 0;
    for (int world = 0; world < WORLDS; ++world)
    {
        CatchUp::Input in;
        in.zone = HOME;
        in.played = {PLAYED, PLAYED + 1};
        in.runSpeed = RUN;
        for (std::uint16_t const skill : {HERBALISM, MINING, SKINNING})
            if (roll(2))
                in.lines.push_back(LineAt(skill, 1 + roll(70), 1 + roll(75)));
        for (std::uint32_t at = roll(12); at > 0; --at)
        {
            std::uint16_t const skills[] = {HERBALISM, MINING, SKINNING};
            Spot spot =
                SpotAt(skills[roll(3)], 1 + roll(80), roll(4) ? HOME + roll(30) : PLAYED, 0.0f, roll(5) ? 0 : 1);
            spot.at = {static_cast<float>(roll(14000)) - 7000.0f, static_cast<float>(roll(14000)) - 7000.0f, 0.0f};
            in.spots.push_back(spot);
        }
        std::vector<CatchUp::Plan> const plans = CatchUp::Plans(in);
        if (!TripHolds(in, plans))
            ++broken;
        std::vector<CatchUp::Plan> const again = CatchUp::Plans(in);
        bool same = again.size() == plans.size();
        for (std::size_t i = 0; same && i < plans.size(); ++i)
            same = again[i].skill == plans[i].skill && again[i].cause == plans[i].cause &&
                   again[i].zone == plans[i].zone && again[i].required == plans[i].required &&
                   again[i].at.x == plans[i].at.x && again[i].at.y == plans[i].at.y &&
                   again[i].travelMinutes == plans[i].travelMinutes;
        if (!same)
            ++broken;
        // the control: the nearest usable spot of the line on any distance
        std::vector<CatchUp::Plan> unbounded = plans;
        for (CatchUp::Plan& plan : unbounded)
            for (Spot const& spot : in.spots)
                if (spot.skill == plan.skill && spot.map == 0 && spot.required <= 75 &&
                    CatchUp::StraightMinutes(in.here, spot.at, RUN) > SessionRules::TRIP_TRAVEL_MINUTES)
                {
                    plan.cause = SessionRules::Cause::None;
                    plan.travelMinutes = CatchUp::StraightMinutes(in.here, spot.at, RUN);
                    plan.required = 0;
                    plan.expectedPoints = 0.0;
                }
        if (!TripHolds(in, unbounded))
            ++caught;
    }
    Check(broken == 0, "EC6a search: travel within the bound, points within the lag, deterministic (" +
                           std::to_string(broken) + " broken)");
    Check(caught > 0, "EC6a search control: a trip past the bound is caught (" + std::to_string(caught) + ")");
}

// `--trips <zones.tsv> <out.md> [note]`: the print over a zone table (scratchpad/economy/ec6/zones.py writes it). Rows:
// `zone map id low high side name`; `spot map zone skill required x y count level` (level: a skinnable creature's top
// level, 0 for a node); `bot side level skill value label map zone x y played...`. A skinning spot counts only when the
// bot takes the fight (Materials::FightRefused, alone, not elite: SkinnablesOf's KillOf). Each bot's reference is the
// lower median ask over its played zones of every continent and its own (FillReferences: nodes by spawn, skinnables
// one ask per zone and level); the trip is CatchUp::Plans over the spots, which reads only the bot's map
int PrintTrips(std::string const& table, std::string const& out, std::string const& note)
{
    std::ifstream in(table);
    if (!in)
    {
        std::cout << "no zone table " << table << '\n';
        return 1;
    }
    std::map<std::uint32_t, std::string> names;
    std::vector<Spot> spots;
    std::vector<std::uint32_t> levels;  // per spot: the creature's top level, 0 for a node
    struct Bot
    {
        std::string side;
        std::uint32_t level{0};
        std::uint16_t skill{0};
        std::uint32_t value{0};
        std::string label;
        CatchUp::Input input;
    };
    std::vector<Bot> bots;
    std::string line;
    while (std::getline(in, line))
    {
        std::istringstream row(line);
        std::string kind;
        row >> kind;
        if (kind == "zone")
        {
            std::uint32_t map = 0, id = 0, low = 0, high = 0;
            std::string side;
            std::string name;
            row >> map >> id >> low >> high >> side;
            std::getline(row >> std::ws, name);
            names[id] = name;
        }
        else if (kind == "spot")
        {
            Spot spot;
            std::uint32_t level = 0;
            row >> spot.map >> spot.zone >> spot.skill >> spot.required >> spot.at.x >> spot.at.y >> spot.count >>
                level;
            spots.push_back(spot);
            levels.push_back(level);
        }
        else if (kind == "bot")
        {
            Bot bot;
            row >> bot.side >> bot.level >> bot.skill >> bot.value >> bot.label >> bot.input.map >> bot.input.zone >>
                bot.input.here.x >> bot.input.here.y;
            for (std::uint32_t zone = 0; row >> zone;)
                bot.input.played.push_back(zone);
            bots.push_back(std::move(bot));
        }
    }
    auto const nameOf = [&names](std::uint32_t zone) { return names.count(zone) ? names[zone] : std::to_string(zone); };
    char const* const lineName[] = {"herbalism", "mining", "skinning"};
    auto const lineOf = [](std::uint16_t skill) { return skill == HERBALISM ? 0 : skill == MINING ? 1 : 2; };
    std::ostringstream rows;
    std::map<std::string, int> tally;
    std::map<std::string, std::string> playedBy;  // "side level" -> the zones it plays
    for (Bot& bot : bots)
    {
        std::vector<SessionRules::Ask> asks;
        std::set<std::pair<std::uint32_t, std::uint32_t>> kinds;  // skinnables: (zone, level)
        std::vector<Spot> mine;
        for (std::size_t at = 0; at < spots.size(); ++at)
        {
            Spot const& spot = spots[at];
            if (spot.skill != bot.skill || (levels[at] && Materials::FightRefused(levels[at], 0.0f, bot.level, 1)))
                continue;
            mine.push_back(spot);
            bool const played =
                spot.zone == bot.input.zone ||
                std::find(bot.input.played.begin(), bot.input.played.end(), spot.zone) != bot.input.played.end();
            if (played && !levels[at])
                asks.push_back({spot.required, spot.count});
            else if (played)
                kinds.insert({spot.zone, levels[at]});
        }
        for (auto const& [zone, level] : kinds)
            asks.push_back({Materials::SkinRequirement(level), 1});
        SessionRules::SkillState state;
        state.skill = bot.skill;
        state.value = bot.value;
        state.max = std::max<std::uint32_t>(75, ((bot.value + 74) / 75) * 75);
        state.reference = SessionRules::AskedReference(asks);
        state.nodesAboveShare = SessionRules::AboveShare(asks, bot.value);
        Gather::SkillValue const value{bot.skill, bot.value, state.max};
        std::size_t near = 0;  // usable spots the in-place lap reaches (CIRCUIT_YARDS): the live caller asks no trip
        for (Spot const& spot : mine)
            if (spot.map == bot.input.map && spot.required <= bot.value &&
                Gather::ExpectedPoints(value, spot.required, bot.input.server) > 0.0 &&
                Planner::QuestPlan::Yards(bot.input.here, spot.at) <= Gather::CIRCUIT_YARDS)
                ++near;
        bot.input.lines = {state};
        bot.input.runSpeed = RUN;
        bot.input.spots = std::move(mine);
        std::vector<CatchUp::Plan> const plans = CatchUp::Plans(bot.input);
        std::string played;
        for (std::uint32_t zone : bot.input.played)
            played += (played.empty() ? "" : ", ") + nameOf(zone);
        playedBy[bot.side + " " + std::to_string(bot.level)] = played;
        rows << "| " << bot.side << " | " << bot.level << " | " << lineName[lineOf(bot.skill)] << " | " << bot.value
             << " (" << bot.label << ") | " << state.reference << " | " << nameOf(bot.input.zone) << " | "
             << bot.input.played.size() << " | " << near << " | ";
        if (plans.empty())
        {
            rows << "no | not behind | | | | | |\n";
            ++tally["not behind"];
        }
        else if (near)
        {
            // the lap where the bot stands gives the line a stop: the live caller asks for no trip
            rows << "no | lap in reach | | | | | |\n";
            ++tally["lap in reach"];
        }
        else if (plans[0].cause != SessionRules::Cause::None)
        {
            rows << "no | " << SessionRules::CauseWord(plans[0].cause) << " | | | | | |\n";
            ++tally[SessionRules::CauseWord(plans[0].cause)];
        }
        else
        {
            char minutes[16];
            char points[16];
            std::snprintf(minutes, sizeof(minutes), "%.1f", plans[0].travelMinutes);
            std::snprintf(points, sizeof(points), "%.1f", plans[0].expectedPoints);
            rows << "yes | | " << CatchUp::TierWord(plans[0].tier) << " | " << nameOf(plans[0].zone) << " | "
                 << plans[0].required << " | " << minutes << " | " << points << " |\n";
            ++tally[std::string("trip, ") + CatchUp::TierWord(plans[0].tier)];
        }
    }
    std::ostringstream md;
    md << "# EC6 print: catch-up trips of gatherers behind their zone\n\n"
       << note << "\n\nBounds [E]: travel at most " << SessionRules::TRIP_TRAVEL_MINUTES << " min, working time "
       << SessionRules::TRIP_STAY_MINUTES << " min (ends sooner at the reference), " << CatchUp::TRIP_SEARCHES
       << " route searches per line; travel here = straight yards at " << RUN
       << " yd/s (the live fill prices the route), expected points at 1 take per minute, capped at the lag. "
       << "Reference = the lower median ask over the quest zones (FillReferences' rule). \"in reach\" = usable spots "
       << "within " << Gather::CIRCUIT_YARDS << " yd of where the bot stands: the in-place lap serves a lagging line "
       << "with any (\"lap in reach\"), and the live caller asks for a trip only when the lap gives the line no "
       << "stop.\n\n";
    md << "Rows: " << bots.size() << ";";
    for (auto const& [word, count] : tally)
        md << ' ' << word << ' ' << count << ';';
    md << "\n\n| side | level | line | skill | reference | stands in | zones played | in reach | trip | cause | tier "
          "| zone | required | travel min | expected points "
          "|\n|---|---|---|---|---|---|---|---|---|---|---|---|---|---|"
          "---|\n"
       << rows.str() << "\n## Zones played (SkillPathBridge::Plays, open to the side, every continent)\n\n";
    for (auto const& [who, played] : playedBy)
        md << "- " << who << ": " << played << '\n';
    std::ofstream written(out, std::ios::binary);
    written << md.str();
    std::cout << "trips: " << bots.size() << " bots, " << out << '\n';
    return 0;
}
}  // namespace

namespace
{
// Economy EC9a: kills on the way (GatherRules.h JudgeWayKill, KillOnTheWay; questing WQ.45 point 4). Hand cases for
// each cause, then a seeded search over random bots, creatures and gates for the invariants: no kill offered when the
// path lacks nothing the creature gives (XP, coins and other loot never start one), none for a sick bot, under
// nofight or in a fight, none the bot's own fight judgement refuses, none of a creature another fights or of a corpse,
// none without room; an offer's material pays for its detour and kill at the place's minute cost (by hand), every such
// kill is offered, a shorter detour never turns an offer away, and the pick is the best offer whatever the input's
// order. Six controls (the gate ignored, the whole kill's worth, a bot that thinks itself stronger, another's fight
// ignored, no minute cost, the hide at any skill) must be caught by the same checkers
constexpr std::uint32_t WAY_SEED = 20261221;
constexpr int WAY_CASES = 6000;

Gather::WayCreature WayAt(Node node, float detour, bool alive = true, bool others = false)
{
    return {{std::move(node), detour}, alive, others};
}

Gather::KillGate OpenGate()
{
    Gather::KillGate gate;
    gate.room = Slots(4);
    return gate;
}

// By hand, with the search's prices (a path price above the vendor's, no listing): units x path copper x exchange of
// the units the path lacks, the hide's only at the skill
double LackingWorthByHand(Node const& node, Gatherer const& bot)
{
    double worth = 0.0;
    auto const add = [&](std::vector<Yield> const& yields)
    {
        for (Yield const& yield : yields)
            if (yield.perNode > 0.0 && yield.pathCopper > 0)
                worth += yield.perNode * yield.pathCopper * bot.rates.exchange;
    };
    add(node.yields);
    if (CanSkinByHand(node, bot))
        add(node.creature.hide);
    return worth;
}

double WayMinutesByHand(Gather::WayCreature const& way, Gatherer const& bot)
{
    Node const& node = way.seen.node;
    double const middle = (node.creature.minLevel + TopLevel(node)) / 2.0;
    double const share = std::max(0.3, 1.0 + (middle - std::max<std::uint32_t>(bot.level, 1)) * 0.15);
    double const elite = 1.0 + std::clamp(node.creature.eliteShare, 0.0f, 1.0f) * 2.0;
    bool const skin = CanSkinByHand(node, bot) && AnyWanted(node.creature.hide);
    return way.seen.detourYards / (7.0 * 60.0) + 30.0 * share * elite / 60.0 + 3.0 / 60.0 + (skin ? 5.0 / 60.0 : 0.0);
}

void WayKillCases()
{
    using Gather::WayKillCause;
    Gatherer skinner = FighterWith(20, 0, 100, false);
    Gatherer const tailor = FighterWith(20, 0, 0, false);
    std::vector<Yield> const junk = {{GREY_LOOT, 0.6, 0, 15, 0}};
    Node beast = CreatureAt(1, 0, 0, 18, 18, 300, junk, {{LIGHT_LEATHER, 1.2, 40, 10, 0}});
    auto const judge = [](Node const& node, float detour, Gather::KillGate const& gate, Gatherer const& bot)
    { return Gather::JudgeWayKill(WayAt(node, detour), gate, bot); };
    Check(judge(beast, 30.0f, OpenGate(), skinner).offer,
          "way kill: a skinner takes a beast whose hide its path lacks");
    Node plain = beast;
    plain.creature.hide[0].pathCopper = 0;
    Check(judge(plain, 30.0f, OpenGate(), skinner).cause == WayKillCause::LacksNothing,
          "way kill: a hide the path does not lack starts no fight, XP and coins not counted");
    Check(Gather::Net({plain, 30.0f}, skinner) > 0.0, "way kill: control: the whole kill's worth would pay for it");
    Node humanoid = CreatureAt(2, 0, 0, 19, 19, 300, {{LINEN, 0.4, 60, 13, 0}, {GREY_LOOT, 0.6, 0, 15, 0}});
    Check(judge(humanoid, 30.0f, OpenGate(), tailor).offer, "way kill: a tailor takes a humanoid whose cloth it lacks");
    Check(judge(beast, 30.0f, OpenGate(), tailor).cause == WayKillCause::LacksNothing,
          "way kill: a hide without skinning is nothing the bot lacks");
    Check(judge(CreatureAt(3, 0, 0, 30, 30, 300, junk, {{LIGHT_LEATHER, 1.2, 40, 10, 0}}), 30.0f, OpenGate(),
                FighterWith(29, 0, 1, false))
                  .cause == WayKillCause::LacksNothing,
          "way kill: a hide above the bot's skinning is nothing it lacks");
    Gather::KillGate gate = OpenGate();
    gate.sick = true;
    Check(judge(beast, 30.0f, gate, skinner).cause == WayKillCause::Sick, "way kill: none for a sick bot");
    gate = OpenGate();
    gate.fightsHeld = true;
    Check(judge(beast, 30.0f, gate, skinner).cause == WayKillCause::FightsHeld, "way kill: none under nofight");
    gate = OpenGate();
    gate.inCombat = true;
    Check(judge(beast, 30.0f, gate, skinner).cause == WayKillCause::InCombat, "way kill: none in a fight");
    Check(Gather::JudgeWayKill(WayAt(beast, 30.0f, false), OpenGate(), skinner).cause == WayKillCause::NotAlive,
          "way kill: a corpse is the corpse judgement's");
    Check(Gather::JudgeWayKill(WayAt(beast, 30.0f, true, true), OpenGate(), skinner).cause == WayKillCause::OthersFight,
          "way kill: none of a creature another fights");
    Node high = beast;
    high.creature.minLevel = high.creature.maxLevel = 24;
    Check(judge(high, 30.0f, OpenGate(), FighterWith(20, 0, 300, false)).cause == WayKillCause::FightRefused,
          "way kill: four levels above is refused by the fight judgement");
    Node elite = beast;
    elite.creature.minLevel = 15;
    elite.creature.maxLevel = 16;
    elite.creature.eliteShare = 1.0f;
    Check(judge(elite, 30.0f, OpenGate(), skinner).cause == WayKillCause::FightRefused,
          "way kill: an elite near the level is refused for a bot alone");
    Node friendly = beast;
    friendly.creature.friendlyTo = ALLIANCE;
    Check(judge(friendly, 30.0f, OpenGate(), skinner).cause == WayKillCause::FightRefused,
          "way kill: a creature friendly to the side is refused");
    Node deadly = beast;
    deadly.risk.levelsAbove = 15.0f;
    Check(judge(deadly, 30.0f, OpenGate(), skinner).cause == WayKillCause::TooDangerous,
          "way kill: a refused place is too dangerous");
    gate = OpenGate();
    gate.room = Slots(0);
    Check(judge(beast, 30.0f, gate, skinner).cause == WayKillCause::NoRoom, "way kill: none without room");
    Check(judge(beast, 3000.0f, OpenGate(), skinner).cause == WayKillCause::NotWorthIt,
          "way kill: a detour the material does not pay for is not worth it");
    skinner.rates.minuteValue = 200.0f;
    Check(judge(beast, 30.0f, OpenGate(), skinner).cause == WayKillCause::NotWorthIt,
          "way kill: a bot whose minutes are dear passes the same beast");
    skinner.rates.minuteValue = 20.0f;
    Node twin = beast;
    twin.id = 9;
    Check(Gather::KillOnTheWay({WayAt(beast, 40.0f), WayAt(twin, 20.0f)}, OpenGate(), skinner) == 1,
          "way kill pick: the nearer of two equal beasts");
    Check(Gather::KillOnTheWay({WayAt(plain, 5.0f), WayAt(beast, 3000.0f)}, OpenGate(), skinner) == Gather::NO_PICK,
          "way kill pick: none when nothing is offered");
}

struct WayViolations
{
    int lacksNothing = 0;
    int gate = 0;
    int fight = 0;
    int others = 0;
    int room = 0;
    int bound = 0;
    int missed = 0;
    int detour = 0;
    int pick = 0;
};

struct WayCase
{
    Gather::WayCreature way;
    Gather::KillGate gate;
    Gatherer bot;
};

WayCase RandomWayCase(std::mt19937& rng)
{
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    auto const upTo = [&](std::uint32_t top) { return static_cast<std::uint32_t>(unit(rng) * top); };
    WayCase out;
    std::uint32_t const level = 1 + upTo(80);
    out.bot = FighterWith(level, 0, unit(rng) < 0.5f ? 1 + upTo(450) : 0, false);
    out.bot.rates.factor = 0.5f + 1.5f * unit(rng);
    out.bot.rates.minuteValue = 5.0f + 35.0f * unit(rng);
    std::uint32_t const low = level > 12 ? level - 12 + upTo(19) : 1 + upTo(level + 6);
    std::vector<Yield> loot = {{GREY_LOOT, 0.6, 0, 1 + upTo(50), 0}};
    if (unit(rng) < 0.4f)
    {
        std::uint32_t const path = 5 + upTo(300);
        loot.push_back({LINEN, 0.05 + 0.55 * unit(rng), unit(rng) < 0.7f ? path : 0u, path / 3, 0});
    }
    std::vector<Yield> hide;
    if (unit(rng) < 0.5f)
    {
        std::uint32_t const path = 10 + upTo(300);
        hide.push_back({LIGHT_LEATHER, 0.5 + 1.5 * unit(rng), unit(rng) < 0.5f ? path : 0u, path / 4, 0});
    }
    Node node = CreatureAt(1 + upTo(1000), 0, 0, low, low + upTo(3), 10.0f + 490.0f * unit(rng), std::move(loot),
                           std::move(hide), 200.0 * unit(rng));
    node.creature.eliteShare = unit(rng) < 0.15f ? 1.0f : 0.0f;
    node.creature.friendlyTo = unit(rng) < 0.1f ? ALLIANCE : 0;
    node.risk.levelsAbove = unit(rng) < 0.1f ? 15.0f : std::max(0.0f, static_cast<float>(TopLevel(node)) - level);
    node.risk.eliteShare = node.creature.eliteShare;
    out.way = WayAt(std::move(node), 400.0f * unit(rng), unit(rng) < 0.9f, unit(rng) < 0.1f);
    out.gate = OpenGate();
    out.gate.sick = unit(rng) < 0.1f;
    out.gate.fightsHeld = unit(rng) < 0.1f;
    out.gate.inCombat = unit(rng) < 0.1f;
    if (unit(rng) < 0.1f)
        out.gate.room = Slots(0);
    return out;
}

enum class WayControl
{
    None,
    GateIgnored,
    WholeKill,
    ThinksStronger,
    OthersIgnored,
    NoMinuteCost,
    HideAnySkill
};

Gather::WayKill WayJudge(WayCase const& c, WayControl control)
{
    Gather::WayCreature way = c.way;
    Gather::KillGate gate = c.gate;
    Gatherer bot = c.bot;
    switch (control)
    {
        case WayControl::GateIgnored:
            gate.sick = gate.fightsHeld = gate.inCombat = false;
            break;
        case WayControl::WholeKill:
        {
            Gather::WayKill const real = Gather::JudgeWayKill(way, gate, bot);
            bool const open = !gate.sick && !gate.fightsHeld && !gate.inCombat && way.alive && !way.othersFight;
            double const net = Gather::Net(way.seen, bot);
            return {open && net > 0.0, real.cause, net};
        }
        case WayControl::ThinksStronger:
            bot.level = 80;
            break;
        case WayControl::OthersIgnored:
            way.othersFight = false;
            break;
        case WayControl::NoMinuteCost:
            bot.rates.minuteValue = 0.0f;
            break;
        case WayControl::HideAnySkill:
            bot.skills = {{SKINNING, 450, 450}};
            break;
        default:
            break;
    }
    return Gather::JudgeWayKill(way, gate, bot);
}

// The checkers read the case as it is; `offer` is the judged rule's (or a control's)
void CheckWayKill(WayCase const& c, bool offer, WayViolations& v)
{
    Node const& node = c.way.seen.node;
    double const worth = LackingWorthByHand(node, c.bot);
    double const cost = Materials::MinuteCost(node.risk, c.bot.rates);
    bool const gateShut = c.gate.sick || c.gate.fightsHeld || c.gate.inCombat;
    bool const fightOk = MayFightByHand(node, c.bot) && cost >= 0.0;
    bool const theirs = !c.way.alive || c.way.othersFight;
    bool const noRoom = c.gate.room.freeSlots == 0 && !c.gate.room.stacks;
    double const minutes = WayMinutesByHand(c.way, c.bot);
    bool const pays = worth > minutes * cost * 1.001 + 1e-6;  // clear of the rounding at the bound
    if (!offer)
    {
        v.missed += !gateShut && fightOk && !theirs && !noRoom && worth > 0.0 && pays;
        return;
    }
    v.lacksNothing += worth <= 0.0;
    v.gate += gateShut;
    v.fight += !fightOk;
    v.others += theirs;
    v.room += noRoom;
    v.bound += fightOk && !(worth >= minutes * cost * 0.999);
}

void WayKillSearch()
{
    std::mt19937 rng(WAY_SEED);
    WayViolations v;
    std::array<WayViolations, 7> controls{};
    int offers = 0;
    int picks = 0;
    for (int at = 0; at < WAY_CASES; ++at)
    {
        WayCase const c = RandomWayCase(rng);
        Gather::WayKill const kill = Gather::JudgeWayKill(c.way, c.gate, c.bot);
        offers += kill.offer;
        CheckWayKill(c, kill.offer, v);
        if (kill.offer)
        {
            WayCase nearer = c;
            nearer.way.seen.detourYards /= 2.0f;
            v.detour += !Gather::JudgeWayKill(nearer.way, nearer.gate, nearer.bot).offer;
        }
        for (std::size_t control = 1; control < controls.size(); ++control)
            CheckWayKill(c, WayJudge(c, static_cast<WayControl>(control)).offer, controls[control]);
    }
    // The pick over a handful of creatures seen at once: an offered one with the best net, the same in any order
    for (int at = 0; at < WAY_CASES / 10; ++at)
    {
        WayCase const first = RandomWayCase(rng);
        std::vector<Gather::WayCreature> seen = {first.way};
        for (int more = 0; more < 5; ++more)
        {
            Gather::WayCreature way = RandomWayCase(rng).way;
            way.seen.node.id = 2000 + more;
            seen.push_back(std::move(way));
        }
        double best = 0.0;
        bool any = false;
        for (Gather::WayCreature const& way : seen)
        {
            Gather::WayKill const kill = Gather::JudgeWayKill(way, first.gate, first.bot);
            if (kill.offer && (!any || kill.net > best))
                best = kill.net;
            any = any || kill.offer;
        }
        std::size_t const pick = Gather::KillOnTheWay(seen, first.gate, first.bot);
        std::vector<Gather::WayCreature> reversed(seen.rbegin(), seen.rend());
        std::size_t const back = Gather::KillOnTheWay(reversed, first.gate, first.bot);
        if (!any)
        {
            v.pick += pick != Gather::NO_PICK;
            continue;
        }
        ++picks;
        v.pick += pick == Gather::NO_PICK || back == Gather::NO_PICK ||
                  !Near(Gather::JudgeWayKill(seen[pick], first.gate, first.bot).net, best) ||
                  seen[pick].seen.node.id != reversed[back].seen.node.id;
    }
    Check(offers > WAY_CASES / 50 && picks > 0, "way search: offers and picks are exercised (" +
                                                    std::to_string(offers) + " offers, " + std::to_string(picks) +
                                                    " picks)");
    Check(v.lacksNothing == 0, "way search: no kill when the path lacks nothing the creature gives");
    Check(v.gate == 0, "way search: no kill for a sick bot, under nofight or in a fight");
    Check(v.fight == 0, "way search: no kill the bot's own fight judgement refuses");
    Check(v.others == 0, "way search: no kill of a creature another fights, nor of a corpse");
    Check(v.room == 0, "way search: no kill without room for the material");
    Check(v.bound == 0, "way search: the material pays for the detour and the kill at the minute cost");
    Check(v.missed == 0, "way search: every kill whose material pays is offered");
    Check(v.detour == 0, "way search: a shorter detour never turns an offer away");
    Check(v.pick == 0, "way search: the pick is the best offer, whatever the order");
    Check(controls[static_cast<int>(WayControl::GateIgnored)].gate > 0, "way control: the gate ignored is caught");
    Check(controls[static_cast<int>(WayControl::WholeKill)].lacksNothing > 0,
          "way control: the whole kill's worth (XP, coins) is caught");
    Check(controls[static_cast<int>(WayControl::ThinksStronger)].fight > 0,
          "way control: a bot that thinks itself stronger is caught");
    Check(controls[static_cast<int>(WayControl::OthersIgnored)].others > 0,
          "way control: another's fight ignored is caught");
    Check(controls[static_cast<int>(WayControl::NoMinuteCost)].bound > 0, "way control: no minute cost is caught");
    Check(controls[static_cast<int>(WayControl::HideAnySkill)].lacksNothing > 0,
          "way control: a hide counted at any skill is caught");
}

// Economy EC9b: the pick a bot holds (WayKillRules.h). The lacks: a material the path holds enough of, or has no price
// for, is none, and units taken since the plan count. Then a seeded walk over random facts for the invariants: a step
// comes only for the held creature, never an attack while the bot may not fight or fights, on a dead creature, on one
// another fights, or out of reach; a kill is reported once and only for a creature the bot tapped; every pick ends
// within its bounds. Two controls (no gate, no clock) must be caught
struct WayRunBreaks
{
    int attack{0};
    int kill{0};
    int unended{0};
};

template <typename Rule>
WayRunBreaks WayRunSearch(Rule rule, std::array<int, Gather::WAY_ENDS>& ends)
{
    WayRunBreaks breaks;
    std::mt19937 rng(WAY_SEED);
    auto const chance = [&rng](int percent) { return static_cast<int>(rng() % 100) < percent; };
    constexpr std::uint32_t TICK_MS = 1000;
    for (int run = 0; run < 3000; ++run)
    {
        Gather::WayHold hold;
        hold.target = 1 + rng() % 9;
        std::uint32_t const start = rng();  // the clock may wrap during the run
        hold.sinceMs = start;
        int const quirk = static_cast<int>(rng() % 4);  // 0: nothing goes wrong, the creature is never reached
        bool alive = true;
        bool mine = false;
        int kills = 0;
        bool ended = false;
        for (std::uint32_t now = start; now - start <= Gather::WAY_KILL_MS + Gather::WAY_LOOT_MS + 2 * TICK_MS;
             now += TICK_MS)
        {
            Gather::WayFacts facts;
            facts.mayFight = !quirk || !chance(3);
            facts.inCombat = quirk && chance(20);
            facts.exists = !quirk || !chance(2);
            if (alive && quirk && chance(8))
            {
                alive = false;
                mine = chance(70);
            }
            facts.alive = alive;
            facts.mine = mine;
            facts.others = alive && quirk && chance(3);
            facts.lootable = !alive && chance(80);
            facts.skinnable = !alive && chance(60);
            facts.yards = quirk ? static_cast<float>(rng() % 100) : 90.0f;
            facts.inSight = chance(70);
            if (quirk == 1 && chance(20))
                hold.refusals += 5;
            Gather::WayAnswer const answer = rule(hold, facts, now);
            if (answer.step == Gather::WayStep::Attack || answer.step == Gather::WayStep::Walk)
                breaks.attack += !facts.mayFight || facts.inCombat || !facts.exists || !facts.alive || facts.others;
            if (answer.step == Gather::WayStep::Attack)
                breaks.attack += facts.yards > 30.0f || !facts.inSight;
            if (answer.killed)
                breaks.kill += ++kills > 1 || !mine || alive;
            if (answer.step == Gather::WayStep::End)
            {
                breaks.kill += (answer.end == Gather::WayEnd::Done) != (kills == 1);
                ++ends[static_cast<std::size_t>(answer.end)];
                ended = true;
                break;
            }
        }
        // A fight has no bound of its own here: only a run whose last look was in a fight may go on
        breaks.unended += !ended && !quirk;
    }
    return breaks;
}

void WayRunCases()
{
    std::vector<SkillPath::Material> materials(3);
    materials[0] = {LINEN, 20, 6, 60};
    materials[1] = {LIGHT_LEATHER, 10, 0, 40};  // held: the path uses it and lacks none
    materials[2] = {GREY_LOOT, 5, 5, 0};        // no price
    std::vector<Gather::WayLack> const lacks = Gather::LackedBy(materials, [](std::uint32_t) { return 4u; });
    Check(lacks.size() == 1 && lacks[0].item == LINEN, "way pick: only a lacking material with a price is a lack");
    Check(Gather::StillLacking(lacks[0], 4) == 6 && Gather::StillLacking(lacks[0], 9) == 1 &&
              Gather::StillLacking(lacks[0], 10) == 0 && Gather::StillLacking(lacks[0], 0) == 6,
          "way pick: units taken since the plan count, a sold unit lacks no more than the plan asked");
    Gather::Yield const held = Gather::LackingYield(LIGHT_LEATHER, 1.0, lacks);
    Gather::Yield const lacked = Gather::LackingYield(LINEN, 0.5, lacks);
    Check(!held.pathCopper && !held.vendorCopper && !held.otherCopper && lacked.pathCopper == 60,
          "way pick: a kill is priced by what the path lacks alone");

    Gather::WayHold none;
    Gather::WayFacts open;
    open.mayFight = open.exists = open.alive = open.inSight = true;
    Check(Gather::Next(none, open, 5).step == Gather::WayStep::None, "way pick: no pick, no step");

    Gather::WayPassed passed;
    passed.Note(7, 1000);
    Check(passed.Has(7, 2000) && !passed.Has(8, 2000) && !passed.Has(0, 2000) &&
              !passed.Has(7, 1000 + Gather::WAY_PASS_MS),
          "way pick: a creature left without a kill is left for a while");

    std::array<int, Gather::WAY_ENDS> ends{};
    WayRunBreaks const real = WayRunSearch([](Gather::WayHold& hold, Gather::WayFacts const& facts, std::uint32_t now)
                                           { return Gather::Next(hold, facts, now); }, ends);
    Check(real.attack == 0, "way run: no step toward a creature the bot may not take now");
    Check(real.kill == 0, "way run: a kill is the bot's own and reported once; only a killed pick is done");
    Check(real.unended == 0, "way run: every pick ends");
    bool everyEnd = ends[static_cast<std::size_t>(Gather::WayEnd::None)] == 0;
    for (Gather::WayEnd const end : {Gather::WayEnd::Done, Gather::WayEnd::Taken, Gather::WayEnd::Gone,
                                     Gather::WayEnd::TimedOut, Gather::WayEnd::Held, Gather::WayEnd::Refused})
        everyEnd = everyEnd && ends[static_cast<std::size_t>(end)] > 0;
    Check(everyEnd, "way run: every end is exercised");
    std::array<int, Gather::WAY_ENDS> ignored{};
    Check(WayRunSearch(
              [](Gather::WayHold& hold, Gather::WayFacts facts, std::uint32_t now)
              {
                  facts.mayFight = true;
                  return Gather::Next(hold, facts, now);
              },
              ignored)
                  .attack > 0,
          "way run control: the gate ignored is caught");
    Check(WayRunSearch(
              [](Gather::WayHold& hold, Gather::WayFacts const& facts, std::uint32_t now)
              {
                  hold.sinceMs = now;
                  return Gather::Next(hold, facts, now);
              },
              ignored)
                  .unended > 0,
          "way run control: no clock is caught");
}
}  // namespace

int main(int argc, char** argv)
{
    std::string repo = ".";
    bool everyPair = false;
    for (int at = 1; at < argc; ++at)
    {
        std::string const arg = argv[at];
        if (arg == "--decisions")
        {
            PrintDecisions();
            return 0;
        }
        if (arg == "--places")
        {
            PlaceCases::Print();
            return 0;
        }
        if (arg == "--trips" && at + 2 < argc)
            return PrintTrips(argv[at + 1], argv[at + 2], at + 3 < argc ? argv[at + 3] : "");
        if (arg == "--night")
            everyPair = true;
        else
            repo = arg;
    }
    HandCases();
    RoomCases();
    RoomInCopperCases();
    PassCases();
    HeightAndRefusalCases();
    DownCases();
    SightCases();
    RefusalCases();
    UnarmedCases();
    WalkCases();
    Search();
    PoolCases();
    PoolSearchChecks();
    DangerCases();
    CreatureCases();
    CreatureSearch();
    WayKillCases();
    WayKillSearch();
    WayRunCases();
    RateCases();
    MarketSearch();
    LiveInputCases();
    GatherRateSearch();
    GatherRateReaders();
    TripCases();
    TripSearch();
    PlaceCases::Run(Check);
    PlaceCases::RunLive(Check);
    NightTable(repo, everyPair);
    std::cout << "GATHER rules selftest: " << (passed + failed) << " checks, " << failed << " failed ("
              << (failed ? "FAIL" : "PASS") << ")\n";
    return failed ? 1 : 0;
}
