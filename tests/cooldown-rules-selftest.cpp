/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Combat foundation CF17b (CF.95, CF.202, DE 3.2): the big cooldown rule (src/Ai/Base/Table/CooldownRules.h).
// I-D13 (judged hard, long enough, unguarded: use, whatever the place) and I-D14 (a place that is not easy and a judged
// danger below the line: hold, whatever the rest) over a grid of danger, fight length, effect, skill, caution, place
// facts and 64 seeds; the error's bound per skill, its sign, its seed; the floor; the line; the lazy inputs; the
// memory. Every property is also run against wrong rules (mutants) and must fail on each: a property that passes a
// mutant proves nothing. Exit code 1 on a failed check.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

#include "CooldownRules.h"

using namespace CooldownRules;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

// A rule under test: the facts and the two lazy answers as plain booleans
using Rule = std::function<Result(Facts const&, bool deadly, bool guarded)>;

Result Real(Facts const& facts, bool deadly, bool guarded)
{
    return Decide(facts, [&] { return deadly; }, [&] { return guarded; });
}

// Mutants: the old level-balance rule (a bot alone always bursts, no danger read)
Result MutBalance(Facts const& facts, bool, bool guarded)
{
    if (facts.fightS < FloorS(facts.effectMs))
        return {false, Reason::Short};
    if (guarded)
        return {false, Reason::Guarded};
    return {true, Reason::Hard};
}

// no floor
Result MutNoFloor(Facts const& facts, bool deadly, bool guarded)
{
    Facts f = facts;
    f.fightS = 1000.0f;
    Result r = Real(f, deadly, guarded);
    return r;
}

// the hard test before the floor
Result MutHardFirst(Facts const& facts, bool deadly, bool guarded)
{
    if (Judged(facts) >= Line(facts.caution) && !guarded)
        return {true, Reason::Hard};
    return Real(facts, deadly, guarded);
}

// a guarded target is not looked at
Result MutNoGuard(Facts const& facts, bool deadly, bool) { return Real(facts, deadly, false); }

// the error ignored (a skill-1 bot reads the truth)
Result MutNoError(Facts const& facts, bool deadly, bool guarded)
{
    Facts f = facts;
    f.skill = 0;
    return Real(f, deadly, guarded);
}

// the caution moves the line the wrong way
Result MutCautionBack(Facts const& facts, bool deadly, bool guarded)
{
    Facts f = facts;
    f.caution = -facts.caution;
    return Real(f, deadly, guarded);
}

// the deadly ground ignored (an easy place is only no instance and no memory)
Result MutNoDeadly(Facts const& facts, bool, bool guarded) { return Real(facts, false, guarded); }

// the instance ignored
Result MutNoInstance(Facts const& facts, bool deadly, bool guarded)
{
    Facts f = facts;
    f.instance = false;
    return Real(f, deadly, guarded);
}

// the line strict (above, not at)
Result MutStrictLine(Facts const& facts, bool deadly, bool guarded)
{
    Result r = Real(facts, deadly, guarded);
    if (r.reason == Reason::Hard && Judged(facts) == Line(facts.caution))
        return {false, Reason::Deadly};
    return r;
}

struct Named
{
    char const* name;
    Rule rule;
};

std::vector<Named> const MUTANTS = {
    {"old balance rule", MutBalance},  {"no floor", MutNoFloor},       {"hard before floor", MutHardFirst},
    {"no guard", MutNoGuard},          {"no error", MutNoError},       {"caution reversed", MutCautionBack},
    {"no deadly ground", MutNoDeadly}, {"no instance", MutNoInstance}, {"strict line", MutStrictLine}};

constexpr std::array<float, 21> DANGERS = {0.0f,  0.05f, 0.1f,  0.15f, 0.2f,  0.25f, 0.3f,  0.35f, 0.4f,  0.45f, 0.5f,
                                           0.55f, 0.6f,  0.65f, 0.7f,  0.75f, 0.8f,  0.85f, 0.9f,  0.95f, 1.0f};
constexpr std::array<float, 9> FIGHTS = {0.0f, 5.0f, 9.9f, 10.0f, 14.9f, 15.0f, 20.0f, 30.0f, 60.0f};
constexpr std::array<uint32_t, 6> EFFECTS = {0, 10000, 20000, 30000, 40000, 120000};
constexpr std::array<uint32_t, 4> SKILLS = {0, 1, 50, 99};
constexpr std::array<float, 3> CAUTIONS = {-1.0f, 0.0f, 1.0f};
constexpr int SEEDS = 64;

// Calls fn for every grid point; fn returns the violation count of the point
template <typename Fn>
int Grid(Fn&& fn)
{
    int bad = 0;
    for (float danger : DANGERS)
        for (float fight : FIGHTS)
            for (uint32_t effect : EFFECTS)
                for (uint32_t skill : SKILLS)
                    for (float caution : CAUTIONS)
                        for (int seed = 0; seed < SEEDS; ++seed)
                            for (int place = 0; place < 8; ++place)
                                for (int guarded = 0; guarded < 2; ++guarded)
                                {
                                    Facts facts;
                                    facts.danger = danger;
                                    facts.fightS = fight;
                                    facts.effectMs = effect;
                                    facts.skill = skill;
                                    facts.guid = 0x1000 + static_cast<uint64_t>(seed) * 7919;
                                    facts.serial = static_cast<uint32_t>(seed % 5) + 1;
                                    facts.caution = caution;
                                    facts.instance = place & 1;
                                    facts.recentHard = place & 2;
                                    bool deadly = place & 4;
                                    bad += fn(facts, deadly, guarded != 0);
                                }
    return bad;
}

bool Easy(Facts const& facts, bool deadly) { return !facts.instance && !facts.recentHard && !deadly; }

// I-D13: judged hard, long enough and unguarded: use, whatever the place
int ViolationsD13(Rule const& rule)
{
    return Grid(
        [&](Facts const& facts, bool deadly, bool guarded)
        {
            if (guarded || facts.fightS < FloorS(facts.effectMs) || Judged(facts) < Line(facts.caution))
                return 0;
            return rule(facts, deadly, guarded).use ? 0 : 1;
        });
}

// I-D14: a place that is not easy and a judged danger below the line: hold, whatever the rest
int ViolationsD14(Rule const& rule)
{
    return Grid(
        [&](Facts const& facts, bool deadly, bool guarded)
        {
            if (Easy(facts, deadly) || Judged(facts) >= Line(facts.caution))
                return 0;
            return rule(facts, deadly, guarded).use ? 1 : 0;
        });
}

// Short fights and guarded targets hold, whatever the danger and the place; an easy place and a long fight use
int ViolationsHolds(Rule const& rule)
{
    return Grid(
        [&](Facts const& facts, bool deadly, bool guarded)
        {
            Result const r = rule(facts, deadly, guarded);
            if (facts.fightS < FloorS(facts.effectMs))
                return r.use ? 1 : 0;
            if (guarded)
                return r.use ? 1 : 0;
            if (Judged(facts) < Line(facts.caution) && Easy(facts, deadly))
                return r.use ? 0 : 1;
            return 0;
        });
}

void Invariants()
{
    Check(ViolationsD13(Real) == 0, "I-D13 holds on the grid");
    Check(ViolationsD14(Real) == 0, "I-D14 holds on the grid");
    Check(ViolationsHolds(Real) == 0, "the short and guarded holds and the easy place use");
    std::vector<std::string> escaped;
    for (Named const& mutant : MUTANTS)
    {
        bool const caught = ViolationsD13(mutant.rule) + ViolationsD14(mutant.rule) + ViolationsHolds(mutant.rule) > 0;
        Check(caught, std::string("mutant caught by the grid: ") + mutant.name);
    }
}

// The reasons: the first fact that failed, in the order instance, recent_hard, deadly
void Reasons()
{
    Facts f;
    f.danger = 0.1f;
    f.fightS = 30.0f;
    f.skill = 99;
    Check(Real(f, false, false).reason == Reason::EasyPlace && Real(f, false, false).use, "quiet place: easy_place");
    Check(Real(f, true, false).reason == Reason::Deadly && !Real(f, true, false).use, "deadly ground: hold deadly");
    f.recentHard = true;
    Check(Real(f, true, false).reason == Reason::RecentHard, "recent hard before deadly");
    f.instance = true;
    Check(Real(f, true, false).reason == Reason::Instance, "instance before recent hard");
    f.danger = 0.7f;
    Check(Real(f, true, false).reason == Reason::Hard && Real(f, true, false).use, "hard use in an instance");
    f.fightS = 3.0f;
    Check(Real(f, true, false).reason == Reason::Short, "short before hard");
    f.fightS = 30.0f;
    Check(Real(f, true, true).reason == Reason::Guarded, "guarded before hard");
    Check(std::string(ReasonName(Reason::EasyPlace)) == "easy_place" &&
              std::string(ReasonName(Reason::RecentHard)) == "recent_hard" &&
              std::string(ReasonName(Reason::Guarded)) == "guarded" &&
              std::string(ReasonName(Reason::Short)) == "short",
          "reason words are the row's");
    // two equal enemies alone (0.59) are hard at skill 99; one equal enemy alone (0.08) is not
    Facts two;
    two.danger = 0.59f;
    two.fightS = 36.0f;
    two.skill = 99;
    Check(Real(two, true, false).use && Real(two, true, false).reason == Reason::Hard, "two equal enemies alone: hard");
    Facts one = two;
    one.danger = 0.08f;
    one.fightS = 12.0f;
    Check(!Real(one, true, false).use && Real(one, true, false).reason == Reason::Deadly,
          "one equal enemy alone on deadly ground: hold");
    Check(Real(one, false, false).use && Real(one, false, false).reason == Reason::EasyPlace,
          "one equal enemy alone on quiet ground: use");
    // a guarded target held in a hard fight
    Check(!Real(two, false, true).use, "guarded target held in a hard fight");
}

// The line: 0.4, moved by 0.1 per caution unit; at and just beside it
void Line_()
{
    Facts f;
    f.fightS = 30.0f;
    f.skill = 99;
    f.instance = true;  // so only the danger can make it use
    struct Case
    {
        float caution;
        float line;
    };
    for (Case c : {Case{0.0f, 0.4f}, Case{1.0f, 0.3f}, Case{-1.0f, 0.5f}})
    {
        f.caution = c.caution;
        f.danger = c.line + 0.01f;
        Check(Real(f, false, false).use, "just above the line uses, caution " + std::to_string(c.caution));
        f.danger = c.line - 0.01f;
        Check(!Real(f, false, false).use, "just below the line holds, caution " + std::to_string(c.caution));
    }
    f.caution = 0.0f;
    f.danger = HARD_DANGER;
    Check(Real(f, false, false).use, "at the line uses");
    // the line stays inside 0.3 to 0.5: the live cells' dangers 0.08, 0.68, 0.88 lie outside it
    for (float caution : CAUTIONS)
        Check(Line(caution) >= 0.3f - 1e-6f && Line(caution) <= 0.5f + 1e-6f, "line within 0.3..0.5");
}

// The floor: 10 s with no effect, half the effect when longer
void Floor_()
{
    Facts f;
    f.danger = 0.9f;
    f.skill = 99;
    f.fightS = 9.9f;
    Check(!Real(f, false, false).use && Real(f, false, false).reason == Reason::Short, "no effect: 9.9 s holds");
    f.fightS = 10.0f;
    Check(Real(f, false, false).use, "no effect: 10 s uses");
    f.effectMs = 30000;
    f.fightS = 14.9f;
    Check(!Real(f, false, false).use, "30 s effect: 14.9 s holds");
    f.fightS = 15.0f;
    Check(Real(f, false, false).use, "30 s effect: 15 s uses");
    f.effectMs = 10000;
    f.fightS = 10.0f;
    Check(Real(f, false, false).use, "10 s effect: the 10 s floor");
    Check(FloorS(0) == 10.0f && FloorS(120000) == 60.0f && FloorS(30000) == 15.0f, "floor values");
}

// The error: the bound per skill, both signs, one seed one error, a new fight a new error
void ErrorCurve()
{
    Check(ErrorBound(0) == 0.0f, "skill 0: no error");
    Check(std::fabs(ErrorBound(1) - 0.4f) < 1e-6f, "skill 1: bound 0.4");
    Check(std::fabs(ErrorBound(50) - 0.4f * 49.0f / 98.0f) < 1e-6f && std::fabs(ErrorBound(50) - 0.2f) < 1e-6f,
          "skill 50: bound 0.2");
    Check(ErrorBound(99) == 0.0f && ErrorBound(100) == 0.0f, "skill 99 and above: no error");
    bool decreasing = true;
    for (uint32_t s = 1; s < 99; ++s)
        decreasing = decreasing && ErrorBound(s + 1) < ErrorBound(s);
    Check(decreasing, "bound falls with skill");
    int below = 0;
    int above = 0;
    bool inBound = true;
    bool same = true;
    bool differs = false;
    for (uint64_t guid = 1; guid <= 2000; ++guid)
    {
        for (uint32_t skill : {1u, 30u, 50u, 98u})
        {
            float const e = Error(skill, guid, 7);
            inBound = inBound && std::fabs(e) <= ErrorBound(skill) + 1e-6f;
            same = same && e == Error(skill, guid, 7);
        }
        float const e1 = Error(1, guid, 7);
        below += e1 < -0.1f;
        above += e1 > 0.1f;
        differs = differs || e1 != Error(1, guid, 8);
        Check(Error(99, guid, 7) == 0.0f && Error(0, guid, 7) == 0.0f, "skill 99 and 0 never misread");
    }
    Check(inBound, "error within its bound");
    Check(same, "one seed, one error");
    Check(differs, "the next fight draws anew");
    Check(below > 400 && above > 400, "skill 1: both signs, spread over the range");
    // the error moves the call both ways at skill 1: a danger just under the line is read hard by some, a danger just
    // over it read easy by others (CF.95: a weak player wastes a burst and forgets it)
    int wasted = 0;
    int forgot = 0;
    for (uint64_t guid = 1; guid <= 500; ++guid)
    {
        Facts f;
        f.fightS = 30.0f;
        f.skill = 1;
        f.guid = guid;
        f.serial = 3;
        f.instance = true;
        f.danger = 0.1f;
        wasted += Real(f, false, false).use;
        f.danger = 0.7f;
        forgot += !Real(f, false, false).use;
    }
    Check(wasted > 0 && forgot > 0, "skill 1 wastes a burst on an easy enemy and forgets it in a hard one");
    Facts quiet;
    quiet.danger = 0.1f;
    quiet.fightS = 30.0f;
    quiet.skill = 99;
    quiet.instance = true;
    int usedAt99 = 0;
    for (uint64_t guid = 1; guid <= 500; ++guid)
    {
        quiet.guid = guid;
        usedAt99 += Real(quiet, false, false).use;
    }
    Check(usedAt99 == 0, "skill 99: no misreading");
    // the error as one-sided (a mutant) would never forget: the sign test above is its catch
}

// Lazy inputs: asked only where the order reaches them
void Laziness()
{
    Facts f;
    f.fightS = 30.0f;
    f.skill = 99;
    int deadlyCalls = 0;
    int guardCalls = 0;
    auto deadly = [&]
    {
        ++deadlyCalls;
        return false;
    };
    auto guarded = [&]
    {
        ++guardCalls;
        return false;
    };
    f.fightS = 3.0f;
    Decide(f, deadly, guarded);
    Check(guardCalls == 0 && deadlyCalls == 0, "short fight asks nothing");
    f.fightS = 30.0f;
    f.danger = 0.9f;
    Decide(f, deadly, guarded);
    Check(guardCalls == 1 && deadlyCalls == 0, "hard fight asks the guard only");
    f.danger = 0.1f;
    f.instance = true;
    Decide(f, deadly, guarded);
    Check(deadlyCalls == 0, "instance holds before the ground");
    f.instance = false;
    f.recentHard = true;
    Decide(f, deadly, guarded);
    Check(deadlyCalls == 0, "recent hard fight holds before the ground");
    f.recentHard = false;
    Decide(f, deadly, guarded);
    Check(deadlyCalls == 1, "the ground is asked last, once");
    auto yes = [&]
    {
        ++guardCalls;
        return true;
    };
    deadlyCalls = 0;
    Decide(f, deadly, yes);
    Check(deadlyCalls == 0, "a guarded target asks no ground");
}

// The memory: an earlier hard fight within 10 minutes, the current one left out
template <typename Memory>
int MemoryViolations()
{
    int bad = 0;
    auto expect = [&](bool ok) { bad += ok ? 0 : 1; };
    Memory m;
    expect(!m.Recent(1, 1000));
    m.Stamp(1, 1000, 0.39f);  // below the line: no stamp
    expect(!m.Recent(2, 1001));
    m.Stamp(1, 1000, 0.4f);
    expect(!m.Recent(1, 1500));  // the current fight is left out
    expect(m.Recent(2, 1500));   // the next fight remembers it
    expect(m.Recent(2, 1000 + 599000));
    expect(!m.Recent(2, 1000 + 600000));  // 599 s remembers, 600 s forgets
    // a later fight: the earlier one stays remembered when the current is hard too
    m.Stamp(2, 100000, 0.9f);
    expect(m.Recent(2, 100001));  // fight 1's stamp, 99 s ago, still counts
    expect(m.Recent(2, 1000 + 599000));
    expect(!m.Recent(2, 1000 + 600001));   // the first stamp's 10 minutes are over, the current fight is left out
    expect(m.Recent(3, 100000 + 599000));  // fight 2 is now the earlier one
    expect(!m.Recent(3, 100000 + 600000));
    return bad;
}

// Mutants of the memory
struct MemCountsCurrent : HardMemory
{
    bool Recent(uint32_t, uint64_t nowMs) const { return HardMemory::Recent(0xFFFFFFFFu, nowMs); }
};

struct MemBoundaryInclusive : HardMemory
{
    bool Recent(uint32_t fight, uint64_t nowMs) const
    {
        return HardMemory::Recent(fight, nowMs) || HardMemory::Recent(fight, nowMs - 1);
    }
};

struct MemForgetsEarlier
{
    uint32_t serial = 0;
    bool has = false;
    uint64_t ms = 0;
    void Stamp(uint32_t fight, uint64_t nowMs, float danger)
    {
        if (danger < HARD_DANGER)
            return;
        serial = fight;
        has = true;
        ms = nowMs;
    }
    bool Recent(uint32_t fight, uint64_t nowMs) const { return has && fight != serial && nowMs - ms < HARD_MEMORY_MS; }
};

struct MemKeepsRaw : HardMemory
{
    void Stamp(uint32_t fight, uint64_t nowMs, float) { HardMemory::Stamp(fight, nowMs, 1.0f); }
};

void Memory()
{
    Check(MemoryViolations<HardMemory>() == 0, "memory: 599 s, 600 s, the current fight left out, earlier kept");
    Check(MemoryViolations<MemCountsCurrent>() > 0, "mutant caught: memory counts the current fight");
    Check(MemoryViolations<MemBoundaryInclusive>() > 0, "mutant caught: memory boundary at 600 s");
    Check(MemoryViolations<MemForgetsEarlier>() > 0, "mutant caught: memory forgets the earlier fight");
    Check(MemoryViolations<MemKeepsRaw>() > 0, "mutant caught: memory stamps below the line");
    // the memory holds the raw danger: a skill-1 error never changes it (Stamp takes no error)
    HardMemory m;
    m.Stamp(1, 5000, 0.5f);
    Check(m.Recent(2, 6000), "a raw 0.5 is remembered");
    HardMemory n;
    n.Stamp(1, 5000, 0.35f);
    Check(!n.Recent(2, 6000), "a raw 0.35 is not remembered, whatever a skill-1 bot read");
}

// PvP targets VG9, VG11
void AgainstPlayers()
{
    auto const is = [](Result result, bool use, Reason reason) { return result.use == use && result.reason == reason; };
    Check(is(DecideForPlayer(1.0f, true), true, Reason::Player), "player: hurt and in reach: use");
    Check(is(DecideForPlayer(0.51f, true), true, Reason::Player), "player: a little over half passes: use");
    Check(is(DecideForPlayer(0.5f, true), false, Reason::Guarded), "player: half passes: guarded");
    Check(is(DecideForPlayer(0.0f, false), false, Reason::Guarded), "player: the guard is named first");
    Check(is(DecideForPlayer(1.0f, false), false, Reason::Reach), "player: out of reach");
    Check(std::string(ReasonName(Reason::Reach)) == "reach" && std::string(ReasonName(Reason::Player)) == "player" &&
              std::string(ReasonName(Reason::Team)) == "team",
          "player: the reasons' words");

    // every team of 1 to 15 dealers, by who of them profits; the caster is dealer 0, or a healer beside them
    bool share = true;
    bool alone = true;
    for (uint32_t size = 1; size <= 15; ++size)
        for (uint32_t set = 0; set < (1u << size); ++set)
        {
            uint32_t able = 0;
            for (uint32_t i = 0; i < size; ++i)
                able += (set >> i) & 1u;
            bool const half = able >= size - able;
            share = share && is(DecideForTeam({size, able, true}), half, Reason::Team);
            alone = alone && (size > 1 || !DecideForTeam({size, able, false}).use);
        }
    Check(share, "team: used when at least half profit, by a healer too");
    Check(alone, "team: a caster that is the only dealer holds");
    Check(!DecideForTeam({0, 0, false}).use, "team: nobody deals damage: held");
}
}  // namespace

int main()
{
    Invariants();
    Reasons();
    Line_();
    Floor_();
    ErrorCurve();
    Laziness();
    Memory();
    AgainstPlayers();
    std::cout << "cooldown-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
