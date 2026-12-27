/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the session rules (src/Ai/World/Rpg/SessionRules.h, profession coverage WPC28; WPC.21,
// WPC.22): the reference per held profession, the lag, what is due, the session chosen ahead of the next quest order
// and its bounds. The three invariants of the exit are written first, each with a negative control (a deliberately
// wrong rule must find a counterexample): (1) never two sessions without the orders between, (2) never a session that
// can gain no point, (3) never a session for a bot at its reference. Then the printed decisions of 21 bots (levels 6
// to 50, every profession kind, lagging and at reference). The table goes to a file (argv[1], else
// session-rules-printed.md in the temp folder); the console gets the summary.
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "SessionRules.h"

using namespace SessionRules;

namespace
{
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

constexpr std::uint32_t SEED = 20261216;
constexpr int BOTS = 400;
constexpr int ORDERS = 200;

// Skill ids as the game names them (ProfessionRules::Skill), kept here so the header stays free of them
constexpr std::uint16_t FIRST_AID = 129, SMITH = 164, ALCHEMY = 171, HERB = 182, COOKING = 185, MINING = 186,
                        TAILOR = 197, ENGINEER = 202, ENCHANT = 333, FISHING = 356, SKINNING = 393, JEWEL = 755,
                        INSCRIBE = 773;

using Decider = std::function<SessionVerdict(SessionInput const&)>;

// ---- a random world of bots for the invariants ----
SessionInput Draw(std::mt19937& rng)
{
    auto roll = [&](std::uint32_t n) { return static_cast<std::uint32_t>(rng() % n); };
    SessionInput in;
    in.level = 6 + roll(45);
    in.drive = static_cast<float>(roll(201)) / 100.0f - 1.0f;
    in.interested = roll(3) == 0;
    in.sick = roll(12) == 0;
    in.bagsFull = roll(12) == 0;
    std::uint32_t const held = 1 + roll(3);
    for (std::uint32_t i = 0; i < held; ++i)
    {
        SkillState skill;
        skill.skill = static_cast<std::uint16_t>(100 + i);
        skill.max = 75 * (1 + roll(5));
        skill.value = roll(skill.max + 1);
        skill.reference = roll(4) == 0 ? 0 : roll(380);
        skill.crafter = roll(2) == 0;
        skill.productLevelGap = roll(12);
        skill.nodesAboveShare = static_cast<float>(roll(101)) / 100.0f;
        in.skills.push_back(skill);
        std::uint32_t const options = roll(4);
        for (std::uint32_t c = 0; c < options; ++c)
        {
            Candidate candidate;
            candidate.kind = static_cast<SessionKind>(roll(static_cast<std::uint32_t>(KIND_COUNT)));
            candidate.skill = skill.skill;
            candidate.minutes = 1.0 + roll(30);
            candidate.walkMinutes = static_cast<double>(roll(100)) / 10.0;
            candidate.expectedPoints = roll(3) == 0 ? 0.0 : static_cast<double>(roll(200)) / 10.0;
            candidate.possible = roll(5) != 0;
            in.candidates.push_back(candidate);
        }
    }
    return in;
}

// Invariant 1: one bot's 200 quest orders; a session resets the count, and never comes with fewer than its orders
// between (and never fewer than one)
int OrdersViolations(Decider const& decide)
{
    std::mt19937 rng(SEED);
    int violations = 0;
    for (int b = 0; b < BOTS; ++b)
    {
        SessionInput in = Draw(rng);
        in.sick = false;
        in.bagsFull = false;
        in.ordersSinceSession = rng() % 5;
        for (int order = 0; order < ORDERS; ++order)
        {
            SessionVerdict const verdict = decide(in);
            if (verdict.chosen)
            {
                if (in.ordersSinceSession < OrdersBetween(in.drive, in.interested) || in.ordersSinceSession < 1)
                    ++violations;
                in.ordersSinceSession = 0;
            }
            ++in.ordersSinceSession;
        }
    }
    return violations;
}

// A skill of the input by id
SkillState const* StateOf(SessionInput const& in, std::uint16_t skill)
{
    for (SkillState const& state : in.skills)
        if (state.skill == skill)
            return &state;
    return nullptr;
}

// Invariant 2: a chosen session has candidate points above 0, a skill below its cap and a place that is possible
int PointViolations(Decider const& decide)
{
    std::mt19937 rng(SEED + 1);
    int violations = 0;
    for (int b = 0; b < BOTS * ORDERS / 10; ++b)
    {
        SessionInput in = Draw(rng);
        in.ordersSinceSession = 50;
        SessionVerdict const verdict = decide(in);
        if (!verdict.chosen)
            continue;
        Candidate const& taken = in.candidates[static_cast<std::size_t>(verdict.candidate)];
        SkillState const* state = StateOf(in, taken.skill);
        if (taken.expectedPoints <= 0.0 || !taken.possible || !state || (state->max && state->value >= state->max))
            ++violations;
    }
    return violations;
}

// Invariant 3: a chosen session belongs to a skill that lags its reference (lag 0: at its reference, none)
int ReferenceViolations(Decider const& decide)
{
    std::mt19937 rng(SEED + 2);
    int violations = 0;
    for (int b = 0; b < BOTS * ORDERS / 10; ++b)
    {
        SessionInput in = Draw(rng);
        in.ordersSinceSession = 50;
        SessionVerdict const verdict = decide(in);
        if (!verdict.chosen)
            continue;
        SkillState const* state = StateOf(in, in.candidates[static_cast<std::size_t>(verdict.candidate)].skill);
        if (!state || !Lag(state->reference, state->value))
            ++violations;
    }
    return violations;
}

// The rule as it stands, and three wrong ones
SessionVerdict Rule(SessionInput const& in) { return Decide(in); }

SessionVerdict IgnoresOrders(SessionInput in)
{
    in.ordersSinceSession = 1000;
    return Decide(in);
}

SessionVerdict IgnoresPoints(SessionInput in)
{
    for (Candidate& candidate : in.candidates)
        candidate.expectedPoints = std::max(candidate.expectedPoints, 1.0);
    for (SkillState& state : in.skills)
        state.max = 0;
    return Decide(in);
}

SessionVerdict IgnoresReference(SessionInput in)
{
    for (SkillState& state : in.skills)
        state.reference = 1000;  // everyone lags
    return Decide(in);
}

void CheckInvariants()
{
    Check(OrdersViolations(Rule) == 0,
          "invariant 1: never two sessions without the orders between (200 orders x 400 bots)");
    Check(OrdersViolations(IgnoresOrders) > 0, "control 1: a rule that ignores the orders between is caught");
    Check(PointViolations(Rule) == 0, "invariant 2: never a session that can gain no point");
    Check(PointViolations(IgnoresPoints) > 0, "control 2: a rule that ignores the points is caught");
    Check(ReferenceViolations(Rule) == 0, "invariant 3: never a session for a profession at its reference");
    Check(ReferenceViolations(IgnoresReference) > 0, "control 3: a rule that ignores the reference is caught");
    // the controls change the verdicts, so the invariants above do not pass for want of sessions
    std::mt19937 rng(SEED + 3);
    int sessions = 0;
    for (int b = 0; b < 500; ++b)
    {
        SessionInput in = Draw(rng);
        in.ordersSinceSession = 50;
        sessions += Decide(in).chosen ? 1 : 0;
    }
    Check(sessions > 20, "the random bots do take sessions (" + std::to_string(sessions) + " of 500)");
}

// ---- hand cases ----
Candidate Lap(std::uint16_t skill, double minutes, double walk, double points, bool possible = true)
{
    return {SessionKind::Lap, skill, minutes, walk, points, possible};
}

void CheckHand()
{
    // the reference: the lower median of what the zone's nodes ask; the lowest orange of the level's products
    Check(GatherReference({}) == 0 && GatherReference({50, 1, 15}) == 15 && GatherReference({1, 1, 75, 75}) == 1 &&
              GatherReference({1, 75, 75}) == 75,
          "gather reference: the lower median of the asked skills; nothing asked, none");
    Check(CraftReference({{10, 1}, {15, 30}, {20, 100}}, 20) == 30 && CraftReference({{10, 1}}, 20) == 0 &&
              CraftReference({{25, 10}}, 20) == 0 && CraftReference({{3, 1}}, 3) == 1,
          "craft reference: the lowest orange of the products within five levels below the bot's, up to it");
    Check(CraftReference({{16, 1, true}, {20, 30}, {18, 100}}, 20) == 30 &&
              CraftReference({{16, 40, true}, {20, 25, true}}, 20) == 25,
          "craft reference: a product without a required level sets none unless the window has no other");
    Check(CraftPoints(50, 150, 70, 90, 1, 2) == 2.0f && CraftPoints(50, 150, 70, 90, 10, 2) == 20.0f &&
              CraftPoints(74, 75, 70, 90, 1, 2) == 1.0f && CraftPoints(80, 150, 70, 90, 1, 2) == 1.0f &&
              CraftPoints(50, 150, 70, 90, 1, 0) == 1.0f,
          "craft points: a cast gives the server's step at its chance, at most to the cap");
    Check(Lag(75, 40) == 35 && Lag(40, 75) == 0 && Lag(0, 0) == 0, "lag: the reference less the skill, never below 0");
    // WPC29: the counted form gives the same median as one entry per node, and the share above the skill
    Check(AskedReference({}) == 0 && AskedReference({{75, 2}, {1, 2}}) == GatherReference({1, 1, 75, 75}) &&
              AskedReference({{75, 2}, {1, 1}}) == GatherReference({1, 75, 75}) && AskedReference({{65, 0}}) == 0,
          "asked reference: the lower median over the counted nodes; nothing counted, none");
    Check(AboveShare({{1, 3}, {65, 1}}, 1) == 0.25f && AboveShare({}, 1) == 0.0f && AboveShare({{65, 2}}, 65) == 0.0f,
          "above share: the counted nodes asking above the skill");
    // nearness takes the reference (SkillPathRules.h): a unit check lives in skill-path-selftest.cpp

    // the bounds
    Check(OrdersBetween(0.0f, false) == 2 && OrdersBetween(0.8f, false) == 1 && OrdersBetween(0.0f, true) == 1 &&
              OrdersBetween(-0.8f, false) == 3 && OrdersBetween(0.8f, true) == 1 && OrdersBetween(-0.8f, true) == 2,
          "orders between: two; fewer for a bot that cares, more for one that does not; never below one");
    SessionInput in;
    in.level = 20;
    in.ordersSinceSession = 9;
    in.skills = {{HERB, 10, 75, 50, 1.0f, false, 99}};
    in.candidates = {Lap(HERB, 30, 2, 9)};
    SessionVerdict verdict = Decide(in);
    Check(verdict.chosen && verdict.minutes == SESSION_MINUTES && verdict.reason == Reason::Due && verdict.lag == 40,
          "a session lasts at most " + std::to_string(static_cast<int>(SESSION_MINUTES)) +
              " minutes; a lag with no use is due");
    in.sick = true;
    Check(!Decide(in).chosen && Decide(in).reason == Reason::Sick, "none while sick");
    in.sick = false;
    in.bagsFull = true;
    Check(!Decide(in).chosen && Decide(in).reason == Reason::BagsFull, "full bags: the sale comes first");
    in.bagsFull = false;
    in.candidates = {Lap(HERB, 15, WALK_LIMIT_MINUTES + 1, 20)};
    Check(Decide(in).reason == Reason::NothingPossible, "a walk past the limit is no session");
    in.candidates = {Lap(HERB, 15, 2, 20, false)};
    Check(Decide(in).reason == Reason::NothingPossible, "an impossible place is no session");
    in.candidates = {Lap(HERB, 15, 2, 0)};
    Check(Decide(in).reason == Reason::NoPoint, "a possible session that gains no point is none");
    in.candidates = {};
    Check(Decide(in).reason == Reason::NothingPossible, "a lagging profession without any candidate: nothing possible");
    in.candidates = {Lap(HERB, 15, 2, 6), Lap(HERB, 15, 1, 6)};
    Check(Decide(in).candidate == 1 && Decide(in).candidate == Decide(in).candidate,
          "the better points per minute (walk included) wins, the same every time");
    // a small lag that is not due waits; a due one does not
    in.skills = {{HERB, 45, 75, 50, 0.0f, false, 99}};
    in.candidates = {Lap(HERB, 15, 2, 6)};
    Check(Decide(in).reason == Reason::AtReference,
          "a lag under " + std::to_string(MIN_LAG) + " that is not due is left");
    in.skills = {{HERB, 45, 75, 50, 0.9f, false, 99}};
    Check(Decide(in).chosen && Decide(in).reason == Reason::Due, "the same lag with most nodes above the skill is due");
    in.skills = {{COOKING, 35, 75, 50, 0.0f, true, 3}};
    in.candidates = {};
    Check(!Due(in.skills.front()) && Decide(in).reason == Reason::NothingPossible,
          "a crafter with a product near its level and a lag: not due, and no session (its town run's, economy EC42)");
    in.skills = {{HERB, 75, 75, 200, 1.0f, false, 99}};
    in.candidates = {Lap(HERB, 15, 2, 6)};
    Check(Decide(in).reason == Reason::NoPoint, "a skill at its cap gains no point");
}

// ---- the printed decisions ----
struct BotCase
{
    std::string name;
    SessionInput in;
};

std::string SkillWord(std::uint16_t skill)
{
    switch (skill)
    {
        case FIRST_AID:
            return "first aid";
        case SMITH:
            return "blacksmithing";
        case ALCHEMY:
            return "alchemy";
        case HERB:
            return "herbalism";
        case COOKING:
            return "cooking";
        case MINING:
            return "mining";
        case TAILOR:
            return "tailoring";
        case ENGINEER:
            return "engineering";
        case ENCHANT:
            return "enchanting";
        case FISHING:
            return "fishing";
        case SKINNING:
            return "skinning";
        case JEWEL:
            return "jewelcrafting";
        case INSCRIBE:
            return "inscription";
        default:
            return "skill " + std::to_string(skill);
    }
}

// A gatherer or fisher of a level whose zones' nodes ask `asked`
SkillState Gatherer(std::uint16_t skill, std::uint32_t value, std::uint32_t max,
                    std::vector<std::uint32_t> const& asked)
{
    SkillState state;
    state.skill = skill;
    state.value = value;
    state.max = max;
    state.reference = GatherReference(asked);
    std::uint32_t above = 0;
    for (std::uint32_t a : asked)
        above += a > value ? 1 : 0;
    state.nodesAboveShare = asked.empty() ? 0.0f : static_cast<float>(above) / static_cast<float>(asked.size());
    return state;
}

// A crafter of a level with recipes making `products`; `gap`: the levels to its nearest product it can make now
SkillState Crafter(std::uint16_t skill, std::uint32_t value, std::uint32_t max, std::uint32_t level,
                   std::vector<Product> const& products, std::uint32_t gap)
{
    SkillState state;
    state.skill = skill;
    state.value = value;
    state.max = max;
    state.reference = CraftReference(products, level);
    state.crafter = true;
    state.productLevelGap = gap;
    return state;
}

SessionInput Bot(std::uint32_t level, float drive, bool interested, std::uint32_t orders,
                 std::vector<SkillState> skills, std::vector<Candidate> candidates)
{
    SessionInput in;
    in.level = level;
    in.drive = drive;
    in.interested = interested;
    in.ordersSinceSession = orders;
    in.skills = std::move(skills);
    in.candidates = std::move(candidates);
    return in;
}

Candidate Trip(std::uint16_t skill, double minutes, double walk, double points)
{
    return {SessionKind::Fish, skill, minutes, walk, points, true};
}

std::vector<BotCase> Cases()
{
    std::vector<BotCase> cases;
    auto add = [&](std::string name, SessionInput in) { cases.push_back({std::move(name), std::move(in)}); };
    // the zones' asked skills are harness stand-ins (WPC29 fills them from the quest route's zones)
    add("L6 herbalist, zone herbs ask 1 to 50",
        Bot(6, 0, false, 5, {Gatherer(HERB, 20, 75, {1, 1, 15, 15, 50})}, {Lap(HERB, 15, 2, 6)}));
    add("L10 miner at skill 1 (the w6 miners), veins ask 1 to 65",
        Bot(10, 0, false, 5, {Gatherer(MINING, 1, 75, {1, 1, 65, 65, 65})}, {Lap(MINING, 15, 2, 8)}));
    add("L10 skinner, hides ask 0 to 40",
        Bot(10, 0, false, 5, {Gatherer(SKINNING, 20, 75, {0, 10, 20, 30, 40})}, {Lap(SKINNING, 15, 3, 4)}));
    add("L15 fisher at skill 1, waters ask 1,75,75",
        Bot(15, 0, false, 5, {Gatherer(FISHING, 1, 75, {1, 75, 75})}, {Trip(FISHING, 15, 3, 5)}));
    // EC42: a crafter has no session (its lag opens its town run): each crafter below is offered none
    add("L20 cook, food 10/15/20 asks 1/30/100",
        Bot(20, 0, false, 5, {Crafter(COOKING, 5, 75, 20, {{10, 1}, {15, 30}, {20, 100}}, 10)}, {}));
    add("L30 first aider at 92, bandages ask 150",
        Bot(30, 0, false, 5, {Crafter(FIRST_AID, 92, 150, 30, {{25, 150}, {18, 80}}, 4)}, {}));
    add("L40 first aider at 1, no bandage of its level (WPC29d: said, not at_reference)",
        Bot(40, 0, false, 5, {Crafter(FIRST_AID, 1, 75, 40, {{25, 150}, {18, 80}}, 15)}, {}));
    add("L30 alchemist 140/150, products ask 150",
        Bot(30, 0, false, 5, {Crafter(ALCHEMY, 140, 150, 30, {{28, 150}, {20, 100}}, 3)}, {}));
    add("L30 smith 150/150 (cap), products ask 175",
        Bot(30, 0, false, 5, {Crafter(SMITH, 150, 150, 30, {{28, 175}}, 3)}, {}));
    // its reference from the quest route's zones, its share above from the zone it stands in: a lag, not due
    add("L30 herbalist 100/150, route zones ask 130, a third of this zone's herbs above",
        Bot(30, 0, false, 5, {{HERB, 100, 150, 130, 0.3f, false, 99}}, {Lap(HERB, 15, 2, 6)}));
    add("L30 miner 150/150 (cap), veins ask 175",
        Bot(30, 0, false, 5, {Gatherer(MINING, 150, 150, {175, 175, 175})}, {Lap(MINING, 15, 1, 5)}));
    add("L40 miner 200/225, veins ask 150 to 230",
        Bot(40, 0, false, 5, {Gatherer(MINING, 200, 225, {150, 175, 175, 200, 230})}, {Lap(MINING, 15, 3, 5)}));
    add("L40 herbalist 150/225, near lap and far lap",
        Bot(40, 0, false, 5, {Gatherer(HERB, 150, 225, {185, 185, 210, 230, 230})},
            {Lap(HERB, 15, WALK_LIMIT_MINUTES + 2, 12), Lap(HERB, 15, 3, 6)}));
    add("L40 tailor 200/225, every recipe grey",
        Bot(40, 0, false, 5, {Crafter(TAILOR, 200, 225, 40, {{38, 225}, {30, 150}}, 3)}, {}));
    add("L50 skinner 300/375, hides ask 250 to 350",
        Bot(50, 0, false, 5, {Gatherer(SKINNING, 300, 375, {250, 275, 300, 325, 350})}, {Lap(SKINNING, 15, 3, 4)}));
    add("L50 miner 230/300, 1 order since a session",
        Bot(50, 0, false, 1, {Gatherer(MINING, 230, 300, {275, 300, 300, 325, 325})}, {Lap(MINING, 15, 3, 7)}));
    add("L50 miner 230/300, drive 0.8 and interested, 1 order since",
        Bot(50, 0.8f, true, 1, {Gatherer(MINING, 230, 300, {275, 300, 300, 325, 325})}, {Lap(MINING, 15, 3, 7)}));
    {
        SessionInput sick = Bot(50, 0, false, 5, {Crafter(ENGINEER, 250, 300, 50, {{48, 300}}, 3)}, {});
        sick.sick = true;
        add("L50 engineer 250/300, sick", sick);
        SessionInput full = Bot(50, 0, false, 5, {Crafter(JEWEL, 200, 300, 50, {{47, 275}}, 3)}, {});
        full.bagsFull = true;
        add("L50 jeweler 200/300, bags full", full);
    }
    add("L35 enchanter 100/150, products ask 125",
        Bot(35, 0, false, 5, {Crafter(ENCHANT, 100, 150, 35, {{33, 125}}, 4)}, {}));
    add("L25 fisher 100/150, waters ask 75 to 150",
        Bot(25, 0, false, 5, {Gatherer(FISHING, 100, 150, {75, 100, 150, 150})}, {Trip(FISHING, 15, 1, 6)}));
    add("L25 herbalist 50/150 and fisher 30/150, both lag",
        Bot(25, 0, false, 5,
            {Gatherer(HERB, 50, 150, {75, 100, 100, 125}), Gatherer(FISHING, 30, 150, {75, 100, 100, 125})},
            {Lap(HERB, 15, 2, 8), Trip(FISHING, 15, 1, 12)}));
    add("L45 scribe 120/225, drive -0.8, 2 orders since",
        Bot(45, -0.8f, false, 2, {Crafter(INSCRIBE, 120, 225, 45, {{43, 175}}, 6)}, {}));
    add("L45 scribe 120/225, drive -0.8, 3 orders since",
        Bot(45, -0.8f, false, 3, {Crafter(INSCRIBE, 120, 225, 45, {{43, 175}}, 6)}, {}));
    return cases;
}

std::string Fixed(double value, int places)
{
    std::ostringstream out;
    out << std::fixed << std::setprecision(places) << value;
    return out.str();
}

void Print(std::ostream& out)
{
    std::vector<BotCase> const cases = Cases();
    out << "# WPC28: the profession session's printed decisions\n\n"
        << "Generated by `tests/session-rules-selftest.cpp`. Starting values [E]: sessions of " << SESSION_MINUTES
        << " minutes, a walk of at most " << WALK_LIMIT_MINUTES << ", " << ORDERS_BETWEEN
        << " quest orders between two sessions (1 to 4 by drive and interest), a lag from " << MIN_LAG
        << " points or a profession due (most zone nodes above the skill, or no product within " << DUE_PRODUCT_LEVELS
        << " levels). The zones' asked skills are stand-ins.\n\n"
        << "| bot | skill value/max | reference | lag | due | orders since (needs) | decision | reason |\n"
        << "|---|---|---|---|---|---|---|---|\n";
    for (BotCase const& bot : cases)
    {
        SessionVerdict const verdict = Decide(bot.in);
        std::string skills, refs, lags, dues;
        for (SkillState const& state : bot.in.skills)
        {
            std::string const sep = skills.empty() ? "" : "; ";
            skills +=
                sep + SkillWord(state.skill) + " " + std::to_string(state.value) + "/" + std::to_string(state.max);
            refs += sep + std::to_string(state.reference);
            lags += sep + std::to_string(Lag(state.reference, state.value));
            dues += sep + (Due(state) ? "yes" : "no");
        }
        std::string decision = "none";
        if (verdict.chosen)
        {
            Candidate const& taken = bot.in.candidates[static_cast<std::size_t>(verdict.candidate)];
            decision = std::string(KindWord(taken.kind)) + " " + SkillWord(taken.skill) + ", " +
                       Fixed(verdict.minutes, 0) + " min + " + Fixed(taken.walkMinutes, 0) + " walk, " +
                       Fixed(taken.expectedPoints, 0) + " points";
        }
        out << "| " << bot.name << " | " << skills << " | " << refs << " | " << lags << " | " << dues << " | "
            << bot.in.ordersSinceSession << " (" << OrdersBetween(bot.in.drive, bot.in.interested) << ") | " << decision
            << " | " << ReasonWord(verdict.reason) << " |\n";
    }
    out << '\n';
}

void CheckPrint()
{
    std::vector<BotCase> const cases = Cases();
    Check(cases.size() >= 20, "the print covers about 20 bots");
    std::vector<int> seen(static_cast<std::size_t>(Reason::Count), 0);
    for (BotCase const& bot : cases)
        ++seen[static_cast<std::size_t>(Decide(bot.in).reason)];
    for (std::size_t r = 0; r < seen.size(); ++r)
        Check(seen[r] > 0, std::string("the print shows the reason ") + ReasonWord(static_cast<Reason>(r)));
}
}  // namespace

// Economy EC6a: a gather trip in the choice. Its travel counts in its rate and is bounded by TRIP_TRAVEL_MINUTES in
// place of the 6-minute walk limit, which still holds for a lap where the bot stands and a fishing trip; its working
// time is TRIP_STAY_MINUTES; a lagging line the fill offered nothing for names why (no_zone, bags, stalled)
void CheckTrips()
{
    SessionInput base;
    base.ordersSinceSession = 10;
    base.skills = {{MINING, 1, 75, 70, 1.0f, false, 0}};
    auto const lap = [](double walk, double points, std::uint32_t zone)
    {
        Candidate candidate;
        candidate.kind = SessionKind::Lap;
        candidate.skill = MINING;
        candidate.minutes = 60.0;
        candidate.walkMinutes = walk;
        candidate.expectedPoints = points;
        candidate.possible = true;
        candidate.zone = zone;
        return candidate;
    };
    // a trip of 10 minutes' travel is chosen; the same walk without a zone (a lap here) is too far
    SessionInput trip = base;
    trip.candidates = {lap(10.0, 30.0, 40)};
    SessionVerdict const went = Decide(trip);
    Check(went.chosen && went.candidate == 0 && went.minutes == TRIP_STAY_MINUTES,
          "EC6a: a trip of 10 min travel is chosen and works TRIP_STAY_MINUTES");
    SessionInput here = base;
    here.candidates = {lap(10.0, 30.0, 0)};
    SessionVerdict const stayed = Decide(here);
    Check(!stayed.chosen && stayed.reason == Reason::NothingPossible &&
              stayed.cause[static_cast<std::size_t>(SessionKind::Lap)] == Cause::TooFar,
          "EC6a control: a lap here with the same 10 min walk is too_far");
    SessionInput lapHere = base;
    lapHere.candidates = {lap(2.0, 30.0, 0)};
    Check(Decide(lapHere).minutes == SESSION_MINUTES, "EC6a control: a lap here works SESSION_MINUTES");
    // the rate counts the travel: a near trip beats a farther one with a few more points
    SessionInput two = base;
    two.candidates = {lap(18.0, 22.0, 41), lap(2.0, 20.0, 42)};
    Check(Decide(two).candidate == 1, "EC6a: 20 points after 2 min travel beat 22 after 18 (the travel counts)");
    two.candidates[0].walkMinutes = two.candidates[1].walkMinutes = 0.0;
    Check(Decide(two).candidate == 0, "EC6a control: without the travel the 22 points win");
    // the bound: travel beyond TRIP_TRAVEL_MINUTES is too far, within it is not
    SessionInput far = base;
    far.candidates = {lap(TRIP_TRAVEL_MINUTES + 1.0, 30.0, 43)};
    SessionVerdict const tooFar = Decide(far);
    Check(!tooFar.chosen && tooFar.cause[static_cast<std::size_t>(SessionKind::Lap)] == Cause::TooFar,
          "EC6a: a trip past TRIP_TRAVEL_MINUTES is too_far");
    far.candidates = {lap(TRIP_TRAVEL_MINUTES - 1.0, 30.0, 43)};
    Check(Decide(far).chosen, "EC6a control: a trip within TRIP_TRAVEL_MINUTES is chosen");
    // a fishing trip keeps the 6-minute walk limit
    SessionInput fish;
    fish.ordersSinceSession = 10;
    fish.skills = {{FISHING, 1, 75, 70, 1.0f, false, 0}};
    Candidate water{SessionKind::Fish, FISHING, 15.0, WALK_LIMIT_MINUTES + 4.0, 10.0, true};
    fish.candidates = {water};
    Check(!Decide(fish).chosen, "EC6a: a fishing trip of 10 min walk is still too far");
    fish.candidates[0].walkMinutes = WALK_LIMIT_MINUTES - 1.0;
    Check(Decide(fish).chosen, "EC6a control: a fishing trip within the walk limit is chosen");
    // not_offered splits by the fill's reason, only for a kind no candidate got past it
    for (Cause const why : {Cause::NoZone, Cause::Bags, Cause::Stalled, Cause::NoLap})
    {
        SessionInput none = base;
        none.unoffered = {{MINING, why}};
        Check(Decide(none).cause[static_cast<std::size_t>(SessionKind::Lap)] == why,
              std::string("EC6a: a lagging line offered nothing names ") + CauseWord(why));
    }
    SessionInput unnamed = base;
    Check(Decide(unnamed).cause[static_cast<std::size_t>(SessionKind::Lap)] == Cause::NotOffered,
          "EC6a control: no reason from the fill stays not_offered");
    SessionInput offered = base;
    offered.candidates = {lap(2.0, 30.0, 0)};
    offered.unoffered = {{MINING, Cause::NoZone}};
    Check(Decide(offered).cause[static_cast<std::size_t>(SessionKind::Lap)] == Cause::Weighed,
          "EC6a control: a kind whose candidate was weighed keeps weighed");
    SessionInput even = base;
    even.skills[0].value = 70;
    even.unoffered = {{MINING, Cause::NoZone}};
    Check(Decide(even).cause[static_cast<std::size_t>(SessionKind::Lap)] == Cause::None,
          "EC6a control: a line that does not lag names nothing");
    // the codes: older rows' 0 to 13 read as before, the new from 14
    Check(static_cast<int>(Cause::NoZone) == 14 && std::string(CauseWord(Cause::NoZone)) == "no_zone" &&
              std::string(CauseWord(Cause::Bags)) == "bags" && std::string(CauseWord(Cause::Stalled)) == "stalled" &&
              static_cast<int>(Cause::NoLap) == 17 && std::string(CauseWord(Cause::NoLap)) == "no_lap" &&
              std::string(CauseWord(static_cast<Cause>(7))) == "no_recipe" &&
              std::string(CauseWord(Cause::Weighed)) == "weighed",
          "EC6a: cause codes 0-6 and 7-13 unchanged, no_zone bags stalled no_lap from 14");
}

int main(int argc, char** argv)
{
    std::string const out =
        argc > 1 ? argv[1] : (std::filesystem::temp_directory_path() / "session-rules-printed.md").string();
    CheckInvariants();
    CheckHand();
    CheckPrint();
    CheckTrips();
    std::ostringstream table;
    Print(table);
    std::ofstream written(out, std::ios::binary);
    written << table.str();
    std::cout << "tables: " << out << '\n';
    std::cout << "SESSION rules selftest: " << passed + failed << " checks, " << failed << " failed ("
              << (failed ? "FAIL" : "PASS") << ")\n";
    return failed ? 1 : 0;
}
