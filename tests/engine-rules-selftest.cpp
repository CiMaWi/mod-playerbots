/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the engine rule (src/Bot/Engine/EngineRules.h): one case per invariant I1-I9 (PLAN §3.11; I6 went
// with the release, CF9d), the drop's mark (CF.76), the design's extra cases, and the search: every combination of the
// inputs held still and every one-step change of them, run on a small world that answers the rule's acts, with monitors
// that check each ask against the invariants and a final check that no state without an exit outlasts its bound. Exit
// code 1 on a failed check.
#include <array>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <utility>
#include <vector>

#define ENGINE_RULES_MUTANTS
#include "EngineRules.h"

using namespace EngineRules;

namespace
{
std::uint64_t failed = 0;
std::uint64_t checks = 0;
bool quiet = false;  // a mutant's failures are the proof

void Check(bool ok, std::string const& what)
{
    ++checks;
    if (ok)
        return;
    ++failed;
    if (failed <= 40 && !quiet)
        std::cout << "FAIL: " << what << "\n";
}

constexpr std::uint64_t SEC = 1000;

Attacker A(Refusal refusal, float distance) { return Attacker{refusal, distance}; }

// One that strikes the bot from there
Attacker Striker(Refusal refusal, float distance, float height = 0.0f)
{
    Attacker attacker{refusal, distance};
    attacker.height = height;
    attacker.strikes = true;
    return attacker;
}

Facts Attacked(std::vector<Attacker> attackers)
{
    Facts facts;
    facts.attackers = std::move(attackers);
    facts.flag = true;
    return facts;
}

// Asks the rule every second from fromMs to toMs (inclusive): the first decision whose act is act (any: false when
// none came)
struct Seen
{
    bool any = false;
    std::uint64_t atMs = 0;
    Decision decision;
};

Seen FirstAct(Facts const& facts, Memory& memory, std::uint64_t fromMs, std::uint64_t toMs, Act act)
{
    for (std::uint64_t now = fromMs; now <= toMs; now += SEC)
    {
        Decision const decision = Next(facts, memory, now);
        if (decision.act == act)
            return Seen{true, now, decision};
    }
    return Seen{};
}

// The control rule (CF.88, I-C8) and the master's order: the clause from controlled, bit and ordered; the bit's fold
// over a scan; the order's start and end. Model of the predicate's order of tests (CombatTarget::Refusal and
// PossibleRefusal): friendly, the drop's mark unless ordered, then the control clause
struct Unit
{
    std::uint64_t guid = 0;
    bool breakable = false;  // a control damage breaks (the core's test; a fear under a damage cap fails it)
    bool banished = false;
    bool friendly = false;
    bool marked = false;  // the drop's mark holds
};

bool FreeBit(std::vector<Unit> const& scan)
{
    for (Unit const& unit : scan)
        if (FreeOfControl(unit.breakable, unit.banished))
            return true;
    return false;
}

Refusal Predicate(Unit const& unit, std::vector<Unit> const& scan, std::uint64_t ordered)
{
    if (unit.friendly)
        return Refusal::Friendly;
    bool const exempt = Exempts(ordered, unit.guid);
    if (unit.marked && !exempt)
        return Refusal::Dropped;
    if (RefusedForControl(unit.breakable, unit.banished, FreeBit(scan), exempt))
        return Refusal::Cc;
    return Refusal::None;
}

void ControlCases()
{
    Unit const freeOne{1};
    Unit sapped{2, true};
    Unit const feared{3};  // under a damage cap: the core's test fails, so it is no control here
    Unit const banished{4, false, true};

    // A sapped unit beside a free one: refused (passing); alone: fightable
    Check(Predicate(sapped, {freeOne, sapped}, 0) == Refusal::Cc, "control: sapped beside a free one refused");
    Check(IsPassing(Refusal::Cc), "control: the refusal is passing");
    Check(Predicate(freeOne, {freeOne, sapped}, 0) == Refusal::None, "control: the free one fought");
    Check(Predicate(sapped, {sapped}, 0) == Refusal::None, "control: sapped alone fightable");

    // Two controlled: neither refused; the first attacked ends its control, then the other is refused
    Unit other{5, true};
    Check(Predicate(sapped, {sapped, other}, 0) == Refusal::None, "control: two controlled, the first fightable");
    Check(Predicate(other, {sapped, other}, 0) == Refusal::None, "control: two controlled, the other fightable");
    sapped.breakable = false;  // its control ended by the first damage
    Check(Predicate(other, {sapped, other}, 0) == Refusal::Cc, "control: the other refused once the first is free");
    Check(Predicate(sapped, {sapped, other}, 0) == Refusal::None, "control: the first stays fightable");
    sapped.breakable = true;

    // A fear under a cap: fightable whatever the other
    Check(Predicate(feared, {freeOne, feared}, 0) == Refusal::None, "control: a fear under a cap fightable");

    // Banish: refused alone, beside a free one and on order; a banished unit is no free enemy
    Check(Predicate(banished, {banished}, 0) == Refusal::Cc, "control: banish alone refused");
    Check(Predicate(banished, {freeOne, banished}, 4) == Refusal::Cc, "control: banish refused on order");
    Check(!FreeBit({banished, sapped}), "control: a banished unit is not free");
    Check(Predicate(sapped, {banished, sapped}, 0) == Refusal::None, "control: sapped beside banished fightable");

    // The order: a controlled unit and a marked one exempt; a friendly one refused
    Check(Predicate(sapped, {freeOne, sapped}, 2) == Refusal::None, "order: a controlled unit exempt");
    Unit marked{6};
    marked.marked = true;
    Check(Predicate(marked, {freeOne, marked}, 0) == Refusal::Dropped, "order: a marked unit refused without it");
    Check(Predicate(marked, {freeOne, marked}, 6) == Refusal::None, "order: a marked unit exempt");
    Unit friendly{7};
    friendly.friendly = true;
    Check(Predicate(friendly, {freeOne}, 7) == Refusal::Friendly, "order: a friendly unit refused");
    Check(Predicate(sapped, {freeOne, sapped}, 6) == Refusal::Cc, "order: exempts its unit only");

    // The order's end: the bot's own attack on another unit, the rule's drop of the unit; not the attack on its unit
    // or a drop of another; a new order exempts again
    Check(OrderAfterAttack(2, 2) == 2, "order: an attack on its unit keeps it");
    Check(OrderAfterAttack(2, 1) == 0, "order: the own pick of another ends it");
    Check(OrderAfterDrop(2, 2) == 0, "order: the drop of its unit ends it");
    Check(OrderAfterDrop(2, 1) == 2, "order: the drop of another keeps it");
    Check(!Exempts(0, 0), "order: none exempts no unit");
    std::uint64_t ordered = OrderAfterAttack(2, 1);
    Check(Predicate(sapped, {freeOne, sapped}, ordered) == Refusal::Cc, "order: after its end the control refuses");
    ordered = 2;
    Check(Predicate(sapped, {freeOne, sapped}, ordered) == Refusal::None, "order: a new order exempts again");

    // I-C8 over every input: with the bit set no unit held by a control is entered unless ordered; with it clear none
    // is refused for its control (banish aside, a fact)
    for (int bits = 0; bits < 16; ++bits)
    {
        bool const breakable = bits & 1, banished = bits & 2, freeEnemy = bits & 4, ordered = bits & 8;
        bool const refused = RefusedForControl(breakable, banished, freeEnemy, ordered);
        if (banished)
            Check(refused, "I-C8: banish refused");
        else if (freeEnemy && breakable && !ordered)
            Check(refused, "I-C8: bit set, controlled, not ordered: refused");
        else
            Check(!refused, "I-C8: otherwise not refused for control");
    }
}

// awareness-9 BE4b: a lone bot that does its shooter no harm walks up to it, and a hurt one heals first
void TestAnswersShooter()
{
    constexpr std::uint64_t UNIT = 7;
    Facts shot;
    shot.engineInCombat = shot.flag = shot.victim = shot.victimCreature = shot.victimFought = true;
    shot.victimShoots = shot.alone = true;
    shot.victimStillMs = 8000;
    shot.readyMs = 60000;
    auto const with = [&shot](auto change)
    {
        Facts facts = shot;
        change(facts);
        Memory memory;
        return AnswersShooter(facts, memory, UNIT);
    };
    Check(with([](Facts&) {}), "shooter: 8 s without harm, the bot walks up");
    Check(!with([](Facts& f) { f.victimStillMs = 7999; }), "shooter: its health fell 7,999 ms ago no");
    Check(!with([](Facts& f) { f.readyMs = 7999; }), "shooter: the bot came into its reach 7,999 ms ago no");
    Check(!with([](Facts& f) { f.hurt = true; }), "shooter: a hurt bot heals first");
    Check(!with([](Facts& f) { f.alone = false; }), "shooter: beside its group no");
    Check(!with([](Facts& f) { f.victimShoots = false; }), "shooter: a creature that comes no");
    Check(!with([](Facts& f) { f.beside = true; }), "shooter: beside it no");
    Check(!with([](Facts& f) { f.wayClosed = true; }), "shooter: behind a closed way no");
    Check(!with([](Facts& f) { f.noWayMs = NO_WAY_MS; }), "shooter: without a way no");
    Check(!with([](Facts& f) { f.instanced = true; }), "shooter: in an instance no");
    Check(!with([](Facts& f) { f.held = Held::Leaving; }), "shooter: in a flight no");
    Check(!with([](Facts& f) { f.pulls = true; }), "shooter: under a pull no");
    Check(!with([](Facts& f) { f.waits = true; }), "shooter: told to wait no");
    Check(!with([](Facts& f) { f.stealthed = true; }), "shooter: stealthed no");
    Check(!with([](Facts& f) { f.victimCreature = false; }), "shooter: a player no");
    Check(!with([](Facts& f) { f.cast.state = CastState::Preparing; }), "shooter: a cast runs on");

    // On its way: a blow does not end the walk, a wound pauses it, the place beside the shooter ends it
    Memory memory;
    Facts walks = shot;
    bool const began = AnswersShooter(walks, memory, UNIT);
    walks.victimStillMs = 0;
    Check(began && AnswersShooter(walks, memory, UNIT), "shooter: a blow on the way, the bot walks on");
    walks.hurt = true;
    bool const heals = !AnswersShooter(walks, memory, UNIT);
    walks.hurt = false;
    Check(heals && AnswersShooter(walks, memory, UNIT), "shooter: hurt on the way, it heals, then walks on");
    Check(!AnswersShooter(walks, memory, UNIT + 1), "shooter: another creature has its own time");
    Check(!AnswersShooter(walks, memory, UNIT), "shooter: ... and the first one again too");
    walks.victimStillMs = 8000;
    AnswersShooter(walks, memory, UNIT);
    walks.beside = true;
    AnswersShooter(walks, memory, UNIT);
    walks.beside = false;
    walks.victimStillMs = 0;
    Check(!AnswersShooter(walks, memory, UNIT), "shooter: once beside it the walk is over");
}

// AX.4: a chosen fight begins within BEGIN_MS, or the bot walks up and strikes
void TestChosenNotBegun()
{
    Facts chosen;
    chosen.engineInCombat = true;
    chosen.victim = true;
    chosen.victimCreature = true;
    chosen.victimStillMs = 5000;
    chosen.readyMs = 60000;
    auto const with = [&chosen](auto change)
    {
        Facts facts = chosen;
        change(facts);
        return ChosenNotBegun(facts);
    };
    Check(!with([](Facts& f) { f.victimStillMs = 4999; }), "chosen: 4,999 ms no");
    Check(ChosenNotBegun(chosen), "chosen: 5,000 ms yes");
    Check(with([](Facts& f) { f.instanced = true; }), "chosen: in an instance too");
    Check(!with([](Facts& f) { f.flag = true; }), "chosen: a healer that waits in its group's fight no");
    Check(!with([](Facts& f) { f.victimCreature = false; }), "chosen: a player no");
    Check(!with([](Facts& f) { f.pulls = true; }), "chosen: a pull no");
    Check(!with([](Facts& f) { f.stealthed = true; }), "chosen: a stealthed bot no");
    Check(!with([](Facts& f) { f.victim = false; }), "chosen: nothing chosen no");
    Check(!with([](Facts& f) { f.engineInCombat = false; }), "chosen: out of the combat engine no");
    Check(!with([](Facts& f) { f.held = Held::Leaving; }), "chosen: a bot that leaves no");
    Check(!with([](Facts& f) { f.cast.state = CastState::Preparing; }), "chosen: a cast under way no");
    Check(!with([](Facts& f) { f.cast.state = CastState::Running; }), "chosen: a channel under way no");
    Check(!with([](Facts& f) { f.readyMs = 4999; }), "chosen: on its long way up or told to wait no");
    Check(with([](Facts& f) { f.readyMs = 5000; }), "chosen: 5 s within its reach yes");

    // AX7d1: the bot stands within its reach and holds a neighbour first until 5,000 ms; asked every second
    std::uint32_t readySince = 0;
    std::uint32_t firstYes = 0;
    for (std::uint32_t now = 1000; now <= 20000 && !firstYes; now += 1000)
    {
        readySince = ReadySince(readySince, now, false, true, now <= 5000);
        if (with([&](Facts& f) { f.victimStillMs = now, f.readyMs = now - readySince; }))
            firstYes = now;
        if (now == 5000)
            Check(!firstYes, "chosen: a hold pending for 5,000 ms no");
    }
    Check(firstYes == 10000, "chosen: 5 s after the hold is no more pending yes");
    Check(ReadySince(7, 9, false, true, false) == 7 && ReadySince(7, 9, true, true, false) == 9 &&
              ReadySince(7, 9, false, false, false) == 9,
          "ready: not while told to wait nor out of its reach");
}

// WM12c: the time a bot is away for air is no time without progress; the time before and after it adds up
void TestStillForAir()
{
    // Asked every second, the unit picked at 1 s, the bot away for air from 10 s to 40 s
    std::uint32_t since = 1000;
    std::uint32_t asked = 1000;
    std::uint32_t dropped = 0;
    for (std::uint32_t now = 2000; now <= 90000 && !dropped; now += 1000)
    {
        since = StillSince(since, asked, now, now > 10000 && now <= 40000);
        asked = now;
        if (now == 40000)
            Check(now - since == 9000, "still: 9 s after 30 s for air");
        if (now - since >= VICTIM_MS)
            dropped = now;
    }
    Check(dropped == 61000, "still: dropped 30 s after its pick, the 30 s for air left out");
}

// AX.4: a creature nobody fights yet is let go when its way is still closed at BEGIN_MS
void TestChosenOutOfWay()
{
    Facts chosen;
    chosen.engineInCombat = true;
    chosen.victim = true;
    chosen.victimCreature = true;
    chosen.wayClosed = true;
    chosen.victimStillMs = 5000;
    auto const drops = [&chosen](auto change)
    {
        Memory memory;
        Facts facts = chosen;
        change(facts);
        Decision const d = Next(facts, memory, 0);
        return d.act == Act::Drop && d.unit == VICTIM && d.row && d.wayClosed;
    };
    Check(drops([](Facts&) {}), "way closed: let go at 5,000 ms");
    Check(drops([](Facts& f) { f.flag = true; }), "way closed: in combat with another too");
    Check(drops([](Facts& f) { f.victimStillMs = VICTIM_MS; }), "way closed: past 30 s the reason stays");
    Check(!drops([](Facts& f) { f.victimStillMs = 4999; }), "way closed: 4,999 ms no");
    Check(!drops([](Facts& f) { f.wayClosed = false; }), "way closed: a free way no");
    Check(!drops([](Facts& f) { f.victimFought = true; }), "way closed: a creature somebody fights no");
    Check(!drops([](Facts& f) { f.victimCreature = false; }), "way closed: a player no");
    Check(!drops([](Facts& f) { f.pulls = true; }), "way closed: a pull no");
    Check(!drops([](Facts& f) { f.cast.state = CastState::Preparing; }), "way closed: a cast under way no");
    Check(!drops([](Facts& f) { f.engineInCombat = false; }), "way closed: out of the combat engine no");
    Check(!drops([](Facts& f) { f.instanced = true; }), "way closed: open world only");
    Check(!drops([](Facts& f) { f.held = Held::Order; }), "way closed: a held bot no");
    auto const blocked = [](Facts& f)
    {
        f.walkBlocked = true;
        f.wayClosed = false;
        f.victimStillMs = 0;
    };
    Check(drops(blocked), "walk blocked: let go at once");
    Check(drops(
              [&blocked](Facts& f)
              {
                  blocked(f);
                  f.victimFought = true;
              }),
          "walk blocked: a creature a mate fights too");
    Check(!drops(
              [&blocked](Facts& f)
              {
                  blocked(f);
                  f.pulls = true;
              }),
          "walk blocked: a pull no");
    Check(!drops(
              [&blocked](Facts& f)
              {
                  blocked(f);
                  f.flag = true;
                  f.victimFought = true;
              }),
          "walk blocked: in combat no");
}

// dungeons-5 DN11: in an instance a chosen creature nobody fights is let go too; everything else there is the driver's
void TestChosenInInstance()
{
    Facts chosen;
    chosen.instanced = true;
    chosen.engineInCombat = true;
    chosen.victim = true;
    chosen.victimCreature = true;
    chosen.victimStillMs = VICTIM_MS;
    auto const next = [&chosen](auto change)
    {
        Memory memory;
        Facts facts = chosen;
        change(facts);
        return Next(facts, memory, 0);
    };
    auto const drops = [&next](auto change) { return next(change).act == Act::Drop; };
    Decision const d = next([](Facts&) {});
    Check(d.step == Step::Drop && d.act == Act::Drop && d.unit == VICTIM && d.row && d.valueMs == VICTIM_MS,
          "instance: a chosen creature nobody fights is dropped at 30 s");
    Check(!d.wayClosed, "instance: dropped for no progress");
    Check(!drops([](Facts& f) { f.victimStillMs = VICTIM_MS - 1; }), "instance: 29,999 ms no");
    Check(!drops([](Facts& f) { f.flag = true; }), "instance: in combat no");
    Check(!drops([](Facts& f) { f.victimFought = true; }), "instance: a creature that fights a member no");
    Check(!drops([](Facts& f) { f.victimCreature = false; }), "instance: a player no");
    Check(!drops([](Facts& f) { f.victim = false; }), "instance: nothing chosen no");
    Check(!drops([](Facts& f) { f.engineInCombat = false; }),
          "instance: a walk up or a pull's shot (no combat engine) no");
    Check(!drops([](Facts& f) { f.pulls = true; }), "instance: a pull under way no");
    Check(!drops([](Facts& f) { f.waits = true; }), "instance: told to wait or a neighbour held first no");
    Check(!drops([](Facts& f) { f.stealthed = true; }), "instance: a stealthed bot no");
    Check(!drops([](Facts& f) { f.held = Held::Order; }), "instance: a held bot no");
    Check(!drops([](Facts& f) { f.cast.state = CastState::Preparing, f.cast.msLeft = 1000; }),
          "instance: a cast under way no");
    Check(!drops([](Facts& f) { f.cast.state = CastState::Running; }), "instance: a channel under way no");
    Check(!drops([](Facts& f) { f.wayClosed = true, f.victimStillMs = BEGIN_MS; }), "instance: a closed way at 5 s no");
    Check(!drops([](Facts& f) { f.walkBlocked = true, f.victimStillMs = 0; }), "instance: a blocked walk no");
    Check(drops([](Facts& f) { f.instanced = false, f.pulls = true; }),
          "open world: the 30 s ask for no more than before");
}

// awareness-8 BA.10: a creature the approach finds no way to is let go after NO_WAY_MS; one that fights somebody only
// when the bot can fight another attacker instead
void TestNoWay()
{
    Facts chosen;
    chosen.engineInCombat = true;
    chosen.victim = true;
    chosen.victimCreature = true;
    chosen.victimStillMs = 2000;
    chosen.noWayMs = 2000;
    auto const drops = [&chosen](auto change)
    {
        Memory memory;
        Facts facts = chosen;
        change(facts);
        Decision const d = Next(facts, memory, 0);
        return d.act == Act::Drop && d.unit == VICTIM && d.row && d.wayClosed;
    };
    Attacker const itself{Refusal::None, 3.0f, true};
    auto const strikes = [itself](Facts& f, std::vector<Attacker> others)
    {
        f.flag = true;
        f.victimFought = true;
        f.attackers = std::move(others);
        f.attackers.push_back(itself);
    };
    Check(drops([](Facts&) {}), "no way: let go at 2,000 ms");
    Check(!drops([](Facts& f) { f.noWayMs = 1999; }), "no way: 1,999 ms no");
    Check(!drops([](Facts& f) { f.victimCreature = false; }), "no way: a player no");
    Check(!drops([](Facts& f) { f.pulls = true; }), "no way: a pull no");
    Check(!drops([](Facts& f) { f.cast.state = CastState::Preparing; }), "no way: a cast under way no");
    Check(!drops([](Facts& f) { f.instanced = true; }), "no way: open world only");
    Check(!drops([](Facts& f) { f.held = Held::Order; }), "no way: a held bot no");
    Check(!drops([](Facts& f) { f.victimFought = true; }), "no way: a creature a mate fights no");
    Check(!drops([&](Facts& f) { strikes(f, {}); }), "no way: the bot's only attacker no");
    Check(!drops([&](Facts& f) { strikes(f, {A(Refusal::Unreachable, 5.0f)}); }),
          "no way: beside an attacker it cannot fight either no");
    Check(!drops([&](Facts& f) { strikes(f, {A(Refusal::Cc, 5.0f)}); }), "no way: beside a controlled one no");
    Check(drops([&](Facts& f) { strikes(f, {A(Refusal::None, 5.0f)}); }), "no way: another attacker to fight yes");

    // The approach's answers, about one a second
    NoWayRow row;
    std::uint32_t since = 0;
    for (std::uint32_t now = 1000; now <= 5000 && !since; now += 1000)
    {
        NoteWay(row, 7, true, now);
        since = NoWayMs(row, 7, now) >= NO_WAY_MS ? now : 0;
    }
    Check(since == 3000, "no way: the third refusal in 2 s");
    Check(NoWayMs(row, 8, 3000) == 0, "no way: of that creature alone");
    Check(NoWayMs(row, 7, 3000 + NO_WAY_GAP_MS) == 2000 && NoWayMs(row, 7, 3001 + NO_WAY_GAP_MS) == 0,
          "no way: an old answer says nothing");
    NoteWay(row, 8, false, 3500);
    Check(NoWayMs(row, 7, 3500) == 2000, "no way: a way to another creature leaves it");
    NoteWay(row, 7, false, 4000);
    NoteWay(row, 7, true, 5000);
    Check(NoWayMs(row, 7, 5000) == 0, "no way: a way found begins it again");
    NoteWay(row, 7, true, 5001 + NO_WAY_GAP_MS);
    Check(NoWayMs(row, 7, 5001 + NO_WAY_GAP_MS) == 0, "no way: a gap begins it again");
    NoteWay(row, 9, true, 11000);
    Check(NoWayMs(row, 9, 11000) == 0, "no way: another creature begins its own");
}

// awareness-8 BA.10: the still time belongs to one fight. The ask's own use of Rested: the measured unit is forgotten,
// so the same creature is a new pick
void TestRested()
{
    // Picked at 1 s and asked every second to 5 s; the bot dies, rises and chooses the same creature again
    auto const still = [](std::uint32_t againMs)
    {
        std::uint64_t unit = 0;
        std::uint32_t asked = 0;
        std::uint32_t since = 0;
        for (std::uint32_t const now : {1000u, 2000u, 3000u, 4000u, 5000u, againMs})
        {
            if (Rested(asked, now))
                unit = 0;
            since = StillSince(since, asked, now, false);
            asked = now;
            if (unit != 7)
            {
                unit = 7;
                since = now;
            }
        }
        return againMs - since;
    };
    Check(still(45000) == 0, "rested: chosen again after 40 s, no time still");
    Check(still(8000) == 7000, "rested: a slow update of 3 s runs on");
    Check(still(10000) == 9000 && still(10001) == 0, "rested: from more than 5 s on");
}

// An attacker beside the bot, hidden or let go, is fought and not fled from (awareness-8 BA9)
void TestBeside()
{
    std::uint64_t const start = 10 * SEC;
    // hidden at 4 yd: attacked at once, no flight before 60 s
    for (float height : {0.0f, BESIDE_HEIGHT_YARDS, -BESIDE_HEIGHT_YARDS})
    {
        Memory memory;
        Facts facts = Attacked({Striker(Refusal::LineOfSight, 4.0f, height)});
        Decision const d = Next(facts, memory, start);
        Check(d.act == Act::StepUp && d.unit == 0 && d.row && std::string(Choice(d)) == "step_up",
              "beside: hidden at 4 yd, the bot steps up");
        // its attack took: it is the bot's victim, and the approach walks
        facts.engineInCombat = facts.victim = facts.victimCreature = true;
        facts.attackers[0].measured = true;
        Decision const wait = Next(facts, memory, start + SEC);
        Check(wait.act == Act::Nothing && wait.row && std::string(Choice(wait)) == "wait",
              "beside: on its way the bot waits, one row");
        // the target is lost on the way: attacked again without a row, and the bound does not move
        facts.engineInCombat = facts.victim = facts.attackers[0].measured = false;
        Decision const again = Next(facts, memory, start + 45 * SEC);
        Check(memory.unfightableSinceMs == start + 45 * SEC, "beside: 44 s without an ask begin a new T");
        Check(again.act == Act::StepUp && again.row, "beside: a new T, a new row");
        Decision const third = Next(facts, memory, start + 46 * SEC);
        Check(third.act == Act::StepUp && !third.row, "beside: tried again while the bot does not hold it, no row");
        facts.engineInCombat = facts.victim = facts.attackers[0].measured = true;
        Seen leave;
        for (std::uint64_t now = start + 47 * SEC; now <= start + 200 * SEC && !leave.any; now += SEC)
        {
            // picked anew every 20 s: no blow has fallen, so it is no fight in progress
            facts.victimStillMs = static_cast<std::uint32_t>(now % (20 * SEC));
            Decision const at = Next(facts, memory, now);
            if (at.act == Act::Leave)
                leave = Seen{true, now, at};
        }
        Check(
            leave.any && leave.atMs == start + 45 * SEC + PASSING_MS && leave.decision.refusal == Refusal::LineOfSight,
            "beside: hidden and never seen, left at 60 s");
    }
    // a blow has fallen: the fight in progress holds the leave as before
    {
        Memory memory;
        Facts facts = Attacked({Striker(Refusal::LineOfSight, 4.0f)});
        facts.engineInCombat = facts.victim = facts.victimCreature = facts.victimFell = true;
        facts.attackers[0].measured = true;
        facts.victimStillMs = 5000;
        Check(!FirstAct(facts, memory, start, start + 2 * PASSING_MS, Act::Leave).any,
              "beside: no leave from a hidden victim whose health falls");
    }
    // Farther off, on another floor, not reaching its victim or without a way: left at 5 s, as before
    Attacker noReach = Striker(Refusal::LineOfSight, 4.0f);
    noReach.strikes = false;
    Attacker noWay = Striker(Refusal::LineOfSight, 4.0f);
    noWay.noWay = noWay.measured = true;
    for (auto const& [attacker, name] :
         {std::pair{Striker(Refusal::LineOfSight, 30.0f), "hidden at 30 yd"},
          std::pair{Striker(Refusal::LineOfSight, BESIDE_YARDS + 0.1f), "hidden just over 12 yd"},
          std::pair{Striker(Refusal::Dropped, 30.0f), "let go at 30 yd"},
          std::pair{Striker(Refusal::LineOfSight, 4.0f, 6.0f), "hidden on the floor above"},
          std::pair{Striker(Refusal::Dropped, 4.0f, -6.0f), "let go on the floor below"},
          std::pair{noReach, "hidden, it cannot reach the bot"}, std::pair{noWay, "hidden, no way to it"},
          std::pair{Striker(Refusal::Unreachable, 1.0f), "unreachable"},
          std::pair{Striker(Refusal::Tapped, 1.0f), "another's"}})
    {
        Memory memory;
        Facts const facts = Attacked({attacker});
        bool fought = false;
        Seen leave;
        for (std::uint64_t now = start; now <= start + PASSING_MS && !leave.any; now += SEC)
        {
            Decision const d = Next(facts, memory, now);
            fought = fought || d.act == Act::StepUp || d.act == Act::Again;
            if (d.act == Act::Leave)
                leave = Seen{true, now, d};
        }
        Check(!fought && leave.any && leave.atMs == start + UNFIGHTABLE_MS,
              std::string("beside: left at 5 s, not fought: ") + name);
    }
    // Taken by the step up, and then the approach finds no way: the pick's 30 s hold no leave, which comes at 5 s
    {
        Memory memory;
        Facts facts = Attacked({Striker(Refusal::LineOfSight, 4.0f)});
        Check(Next(facts, memory, start).act == Act::StepUp, "beside: no way known yet, the bot steps up");
        facts.engineInCombat = facts.victim = facts.victimCreature = facts.victimFought = true;
        facts.attackers[0].measured = facts.attackers[0].noWay = true;
        facts.victimStillMs = facts.noWayMs = 3000;
        Check(FirstAct(facts, memory, start + SEC, start + 20 * SEC, Act::Leave).atMs == start + UNFIGHTABLE_MS,
              "beside: stepped up to and no way to it, left at 5 s");
    }
    // One let go strikes while the bot stands before another creature it has no way to: that is no fight in progress
    {
        Memory memory;
        Facts facts = Attacked({Striker(Refusal::Dropped, 1.0f)});
        facts.engineInCombat = facts.victim = facts.victimCreature = true;
        facts.victimStillMs = facts.noWayMs = 1000;
        Check(Next(facts, memory, start).act == Act::Nothing, "beside: on the way to another creature, not yet");
        facts.victimStillMs = facts.noWayMs = 2000;
        Check(Next(facts, memory, start + SEC).act == Act::Again,
              "beside: no way to the chosen one, the striker fought");
    }
    // With a lasting one beside it the bot leaves both as before; with a fightable one it fights that one
    {
        Memory memory;
        Facts facts = Attacked({Striker(Refusal::LineOfSight, 4.0f), Striker(Refusal::Unreachable, 8.0f)});
        Check(Next(facts, memory, start).act == Act::Nothing, "beside: a lasting one too, nothing yet");
        Check(FirstAct(facts, memory, start + SEC, start + 20 * SEC, Act::Leave).atMs == start + UNFIGHTABLE_MS,
              "beside: a lasting one too, left at 5 s");
        facts.attackers[1].refusal = Refusal::None;
        Decision const d = Next(facts, memory, start + 21 * SEC);
        Check(d.act == Act::Enter && d.unit == 1, "beside: the fightable one first");
    }
    // Not in a cast, a pull or a fight in progress with another
    for (int what = 0; what < 3; ++what)
    {
        Memory memory;
        Facts facts = Attacked({Striker(Refusal::LineOfSight, 4.0f), Striker(Refusal::Dropped, 2.0f)});
        if (what == 0)
        {
            facts.cast.state = CastState::Running;
            facts.cast.msLeft = 9000;
        }
        facts.pulls = what == 1;
        facts.engineInCombat = facts.victim = facts.victimCreature = what == 2;
        Check(Next(facts, memory, start).act == Act::Nothing, "beside: not under " + std::to_string(what));
    }
    // Let go at 1 yd and striking: its mark is lifted once and it is fought. Let go again it is waited on, and left 60
    // s after the lift; let go when that time is over it is left after 5 s. After the mark's end it may be lifted anew
    for (std::uint64_t const secondMs : {20 * SEC, 90 * SEC})
    {
        Memory memory;
        DropMarks marks;
        std::uint64_t const guid = 7;
        marks.Add(guid, start);
        std::uint64_t const firstMs = start + SEC;
        int lifts = 0;
        Seen leave;
        for (std::uint64_t now = firstMs; now < firstMs + 200 * SEC && !leave.any; now += SEC)
        {
            if (now == firstMs + secondMs)
                marks.Add(guid, now);
            bool const held = marks.Holds(guid, now);
            Facts facts = Attacked({Striker(held ? Refusal::Dropped : Refusal::None, 1.0f)});
            facts.engineInCombat = facts.victim = facts.victimCreature = !held;
            facts.attackers[0].measured = !held;
            if (std::optional<std::uint64_t> const lifted = marks.LiftedMs(guid, now))
                facts.attackers[0].sinceLiftMs = now - *lifted;
            Decision const d = Next(facts, memory, now);
            if (d.act == Act::Again)
            {
                ++lifts;
                Check(now == firstMs && d.row && d.unit == 0 && std::string(Choice(d)) == "again" &&
                          d.refusal == Refusal::Dropped,
                      "beside: let go and striking at 1 yd, fought again at the next ask");
                marks.Lift(guid, now);
                Check(!marks.Holds(guid, now) && !marks.Holds(guid, now, [] { return Now{}; }),
                      "beside: a lifted mark refuses nothing");
            }
            if (d.act == Act::Leave)
                leave = Seen{true, now, d};
        }
        Check(lifts == 1, "beside: lifted once");
        std::uint64_t const bound = std::max(PASSING_MS + std::uint64_t(0), secondMs + UNFIGHTABLE_MS);
        Check(leave.any && leave.atMs == firstMs + bound && leave.decision.refusal == Refusal::Dropped,
              "beside: let go twice, left at the bound, second at " + std::to_string(secondMs));
        std::uint64_t const later = start + 2 * DROP_MARK_MS;
        Check(!marks.LiftedMs(guid, later), "beside: an ended mark forgets its lift");
        marks.Add(guid, later);
        Check(marks.Holds(guid, later) && !marks.LiftedMs(guid, later), "beside: let go anew, it may be lifted anew");
    }
    // The lift and the bot's own out-of-reach mark
    {
        DropMarks marks;
        Places const then{{100.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}};
        auto const read = [&then] { return Now{then}; };
        marks.AddUnreached(1, start, then);
        marks.Lift(1, start);
        Check(marks.Holds(1, start, read), "beside: an out-of-reach mark is not lifted");
        marks.Add(2, start);
        marks.Lift(2, start);
        marks.AddUnreached(2, start + SEC, then);
        Check(marks.Holds(2, start + SEC, read) && marks.LiftedMs(2, start + SEC) == start,
              "beside: out of reach after a lift, it is left, and the lift remembered");
    }
}

// awareness-8 BA3: a melee bot shot from ground it may not enter fights another attacker in reach, else goes out of the
// shooter's sight, else leaves; the shooter set aside is fought once nobody else is
void TestShot()
{
    auto const shot = [](std::vector<Attacker> others)
    {
        Attacker shooter = Striker(Refusal::None, 25.0f);
        shooter.measured = true;
        others.push_back(shooter);
        Facts facts = Attacked(std::move(others));
        facts.engineInCombat = facts.victim = facts.victimCreature = facts.victimFought = true;
        facts.wayClosed = facts.melee = facts.victimShoots = true;
        facts.victimStillMs = 4000;
        return facts;
    };
    auto const ask = [](Facts const& facts)
    {
        Memory memory;
        return Next(facts, memory, 100 * SEC);
    };
    Attacker near = Striker(Refusal::None, 2.0f);
    near.inReach = true;
    Attacker const far = Striker(Refusal::None, 20.0f);

    // The three states
    Decision d = ask(shot({far, near}));
    Check(d.act == Act::Switch && d.unit == 1 && d.row && std::string(Choice(d)) == "switch",
          "shot: another attacker in reach is fought");
    Facts corner = shot({far});
    corner.shelter = true;
    d = ask(corner);
    Check(d.act == Act::Hide && d.unit == VICTIM && d.row && std::string(Choice(d)) == "hide",
          "shot: with a corner near, out of the shooter's sight");
    corner.attackers.push_back(near);
    Check(ask(corner).act == Act::Switch, "shot: another in reach goes before the corner");
    d = ask(shot({far}));
    Check(d.act == Act::Leave && d.unit == VICTIM && d.row && std::string(Choice(d)) == "leave",
          "shot: with neither it leaves");
    Facts noWay = shot({});
    noWay.wayClosed = false;
    noWay.noWayMs = NO_WAY_MS;
    Check(ask(noWay).act == Act::Leave, "shot: the approach finds no way, it leaves");
    // Two shooters without a way: one is not let go for the other (batch B's end). A leave that started no walk lets it
    Facts two = noWay;
    two.attackers.push_back(far);
    Check(ask(two).act == Act::Leave, "shot: ... nor to a second shooter, it leaves");
    {
        Memory memory;
        Check(Seeks(two, memory, 0), "shot: two shooters, a place out of their sight is looked for");
        two.shelter = true;
        Check(Next(two, memory, 0).act == Act::Hide, "shot: two shooters, out of their sight");
        two.shelter = false;
        Check(Next(two, memory, SEC).act == Act::Leave && Next(two, memory, 2 * SEC).act == Act::Drop,
              "shot: a leave that starts no walk, then the other one");
    }

    // One in reach it may not fight is no other
    for (Refusal const refusal : {Refusal::Cc, Refusal::Tapped, Refusal::Dropped})
    {
        Attacker refused = near;
        refused.refusal = refusal;
        Check(ask(shot({refused})).act == Act::Leave, std::string("shot: in reach but refused: ") + Word(refusal));
    }

    // Whom the rule does not name
    auto const quietly = [&](auto change, char const* what)
    {
        Facts facts = shot({near});
        change(facts);
        Check(ask(facts).act == Act::Nothing, std::string("shot: not ") + what);
    };
    quietly([](Facts& f) { f.wayClosed = false; }, "with an open way");
    quietly([](Facts& f) { f.melee = false; }, "a ranged bot");
    quietly([](Facts& f) { f.victimShoots = false; }, "before a melee creature");
    quietly([](Facts& f) { f.victimCreature = false; }, "before a player");
    quietly([](Facts& f) { f.pulls = true; }, "under a pull");
    quietly([](Facts& f) { f.cast.state = CastState::Preparing; }, "in a cast");
    quietly([](Facts& f) { f.instanced = true; }, "in an instance");
    quietly([](Facts& f) { f.held = Held::Leaving; }, "in a flight");
    quietly([](Facts& f) { f.victimFell = true; }, "while the shooter's health falls");
    Facts stale = shot({});
    stale.victimFell = true;
    stale.victimStillMs = SHOT_STILL_MS;
    Check(ask(stale).act == Act::Leave, "shot: its health fell 5 s ago, it leaves");

    // A leave that starts no walk is tried again, and holds the 30 s of step 6 not up; a bot told not to leave says so
    {
        Memory memory;
        Facts facts = shot({});
        int leaves = 0;
        for (std::uint64_t now = 0; now < 2 * TAKE_RETRY_MS; now += SEC)
            leaves += Next(facts, memory, now).act == Act::Leave;
        Check(leaves == 2, "shot: a leave that starts no walk, again after 10 s");
        facts.victimStillMs = VICTIM_MS;
        Check(Next(facts, memory, 2 * TAKE_RETRY_MS - SEC).act == Act::Drop,
              "shot: between the leaves, let go at 30 s");
        facts = shot({});
        facts.noRetreat = true;
        memory = Memory{};
        d = Next(facts, memory, 0);
        Check(d.act == Act::Nothing && d.row && d.leave, "shot: it may not leave, the row only");
    }

    // Set aside for the other one: refused while that lives, fought again at the next ask after it, wherever it stands,
    // and left when its way is still closed. Never passed over for good, nor left for the mark alone
    {
        DropMarks marks;
        Memory memory;
        std::uint64_t const shooter = 7;
        std::uint64_t now = 100 * SEC;
        Check(Next(shot({near}), memory, now).act == Act::Switch, "aside: the other one first");
        marks.SetAside(shooter, now);
        Check(marks.Holds(shooter, now) && marks.Aside(shooter, now), "aside: no pick takes it");
        Attacker set = Striker(Refusal::Dropped, 25.0f);
        set.aside = true;
        Facts facts = Attacked({near, set});
        facts.attackers[0].measured = true;
        facts.engineInCombat = facts.victim = facts.victimCreature = facts.victimFell = facts.victimFought = true;
        facts.melee = true;
        for (int i = 0; i < 20; ++i)
            Check(Next(facts, memory, now += SEC).act == Act::Nothing, "aside: the other fight goes on");
        facts = Attacked({set});
        d = Next(facts, memory, now += SEC);
        Check(d.act == Act::Again && d.unit == 0 && d.row, "aside: alone, it is fought again at once");
        marks.End(shooter);
        Check(!marks.Holds(shooter, now) && !marks.LiftedMs(shooter, now), "aside: its mark is gone");
        Check(Next(shot({}), memory, now += 4 * SEC).act == Act::Leave, "aside: its way still closed, it leaves");
        marks.SetAside(shooter, now);
        marks.Add(shooter, now + SEC);
        Check(marks.Holds(shooter, now + SEC) && !marks.Aside(shooter, now + SEC), "aside: a drop after it is a drop");
        Check(!marks.Aside(shooter, now + DROP_MARK_MS + SEC), "aside: the mark ends");
    }
}

// awareness-8 BA3b: the search for a place out of the shooter's sight, the hide and its three ends
void TestHide()
{
    std::uint64_t const start = 100 * SEC;
    Attacker shooter = Striker(Refusal::None, 25.0f);
    shooter.measured = true;
    Facts shot = Attacked({shooter});
    shot.engineInCombat = shot.victim = shot.victimCreature = shot.victimFought = true;
    shot.wayClosed = shot.melee = shot.victimShoots = true;
    shot.victimStillMs = 4000;

    // The search: awaited, for a time only, and only where its answer counts
    {
        Memory memory;
        Check(Seeks(shot, memory, start), "hide: a place is looked for");
        Facts looks = shot;
        looks.seeks = true;
        Decision const d = Next(looks, memory, start);
        Check(d.act == Act::Nothing && !d.row, "hide: the search is awaited");
        Check(Seeks(shot, memory, start + SEEK_MS - 1), "hide: ... and goes on");
        Check(!Seeks(shot, memory, start + SEEK_MS), "hide: ... for 2 s");
        Check(Next(shot, memory, start + SEEK_MS).act == Act::Leave, "hide: no place found, it leaves");
        Check(Seeks(shot, memory, start + HIDE_AGAIN_MS), "hide: looked for again after a minute");
        auto const never = [&](auto change, char const* what)
        {
            Facts facts = shot;
            change(facts);
            Memory fresh;
            Check(!Seeks(facts, fresh, start) && !fresh.seekMs, std::string("hide: no search ") + what);
        };
        never([](Facts& f) { f.wayClosed = false; }, "with an open way");
        never([](Facts& f) { f.instanced = true; }, "in an instance");
        never([](Facts& f) { f.held = Held::Leaving; }, "in a flight");
        Attacker near = Striker(Refusal::None, 2.0f);
        near.inReach = true;
        never([&](Facts& f) { f.attackers.push_back(near); }, "beside another one in reach");
    }

    Memory memory;
    Facts corner = shot;
    corner.shelter = true;
    Decision d = Next(corner, memory, start);
    Check(d.act == Act::Hide && d.hides && d.row, "hide: it goes");
    // The other shooter's turn comes at once: no second hide
    Check(!Seeks(shot, memory, start + 20 * SEC) && Next(corner, memory, start + 20 * SEC).act == Act::Leave,
          "hide: not to and fro between two");
    memory = Memory{};
    Next(corner, memory, start);

    Attacker aside = Striker(Refusal::Dropped, 25.0f);
    aside.aside = true;
    Facts hidden = Attacked({aside});
    hidden.hides = hidden.unseen = hidden.there = true;
    Memory const went = memory;
    // Unseen it waits, however long step 5 would have
    std::uint64_t now = start;
    while ((now += SEC) < start + HIDE_MS)
    {
        d = Next(hidden, memory, now);
        Check(d.act == Act::Nothing && d.hides && !d.row, "hide: it waits for the shooter");
    }
    d = Next(hidden, memory, now);
    Check(d.act == Act::Leave && !d.hides && d.unit == 0 && d.row && std::string(Choice(d)) == "leave",
          "hide: the shooter does not come, it leaves");
    Facts stays = hidden;
    stays.noRetreat = true;
    memory = went;
    Check(Next(stays, memory, now).act == Act::Again, "hide: ... or fights where it may not leave");

    // It came: beside the bot, or into its sight
    Facts came = hidden;
    came.attackers[0].distance = 6.0f;
    memory = went;
    d = Next(came, memory, start + 5 * SEC);
    Check(d.act == Act::Again && !d.hides && d.unit == 0 && std::string(Choice(d)) == "again",
          "hide: the shooter beside it is fought");
    came = hidden;
    came.unseen = false;
    memory = went;
    Check(Next(came, memory, start + 5 * SEC).act == Act::Again, "hide: the shooter that sees it is fought");

    // Anything else ends it: another attacker, one it cannot fight, nobody left, a flight
    auto const ends = [&](std::vector<Attacker> attackers, Held held, Act act, char const* what)
    {
        Facts facts = Attacked(std::move(attackers));
        facts.hides = facts.unseen = facts.there = true;
        facts.held = held;
        Memory at = went;
        Decision const end = Next(facts, at, start + 2 * SEC);
        Check(end.act == act && !end.hides, std::string("hide: ends ") + what);
    };
    ends({aside, Striker(Refusal::None, 9.0f)}, Held::None, Act::Enter, "for another attacker");
    ends({aside, Striker(Refusal::Unreachable, 9.0f)}, Held::None, Act::Nothing, "beside one it cannot fight");
    ends({}, Held::None, Act::Nothing, "with nobody left");
    // One that strikes it from beside is fought, though it was let go before or a corner hides it; not the far shooter
    Attacker beside = Striker(Refusal::Dropped, 3.0f);
    ends({aside, beside}, Held::None, Act::Again, "for one let go that strikes it");
    beside.refusal = Refusal::LineOfSight;
    ends({aside, beside}, Held::None, Act::StepUp, "for a hidden one that strikes it");

    // It does not get to the place: it stands under fire no longer than the walk takes
    Facts stuck = hidden;
    stuck.there = false;
    memory = went;
    Check(Next(stuck, memory, start + HIDE_WALK_MS - 1).hides, "hide: it walks there");
    d = Next(stuck, memory, start + HIDE_WALK_MS);
    Check(d.act == Act::Leave && !d.hides, "hide: it does not get there, it leaves");
    ends({aside}, Held::Leaving, Act::Nothing, "in a flight");
}

// The reach mark beside the bot (awareness-9 BE8)
void TestStaleMark()
{
    Spot const bot;
    float const melee = 5.0f;
    auto const judged = [&](Spot const& unit, bool inSight)
    {
        bool const reaches = ReachesVictim(true, InMeleeYards(bot, unit, melee), inSight);
        return Judge(Refusal::None, reaches, true, true, true);
    };
    Check(judged({1.0f, 0.0f, 0.0f}, true) == Refusal::None, "stale mark: at 1 yd it is fought");
    Check(judged({1.0f, 0.0f, 5.0f}, true) == Refusal::Unreachable, "stale mark: 5 yd of height, it holds");
    Check(judged({8.0f, 0.0f, 0.0f}, true) == Refusal::Unreachable, "stale mark: at 8 yd it holds");
    Check(judged({1.0f, 0.0f, 0.0f}, false) == Refusal::Unreachable, "stale mark: no sight, it holds");
    Check(ReachesVictim(false, false, false), "no mark: it reaches");
}

// The rule's mutants: each has to fail a check of its own
void Mutants()
{
    for (auto const& [change, name] : {std::pair{Mutant::OtherNotAsked, "OtherNotAsked"},
                                       std::pair{Mutant::ItselfAsOther, "ItselfAsOther"},
                                       std::pair{Mutant::GapNotAsked, "GapNotAsked"},
                                       std::pair{Mutant::BesideOff, "BesideOff"},
                                       std::pair{Mutant::YardsNotAsked, "YardsNotAsked"},
                                       std::pair{Mutant::HeightNotAsked, "HeightNotAsked"},
                                       std::pair{Mutant::StrikeNotAsked, "StrikeNotAsked"},
                                       std::pair{Mutant::LiftNotKept, "LiftNotKept"},
                                       std::pair{Mutant::ShotOff, "ShotOff"},
                                       std::pair{Mutant::ReachNotAsked, "ReachNotAsked"},
                                       std::pair{Mutant::ShelterNotAsked, "ShelterNotAsked"},
                                       std::pair{Mutant::HurtNotAsked, "HurtNotAsked"},
                                       std::pair{Mutant::AsideAsDropped, "AsideAsDropped"},
                                       std::pair{Mutant::HideForever, "HideForever"},
                                       std::pair{Mutant::CameNotAsked, "CameNotAsked"},
                                       std::pair{Mutant::HideAtOnce, "HideAtOnce"},
                                       std::pair{Mutant::SeekNotAwaited, "SeekNotAwaited"},
                                       std::pair{Mutant::BlowsWait, "BlowsWait"},
                                       std::pair{Mutant::WalkForever, "WalkForever"},
                                       std::pair{Mutant::MarkHolds, "MarkHolds"},
                                       std::pair{Mutant::StaleHeight, "StaleHeight"},
                                       std::pair{Mutant::MatesNotAsked, "MatesNotAsked"},
                                       std::pair{Mutant::HealsNotAsked, "HealsNotAsked"},
                                       std::pair{Mutant::AnswersAtOnce, "AnswersAtOnce"},
                                       std::pair{Mutant::AnswerNotKept, "AnswerNotKept"},
                                       std::pair{Mutant::StaleSight, "StaleSight"}})
    {
        std::uint64_t const before = failed;
        std::uint64_t const asked = checks;
        mutant = change;
        quiet = true;
        TestNoWay();
        TestRested();
        TestBeside();
        TestShot();
        TestHide();
        TestStaleMark();
        TestAnswersShooter();
        quiet = false;
        mutant = Mutant::None;
        bool const caught = failed > before;
        failed = before;
        checks = asked;
        Check(caught, std::string("mutant survived: ") + name);
    }
}

// When the rule is asked (CNL8): a give-up is held for one turn of the AI, so it does not wait for the regular ask
void TestAskNow()
{
    Check(!AskNow(false, true, ASK_MS - 1, true, false, false), "ask: a fight waits for ASK_MS");
    Check(AskNow(false, true, ASK_MS, true, true, false), "ask: a fight each ASK_MS");
    Check(!AskNow(false, false, ASK_MS, false, false, false), "ask: no fight, no regular ask");
    Check(AskNow(true, false, 0, false, false, false), "ask: a time set for it");
    Check(AskNow(false, true, 1, true, false, true), "ask: a walk given up 1 ms after the last ask, at once");
    Check(!AskNow(false, true, 1, true, true, true), "ask: a walk given up in combat waits for ASK_MS");
    Check(!AskNow(false, false, 1, false, false, true), "ask: a walk given up out of the combat engine is its owner's");
}

void Cases()
{
    // Judge: the predicate first, then the reach mark on the victim (CF.101), then the rule's own tests
    Check(Judge(Refusal::Untargetable, false, false, false, false) == Refusal::Untargetable, "judge: predicate first");
    Check(Judge(Refusal::Dropped, false, true, true, true) == Refusal::Dropped, "judge: predicate before the mark");
    Check(Judge(Refusal::None, false, false, false, false) == Refusal::Unreachable, "judge: the mark before the tests");
    Check(Judge(Refusal::None, true, false, true, true) == Refusal::InvalidAttack, "judge: invalid attack");
    Check(Judge(Refusal::None, true, true, false, true) == Refusal::LineOfSight, "judge: line of sight");
    Check(Judge(Refusal::None, true, true, true, false) == Refusal::BeyondSight, "judge: beyond sight");
    Check(Judge(Refusal::None, true, true, true, true) == Refusal::None, "judge: fightable");
    Check(IsPassing(Refusal::Cc) && IsPassing(Refusal::Immune) && IsPassing(Refusal::Untargetable) &&
              IsPassing(Refusal::Unseen),
          "passing codes");
    Check(IsLasting(Refusal::Unreachable), "unreachable is lasting (KD.1)");
    Check(std::string(Word(Refusal::Unreachable)) == "unreachable", "unreachable's word");

    // Step 6's unit (CF.101): the victim, else in combat the engine's target if a creature
    Check(Measured(true, true, true) == Measure::Victim && Measured(false, true, false) == Measure::Victim,
          "measured: the victim first");
    Check(Measured(true, false, true) == Measure::Target, "measured: in combat without a victim, the target");
    Check(Measured(false, false, true) == Measure::None && Measured(true, false, false) == Measure::None,
          "measured: out of combat or no creature target, none");

    // The stall row (CF.101): once per stretch of STALL_MS with the flag on and the engine out of combat; a held,
    // instanced or engaged ask restarts the stretch
    {
        Memory memory;
        Facts facts;
        facts.flag = true;
        bool early = false;
        for (std::uint64_t now = 0; now < STALL_MS; now += SEC)
            early = StallDue(facts, memory, now) || early;
        Check(!early, "stall: not before 5 min");
        Check(StallDue(facts, memory, STALL_MS), "stall: at 5 min");
        Check(!StallDue(facts, memory, 2 * STALL_MS), "stall: once per stretch");
        for (int restart = 0; restart < 4; ++restart)
        {
            Facts other = facts;
            other.held = restart == 0 ? Held::Leaving : Held::None;
            other.instanced = restart == 1;
            other.engineInCombat = restart == 2;
            other.flag = restart != 3;
            std::uint64_t const at = (3 + 2 * restart) * STALL_MS;
            StallDue(other, memory, at);
            bool const begins = !StallDue(facts, memory, at + SEC);
            Check(begins && !StallDue(facts, memory, at + STALL_MS) && StallDue(facts, memory, at + SEC + STALL_MS),
                  "stall: a new stretch from the first ask after restart " + std::to_string(restart));
        }
    }
    for (std::uint8_t code = static_cast<std::uint8_t>(Refusal::Unavailable);
         code < static_cast<std::uint8_t>(Refusal::Count); ++code)
        Check(IsLasting(static_cast<Refusal>(code)) && std::string(Word(static_cast<Refusal>(code))) != "?",
              "lasting code with a word");
    Check(!IsLasting(Refusal::None) && !IsPassing(Refusal::None), "none refuses nothing");

    // I1: a fightable attacker, nothing held, open world: enter the nearest fightable one at the ask
    {
        Memory memory;
        Facts facts = Attacked({A(Refusal::None, 8.0f), A(Refusal::None, 4.0f)});
        Decision const d = Next(facts, memory, 0);
        Check(d.step == Step::Enter && d.act == Act::Enter && d.row && d.unit == 1, "I1: enter the nearest");
        Check(std::string(Choice(d)) == "enter", "I1: the enter row's word");
    }

    // Passing and fightable: the fightable one is entered, never the controlled one (I9)
    {
        Memory memory;
        Facts facts = Attacked({A(Refusal::Cc, 2.0f), A(Refusal::None, 9.0f)});
        Decision const d = Next(facts, memory, 0);
        Check(d.act == Act::Enter && d.unit == 1, "passing and fightable: enter the fightable one");
    }

    // I2 and I9, passing alone: the wait row once, no leave before 60 s, the leave at 60 s, its take retried
    {
        Memory memory;
        Facts facts = Attacked({A(Refusal::Cc, 5.0f)});
        Decision const first = Next(facts, memory, 0);
        Check(first.step == Step::NoneFightable && !first.leave && first.row && first.refusal == Refusal::Cc &&
                  first.unit == 0 && first.act == Act::Nothing,
              "I2: passing alone writes wait");
        Check(std::string(Choice(first)) == "wait", "I2: the wait row's word");
        bool quiet = true;
        for (std::uint64_t now = SEC; now < PASSING_MS; now += SEC)
        {
            Decision const d = Next(facts, memory, now);
            quiet = quiet && d.step == Step::NoneFightable && !d.leave && !d.row && d.act == Act::Nothing;
        }
        Check(quiet, "I9: no second wait row and no leave before 60 s");
        Decision const leave = Next(facts, memory, PASSING_MS);
        Check(leave.leave && leave.row && leave.act == Act::Leave && leave.refusal == Refusal::Cc &&
                  leave.valueMs == PASSING_MS,
              "I2: the leave at T + 60 s");
        Check(std::string(Choice(leave)) == "leave", "I2: the leave row's word");
        Decision const again = Next(facts, memory, PASSING_MS + SEC);
        Check(again.leave && !again.row && again.act == Act::Nothing, "a take is not repeated at every ask");
        Seen const retry = FirstAct(facts, memory, PASSING_MS + 2 * SEC, PASSING_MS + 20 * SEC, Act::Leave);
        Check(retry.any && retry.atMs == PASSING_MS + TAKE_RETRY_MS && !retry.decision.row,
              "a take that started no walk is tried again after 10 s, without a second row");
    }

    // Passing and lasting: the leave at T + 5 s, by the lasting one; no wait row
    {
        Memory memory;
        Facts facts = Attacked({A(Refusal::Cc, 2.0f), A(Refusal::LineOfSight, 9.0f)});
        Decision const first = Next(facts, memory, 0);
        Check(first.step == Step::NoneFightable && !first.row && first.act == Act::Nothing,
              "passing and lasting: no wait row");
        Seen const leave = FirstAct(facts, memory, SEC, 30 * SEC, Act::Leave);
        Check(leave.any && leave.atMs == UNFIGHTABLE_MS && leave.decision.row && leave.decision.unit == 1 &&
                  leave.decision.refusal == Refusal::LineOfSight,
              "passing and lasting: leave at T + 5 s by the lasting refusal");
    }

    // A passing refusal that ends: entered at the next ask
    {
        Memory memory;
        Facts facts = Attacked({A(Refusal::Cc, 5.0f)});
        Next(facts, memory, 0);
        Next(facts, memory, 10 * SEC);
        facts.attackers[0].refusal = Refusal::None;
        Decision const d = Next(facts, memory, 11 * SEC);
        Check(d.act == Act::Enter && d.unit == 0, "a passing refusal that ends: enter at the next ask");
        // and a new T starts if it is controlled again
        facts.attackers[0].refusal = Refusal::Cc;
        facts.engineInCombat = false;
        Decision const again = Next(facts, memory, 12 * SEC);
        Check(again.row && !again.leave && again.valueMs == 0, "a new T writes its own wait row");
    }

    // Carried and an order: the row once, again at a combat edge, never an enter (I8)
    for (Held held : {Held::Carried, Held::Order, Held::Leaving, Held::Channel})
    {
        Memory memory;
        Facts facts = Attacked({A(Refusal::None, 5.0f)});
        facts.held = held;
        Decision const first = Next(facts, memory, 0);
        Decision const second = Next(facts, memory, SEC);
        facts.flag = false;
        Decision const edge = Next(facts, memory, 2 * SEC);
        Check(first.step == Step::Held && first.row && first.held == held && first.act == Act::Nothing &&
                  std::string(Choice(first)) == "held",
              std::string("I8: held ") + Word(held) + " writes its row");
        Check(second.step == Step::Held && !second.row, std::string("I8: held ") + Word(held) + " row once");
        Check(edge.row && edge.act == Act::Nothing, std::string("I8: held ") + Word(held) + " row at the edge");
        facts.held = Held::None;
        facts.flag = true;
        Check(Next(facts, memory, 3 * SEC).act == Act::Enter, std::string("held ") + Word(held) + " ends: enter");
    }

    // An instanced map: nothing but steps 1 and 2 (I8) and the drop of a chosen creature nobody fights (DN11,
    // TestChosenInInstance)
    {
        Memory memory;
        Facts facts = Attacked({A(Refusal::None, 5.0f)});
        facts.instanced = true;
        Check(Next(facts, memory, 0).act == Act::Nothing, "I8: instanced: no enter");
        facts.attackers[0].refusal = Refusal::Cc;
        Check(!FirstAct(facts, memory, SEC, 120 * SEC, Act::Leave).any, "I8: instanced: no leave");
        facts.cast.state = CastState::Preparing;
        facts.cast.msLeft = 0;
        Next(facts, memory, 200 * SEC);
        Decision const d = Next(facts, memory, 201 * SEC);
        Check(d.step == Step::StuckCast && d.act == Act::Interrupt, "I8: instanced: a stuck cast is interrupted");
    }

    // I3: an open-world victim without progress 30 s is dropped; I4: one that falls is not
    {
        Memory memory;
        Facts facts;
        facts.engineInCombat = true;
        facts.flag = true;
        facts.victim = true;
        facts.victimCreature = true;
        facts.attackers = {A(Refusal::None, 3.0f)};
        facts.victimStillMs = VICTIM_MS - 1;
        Check(Next(facts, memory, 0).act == Act::Nothing, "I4: a victim that fell within 30 s is kept");
        facts.victimStillMs = VICTIM_MS;
        Decision const d = Next(facts, memory, SEC);
        Check(d.step == Step::Drop && d.unit == VICTIM && d.valueMs == VICTIM_MS, "I3: drop at 30 s");
        facts.victimCreature = false;
        Check(Next(facts, memory, 2 * SEC).act == Act::Nothing, "I3: a player victim is not dropped");
        facts.victimCreature = true;
        facts.instanced = true;
        Check(Next(facts, memory, 3 * SEC).act == Act::Nothing, "I3: in combat open world only");
    }

    // I4: a fightable attacker on the bot is not left
    {
        Memory memory;
        Facts facts = Attacked({A(Refusal::None, 3.0f)});
        facts.engineInCombat = true;
        Check(!FirstAct(facts, memory, 0, 120 * SEC, Act::Leave).any, "I4: no leave with a fightable attacker");
    }

    // I2/I4 (R1 answer): a fight in progress holds both leaves past their bound; the leave comes at the first ask
    // after the victim dies or stalls 30 s. T runs on through the fight
    for (Refusal refusal : {Refusal::Cc, Refusal::LineOfSight, Refusal::Unreachable})
    {
        std::uint64_t const bound = IsPassing(refusal) ? PASSING_MS : UNFIGHTABLE_MS;
        for (bool dies : {true, false})
        {
            Memory memory;
            Facts facts = Attacked({A(refusal, 4.0f)});
            facts.engineInCombat = true;
            facts.victim = true;
            facts.victimCreature = true;
            bool held = true;
            std::uint64_t const end = bound + 40 * SEC;
            for (std::uint64_t now = 0; now < end; now += SEC)
            {
                facts.victimStillMs = static_cast<std::uint32_t>(now % (10 * SEC));
                held = held && Next(facts, memory, now).act != Act::Leave;
            }
            Check(held, std::string("R1: no leave while the victim falls (") + Word(refusal) + ")");
            if (dies)
            {
                facts.victim = false;
                facts.engineInCombat = false;
            }
            else
                facts.victimStillMs = VICTIM_MS;
            Decision const d = Next(facts, memory, end);
            Check(d.act == Act::Leave && d.row && d.valueMs == end,
                  std::string("R1: the leave at the first ask after the victim ") + (dies ? "dies (" : "stalls (") +
                      Word(refusal) + ")");
        }
    }

    // I5: never enters a unit the predicate or its tests refuse, nor one dropped while its mark lasts
    {
        Memory memory;
        Facts facts = Attacked({A(Refusal::Dropped, 1.0f), A(Refusal::InvalidAttack, 2.0f)});
        Check(!FirstAct(facts, memory, 0, 10 * SEC, Act::Enter).any, "I5: no enter of a dropped or invalid unit");
        facts.attackers.push_back(A(Refusal::None, 9.0f));
        Decision const d = Next(facts, memory, 11 * SEC);
        Check(d.act == Act::Enter && d.unit == 2, "I5: the fightable one, though farther");
    }

    // The drop's mark (CF.76): held from the drop until 5 min after it and ended by time alone; a unit dropped again
    // starts it anew; a drop prunes the expired marks
    {
        DropMarks marks;
        Check(marks.Empty() && !marks.Holds(1, 0), "mark: none before a drop");
        marks.Add(1, 10 * SEC);
        Check(!marks.Empty() && marks.Holds(1, 10 * SEC) && marks.Holds(1, 10 * SEC + DROP_MARK_MS - 1),
              "mark: held until 5 min after the drop");
        Check(!marks.Holds(1, 10 * SEC + DROP_MARK_MS), "mark: ended 5 min after the drop");
        Check(!marks.Holds(2, 10 * SEC), "mark: only the dropped unit");
        marks.Add(2, 20 * SEC);
        marks.Add(1, 100 * SEC);
        Check(marks.Size() == 2 && marks.Holds(1, 100 * SEC + DROP_MARK_MS - 1),
              "mark: a unit dropped again is marked from its new drop");
        marks.Add(3, 20 * SEC + DROP_MARK_MS);
        Check(marks.Size() == 2 && !marks.Holds(2, 20 * SEC + DROP_MARK_MS) &&
                  marks.Holds(1, 20 * SEC + DROP_MARK_MS) && marks.Holds(3, 20 * SEC + DROP_MARK_MS),
              "mark: a drop prunes the expired marks");
    }

    // A mark for a while (CombatTarget::LeaveAlone): it ends by its own length, and never shortens a longer one
    {
        DropMarks marks;
        marks.Add(1, 10 * SEC, 3 * SEC);
        Check(marks.Holds(1, 13 * SEC - 1) && !marks.Holds(1, 13 * SEC), "mark: held for its own length");
        marks.Add(1, 12 * SEC, 3 * SEC);
        Check(marks.Size() == 1 && marks.Holds(1, 15 * SEC - 1), "mark: renewed");
        marks.Add(1, 12 * SEC);
        marks.Add(1, 20 * SEC, 3 * SEC);
        Check(marks.Holds(1, 12 * SEC + DROP_MARK_MS - 1), "mark: a short one keeps the later end");
        marks.Add(2, 20 * SEC, 3 * SEC);
        marks.End(1);
        Check(!marks.Holds(1, 20 * SEC) && marks.Holds(2, 20 * SEC), "mark: ended for its unit alone");
    }

    // End leaves the bot's own out-of-reach mark, which still sleeps when either moves; a LeaveAlone mark that
    // replaced it ends
    {
        DropMarks marks;
        Places const then{{100.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}};
        Now now{then};
        auto const read = [&]() { return now; };
        marks.AddUnreached(1, 10 * SEC, then);
        marks.End(1);
        Check(marks.Holds(1, 20 * SEC, read), "unreached: outlives End");
        now.at.unit.x += 11.0f;
        Check(!marks.Holds(1, 20 * SEC, read), "unreached: after End it sleeps when the unit moved");
        now.at = then;
        now.at.bot.x += 11.0f;
        Check(!marks.Holds(1, 20 * SEC, read), "unreached: after End it sleeps when the bot moved");
        marks.Add(1, 20 * SEC, 3 * SEC);
        marks.End(1);
        Check(marks.Empty(), "unreached: a LeaveAlone mark that replaced it ends");
    }

    // A unit left as out of reach (KE2e): left while both stand; not once either has moved, it reaches the bot or it
    // is in melee range; left again back at the places, until its time ends
    {
        DropMarks marks;
        Places const then{{100.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}};
        marks.AddUnreached(1, 10 * SEC, then);
        Now now{then, false, false};
        auto const read = [&now] { return now; };
        std::uint64_t const later = 20 * SEC;
        Check(marks.Holds(1, later, read), "unreached: left while both stand");
        now.at.unit.x = 100.0f + UNREACHED_MOVED_YARDS;
        now.at.bot.y = UNREACHED_MOVED_YARDS;
        Check(marks.Holds(1, later, read), "unreached: a small step changes nothing");
        now.at = then;
        now.at.unit.z = UNREACHED_MOVED_YARDS + 1.0f;
        Check(!marks.Holds(1, later, read), "unreached: the unit moved");
        now.at = then;
        now.at.bot.x = -UNREACHED_MOVED_YARDS - 1.0f;
        Check(!marks.Holds(1, later, read), "unreached: the bot moved");
        now.at = then;
        Check(marks.Holds(1, later, read), "unreached: left again back at the places");
        now.reachesVictim = true;
        Check(!marks.Holds(1, later, read), "unreached: it reaches whom it fights, the bot or a mate");
        now.reachesVictim = false;
        now.inMelee = true;
        Check(!marks.Holds(1, later, read), "unreached: in melee range");
        now.inMelee = false;
        Check(marks.Holds(1, 10 * SEC + DROP_MARK_MS - 1, read) && !marks.Holds(1, 10 * SEC + DROP_MARK_MS, read),
              "unreached: ends with time");
        Check(!marks.Holds(2, later, read), "unreached: only that unit");
        marks.Add(1, later);
        now.inMelee = true;
        Check(marks.Holds(1, later, read), "unreached: a drop of it ends by time alone");
        marks.AddUnreached(1, later, then);
        Check(marks.Size() == 1 && marks.Holds(1, later, read), "unreached: a running drop mark stays one");
        marks.AddUnreached(1, later + 2 * DROP_MARK_MS, then);
        Check(!marks.Holds(1, later + 2 * DROP_MARK_MS, read), "unreached: after an ended drop mark");
        now.inMelee = false;
        Check(marks.Holds(1, later + 2 * DROP_MARK_MS, read),
              "unreached: an ended drop mark does not stand in the way");

        marks.Add(3, later, 3 * SEC);
        Check(marks.Holds(3, later, read), "unreached: a plain mark ignores where the two stand");
        marks.AddUnreached(3, later + SEC, then);
        Check(marks.Holds(3, later + 2 * SEC, read) && !marks.Holds(3, later + 3 * SEC),
              "unreached: a running plain mark keeps its own end");
        Check(marks.FirstOf([](std::uint64_t guid) { return guid == 3; }) == 3 &&
                  !marks.FirstOf([](std::uint64_t guid) { return guid == 4; }),
              "a marked unit is found by its guid");
        Places const moved{{100.0f, 0.0f, 0.0f}, {50.0f, 0.0f, 0.0f}};
        marks.AddUnreached(5, later, then);
        marks.AddUnreached(5, later, moved);
        now.at = moved;
        Check(marks.Holds(5, later, read), "unreached: marked anew where the bot stands now");
        now.at = then;
        Check(marks.Holds(5, later, read), "unreached: marked anew in the flight, left at the first place too");
        now.at.bot.x = 25.0f;
        Check(!marks.Holds(5, later, read), "unreached: not between the two places");
        now.at = then;
        now.at.unit.z = UNREACHED_MOVED_YARDS + 1.0f;
        Check(!marks.Holds(5, later, read), "unreached: at neither place once the unit moved");
        // a second mark within 10 yd of the latest pair keeps the older one
        marks.AddUnreached(6, later, then);
        marks.AddUnreached(6, later, moved);
        Places near = moved;
        near.bot.x += 2.0f;
        marks.AddUnreached(6, later, near);
        now.at = then;
        Check(marks.Holds(6, later, read), "unreached: a mark at the same place keeps the first place");
        now.at = near;
        Check(marks.Holds(6, later, read), "unreached: and holds at the latest");
        Places far = near;
        far.bot.x += 40.0f;
        marks.AddUnreached(6, later, far);
        now.at = moved;
        Check(marks.Holds(6, later, read), "unreached: a mark farther on keeps the pair before it");
        marks.AddUnreached(5, later + DROP_MARK_MS, then);
        now.at = moved;
        Check(!marks.Holds(5, later + DROP_MARK_MS, read), "unreached: an ended mark's place is no longer one");
    }

    // The drop's chain (I3, I5): a still victim that also attacks the bot is dropped at 30 s and marked; the predicate
    // then refuses it (Dropped), so while it attacks again it is never entered and the bot leaves at T + 5 s; once
    // the mark ends it is a fightable attacker again
    {
        Memory memory;
        DropMarks marks;
        std::uint64_t const guid = 7;
        std::uint64_t const dropMs = 40 * SEC;
        Facts facts = Attacked({A(Refusal::None, 3.0f)});
        facts.engineInCombat = true;
        facts.victim = true;
        facts.victimCreature = true;
        facts.victimStillMs = VICTIM_MS;
        Decision const drop = Next(facts, memory, dropMs);
        Check(drop.step == Step::Drop && drop.act == Act::Drop && drop.row && drop.unit == VICTIM &&
                  std::string(Choice(drop)) == "drop",
              "drop: the still victim is dropped at 30 s with its row");
        marks.Add(guid, dropMs);
        facts.engineInCombat = false;
        facts.victim = false;
        facts.victimStillMs = 0;
        bool entered = false;
        Seen leave;
        for (std::uint64_t now = dropMs + SEC; now < dropMs + DROP_MARK_MS; now += SEC)
        {
            facts.attackers[0].refusal = marks.Holds(guid, now) ? Refusal::Dropped : Refusal::None;
            Decision const d = Next(facts, memory, now);
            entered = entered || d.act == Act::Enter;
            if (d.act == Act::Leave && !leave.any)
                leave = Seen{true, now, d};
        }
        Check(!entered, "I5: a dropped unit that attacks again is not entered while its mark lasts");
        Check(leave.any && leave.atMs == dropMs + SEC + UNFIGHTABLE_MS && leave.decision.refusal == Refusal::Dropped &&
                  leave.decision.row,
              "drop: attacked again by it, the bot leaves at T + 5 s");
        facts.attackers[0].refusal = marks.Holds(guid, dropMs + DROP_MARK_MS) ? Refusal::Dropped : Refusal::None;
        Check(Next(facts, memory, dropMs + DROP_MARK_MS).act == Act::Enter,
              "the mark ends 5 min after the drop: the unit is entered again");
    }

    // I7: a stuck cast is interrupted after 1 s; a non-combat cast with more than 2 s left is interrupted
    {
        Memory memory;
        Facts facts;
        facts.engineInCombat = true;
        facts.cast.state = CastState::Preparing;
        facts.cast.msLeft = 0;
        Check(Next(facts, memory, 0).act == Act::Nothing, "I7: a stuck cast's first ask");
        Check(Next(facts, memory, STUCK_CAST_MS - 1).act == Act::Nothing, "I7: not before its second");
        Decision const d = Next(facts, memory, STUCK_CAST_MS);
        Check(d.step == Step::StuckCast && d.act == Act::Interrupt && d.row && d.valueMs == STUCK_CAST_MS,
              "I7: the stuck cast is interrupted at 1 s, either engine");
        facts.cast.msLeft = 200;
        Next(facts, memory, 2 * SEC);
        facts.cast.msLeft = 0;
        Check(Next(facts, memory, 2 * SEC + 500).act == Act::Nothing, "I7: a cast with time left resets the second");
    }
    {
        Memory memory;
        Facts facts = Attacked({A(Refusal::None, 5.0f)});
        facts.cast.state = CastState::Preparing;
        facts.cast.msLeft = NONCOMBAT_GRACE_MS + 1;
        Decision const d = Next(facts, memory, 0);
        Check(d.step == Step::NonCombatCast && d.act == Act::Interrupt && d.valueMs == NONCOMBAT_GRACE_MS + 1,
              "I7: a non-combat cast with more than 2 s left is interrupted");
        Check(d.enter && d.unit == 0, "KG.3: the same ask enters the fight at the unit");
        facts.cast.state = CastState::Running;
        Check(Next(facts, memory, SEC).step == Step::NonCombatCast, "I7: a channel too");
        // I12 (CF.101): a shorter one ends by itself; nothing until then, the enter at the first ask after
        facts.cast.msLeft = NONCOMBAT_GRACE_MS;
        Decision const grace = Next(facts, memory, 2 * SEC);
        Check(grace.step == Step::None && grace.act == Act::Nothing && !grace.row,
              "I12: nothing under a non-combat cast with 2 s left");
        facts.cast.msLeft = 1;
        Check(Next(facts, memory, 2 * SEC + 500).act == Act::Nothing, "I12: nothing to its last ms");
        facts.cast.state = CastState::None;
        facts.cast.msLeft = 0;
        Check(Next(facts, memory, 2 * SEC + 600).act == Act::Enter, "I12: the enter at the first ask after its end");
        facts.cast.state = CastState::Running;
        Check(Next(facts, memory, 2 * SEC + 700).act == Act::Enter, "I12: an endless channel (0 left) entered at once");
        facts.cast.msLeft = 5000;
        facts.engineInCombat = true;
        Check(Next(facts, memory, 3 * SEC).act == Act::Nothing, "I7: a cast in combat is the engine's");
        facts.engineInCombat = false;
        facts.attackers[0].refusal = Refusal::Cc;
        Check(Next(facts, memory, 4 * SEC).act != Act::Interrupt, "I7: no fightable attacker, no interrupt");
        facts.attackers[0].refusal = Refusal::None;
        facts.cast.hold = true;
        facts.held = Held::Channel;
        Decision const hold = Next(facts, memory, 5 * SEC);
        Check(hold.step == Step::Held && hold.act == Act::Nothing, "I7: a hold's channel stays its hold's");
        facts.cast.hold = false;
        facts.held = Held::Order;
        Decision const held = Next(facts, memory, 6 * SEC);
        Check(held.act == Act::Interrupt && !held.enter, "I8: step 2 acts while held, and only breaks");
        facts.held = Held::None;
        facts.instanced = true;
        Decision const inside = Next(facts, memory, 7 * SEC);
        Check(inside.act == Act::Interrupt && !inside.enter, "KG.3: in an instance it only breaks");
    }
    // KG.1: the limit itself, in ms
    {
        Memory memory;
        Facts facts = Attacked({A(Refusal::None, 5.0f)});
        facts.cast.state = CastState::Preparing;
        facts.cast.msLeft = 2000;
        Check(Next(facts, memory, 0).act == Act::Nothing, "KG.1: 2,000 ms left ends by itself");
        facts.cast.msLeft = 2001;
        Check(Next(facts, memory, SEC).act == Act::Interrupt, "KG.1: 2,001 ms left does not");
    }
    // KG.2: a hearthstone runs on as a heal does
    {
        Memory memory;
        Facts facts = Attacked({A(Refusal::None, 5.0f)});
        facts.cast.state = CastState::Preparing;
        facts.cast.wayOut = true;
        facts.cast.msLeft = 10000;
        Decision const hearth = Next(facts, memory, 0);
        Check(hearth.step == Step::None && hearth.act == Act::Nothing && !hearth.row, "KG.2: a hearthstone runs on");
        facts.cast = Cast{};
        Check(Next(facts, memory, SEC).step == Step::Enter, "KG.2: the enter at the first ask after it");
    }
    // CF.286: a heal runs on under a fightable attacker out of combat: nothing until it ends, then the enter; a stuck
    // heal is still stopped (step 1 first); a cast without a heal still is (the block above)
    {
        Memory memory;
        Facts facts = Attacked({A(Refusal::None, 5.0f)});
        facts.cast.state = CastState::Preparing;
        facts.cast.heal = true;
        facts.cast.msLeft = NONCOMBAT_GRACE_MS + 1;
        Decision const just = Next(facts, memory, 0);
        Check(just.step == Step::None && just.act == Act::Nothing && !just.row,
              "CF.286: a heal with more than 2 s left runs on, no row");
        facts.cast.msLeft = 10000;
        Decision const longHeal = Next(facts, memory, SEC);
        Check(longHeal.step == Step::None && longHeal.act == Act::Nothing && !longHeal.row,
              "CF.286: a heal with 10 s left runs on, no row");
        facts.cast.state = CastState::None;
        facts.cast.heal = false;
        facts.cast.msLeft = 0;
        Check(Next(facts, memory, 2 * SEC).step == Step::Enter, "CF.286: the enter at the first ask after the heal");
    }
    {
        Memory memory;
        Facts facts = Attacked({A(Refusal::None, 5.0f)});
        facts.cast.state = CastState::Preparing;
        facts.cast.heal = true;
        facts.cast.msLeft = 0;
        Check(Next(facts, memory, 0).act == Act::Nothing, "CF.286: a stuck heal's first ask");
        Decision const d = Next(facts, memory, STUCK_CAST_MS);
        Check(d.step == Step::StuckCast && d.act == Act::Interrupt && d.row,
              "CF.286: a stuck heal is still interrupted at 1 s (step 1 before the heal)");
    }

    // I10 (CF.101, KD.1): an attacker whose reach mark names the bot: never entered, left at 5 s and not before, in or
    // out of the engine, also as the measured victim that lost health a moment before its mark
    for (int engine = 0; engine < 2; ++engine)
    {
        Memory memory;
        Facts facts = Attacked({A(Refusal::Unreachable, 5.0f)});
        facts.engineInCombat = engine != 0;
        facts.victim = facts.victimCreature = facts.victimMarked = engine != 0;
        bool acted = false;
        for (std::uint64_t now = 0; now < UNFIGHTABLE_MS; now += SEC)
        {
            facts.victimStillMs = static_cast<std::uint32_t>(now);
            Decision const d = Next(facts, memory, now);
            acted = acted || d.step != Step::NoneFightable || d.act != Act::Nothing || d.leave || d.row;
        }
        Check(!acted, "I10: neither entered nor left before 5 s, engine " + std::to_string(engine));
        facts.victimStillMs = UNFIGHTABLE_MS;
        Decision const leave = Next(facts, memory, UNFIGHTABLE_MS);
        Check(leave.leave && leave.row && leave.act == Act::Leave && leave.refusal == Refusal::Unreachable,
              "I10: left at 5 s, engine " + std::to_string(engine));
    }

    // KD.1: the core's clock ends an unreachable attacker's reference 5 s after the last act, and it attacks again at
    // once: a gap without attackers shorter than UNFIGHTABLE_GAP_MS keeps T, one that long or a fightable one ends it
    {
        Facts const attacked = Attacked({A(Refusal::Unreachable, 5.0f)});
        Memory kept;
        Next(attacked, kept, 0);
        Next(attacked, kept, SEC);
        Next(Facts{}, kept, SEC + 100);
        Seen const leave = FirstAct(attacked, kept, 2 * SEC, 20 * SEC, Act::Leave);
        Check(leave.any && leave.atMs == UNFIGHTABLE_MS && leave.decision.row, "gap: a short one keeps T");
        Memory memory;
        Next(attacked, memory, 0);
        Next(Facts{}, memory, SEC);
        Check(!Next(attacked, memory, UNFIGHTABLE_GAP_MS).leave && memory.unfightableSinceMs == UNFIGHTABLE_GAP_MS,
              "gap: a long one restarts T");
        Memory freed;
        Next(attacked, freed, 0);
        Facts fight = Attacked({A(Refusal::None, 5.0f)});
        fight.engineInCombat = true;
        Next(fight, freed, 100);
        Next(attacked, freed, 200);
        Check(freed.unfightableSinceMs == 200, "gap: a fightable attacker restarts T");
        // The ask that interrupts a stuck cast returns before step 5: with asks 1 s apart it is no gap
        Memory stuck;
        Facts cast = attacked;
        cast.cast.state = CastState::Preparing;
        for (std::uint64_t now = 0; now <= STUCK_CAST_MS; now += SEC)
            Next(cast, stuck, now);
        Next(attacked, stuck, STUCK_CAST_MS + SEC);
        Check(stuck.unfightableSinceMs == 0, "gap: a stuck cast's interrupt keeps T");
    }

    // noretreat: the leave's row only
    {
        Memory memory;
        Facts facts = Attacked({A(Refusal::Friendly, 5.0f)});
        facts.noRetreat = true;
        bool took = false;
        bool rowed = false;
        for (std::uint64_t now = 0; now < 30 * SEC; now += SEC)
        {
            Decision const d = Next(facts, memory, now);
            took = took || d.act == Act::Leave;
            rowed = rowed || (d.leave && d.row);
        }
        Check(!took && rowed, "noretreat: the row only");
    }

    // A hold restarts T: a bot held past 60 s, then free, waits its 60 s again
    {
        Memory memory;
        Facts facts = Attacked({A(Refusal::Cc, 5.0f)});
        Next(facts, memory, 0);
        facts.held = Held::Order;
        Next(facts, memory, 50 * SEC);
        facts.held = Held::None;
        Decision const d = Next(facts, memory, 70 * SEC);
        Check(!d.leave && d.row && d.valueMs == 0, "a hold restarts T");
        Seen const leave = FirstAct(facts, memory, 71 * SEC, 200 * SEC, Act::Leave);
        Check(leave.any && leave.atMs == 70 * SEC + PASSING_MS, "a hold restarts T: the leave 60 s after it");
    }

    // A lasting refusal that comes after T + 5 s: the leave at once
    {
        Memory memory;
        Facts facts = Attacked({A(Refusal::Cc, 5.0f)});
        Check(!FirstAct(facts, memory, 0, 20 * SEC, Act::Leave).any, "a passing refusal is waited out");
        facts.attackers[0].refusal = Refusal::Tapped;
        Decision const d = Next(facts, memory, 21 * SEC);
        Check(d.act == Act::Leave && d.refusal == Refusal::Tapped, "a lasting refusal past T + 5 s: leave at once");
    }
}

// The search's world: what the rule's inputs are made of, and how the world answers its acts
enum class Kind : std::uint8_t
{
    Fightable,
    Passing,
    Lasting,
    Hidden,  // behind a corner beside the bot (BA9): the step up brings it into sight, never where the world stalls
    Dropped
};
constexpr int START_KINDS = static_cast<int>(Kind::Dropped);  // a drop alone makes the last
enum class VictimKind : std::uint8_t
{
    None,
    Falling,  // its health falls every VICTIM_FALL_MS
    Still
};
enum class CastKind : std::uint8_t
{
    None,
    LongCast,
    ShortCast,
    Stuck,
    LongChannel,
    HealCast,    // a cast with a heal effect (CF.286)
    HearthCast,  // a way out (KG.2)
    HoldChannel
};
enum class LeaveKind : std::uint8_t
{
    Walks,     // the flight starts a walk: the bot is leaving
    NoWalk,    // refused or cornered at once
    NoRetreat  // noretreat
};

constexpr std::uint64_t VICTIM_FALL_MS = 10000;
constexpr std::uint64_t LONG_CAST_MS = 5000;
constexpr std::uint64_t SHORT_CAST_MS = 1000;
constexpr std::uint64_t LONG_CHANNEL_MS = 8000;
constexpr std::uint64_t HOLD_CHANNEL_LEFT_MS = 30000;
constexpr std::uint64_t RUN_MS = 140000;  // past every bound and chain of bounds after the last change
constexpr int MAX_ATTACKERS = 3;
constexpr std::array<Refusal, 4> PASSING_CODES = {Refusal::Cc, Refusal::Immune, Refusal::Untargetable, Refusal::Unseen};
constexpr std::array<Refusal, 3> LASTING_CODES = {Refusal::Unreachable, Refusal::LineOfSight, Refusal::InvalidAttack};
constexpr std::array<float, MAX_ATTACKERS> DISTANCES = {6.0f, 3.0f, 9.0f};

struct World
{
    std::array<Kind, MAX_ATTACKERS> kinds = {};
    int count = 0;
    bool engine = false;
    Held held = Held::None;
    bool instanced = false;
    CastKind cast = CastKind::None;
    std::uint64_t castEndMs = 0;
    VictimKind victim = VictimKind::None;
    int victimAttacker = -1;
    std::uint64_t victimFallMs = 0;
    bool flag = false;
    LeaveKind leave = LeaveKind::Walks;
    bool stalls = false;  // a victim the bot enters loses no health
};

std::string Describe(World const& w)
{
    static char const* const kindWords[] = {"F", "P", "L", "H", "D"};
    static char const* const victimWords[] = {"none", "falling", "still"};
    static char const* const castWords[] = {"none",    "long", "short",  "stuck",
                                            "channel", "heal", "hearth", "hold-channel"};
    static char const* const leaveWords[] = {"walks", "nowalk", "noretreat"};
    std::string attackers;
    for (int i = 0; i < w.count; ++i)
        attackers += kindWords[static_cast<int>(w.kinds[i])];
    return "[attackers " + (attackers.empty() ? std::string("-") : attackers) + " engine " + std::to_string(w.engine) +
           " held " + Word(w.held) + " inst " + std::to_string(w.instanced) + " cast " +
           castWords[static_cast<int>(w.cast)] + " victim " + victimWords[static_cast<int>(w.victim)] + " flag " +
           std::to_string(w.flag) + " leave " + leaveWords[static_cast<int>(w.leave)] + " stalls " +
           std::to_string(w.stalls) + "]";
}

bool AnyKind(World const& w, Kind kind)
{
    for (int i = 0; i < w.count; ++i)
        if (w.kinds[i] == kind)
            return true;
    return false;
}

void StartCast(World& w, CastKind cast, std::uint64_t now)
{
    w.cast = cast;
    w.castEndMs =
        now + (cast == CastKind::LongCast || cast == CastKind::HealCast || cast == CastKind::HearthCast ? LONG_CAST_MS
               : cast == CastKind::ShortCast                                                            ? SHORT_CAST_MS
               : cast == CastKind::LongChannel ? LONG_CHANNEL_MS
                                               : 0);
}

void RemoveAttacker(World& w, int index)
{
    for (int i = index; i + 1 < w.count; ++i)
        w.kinds[i] = w.kinds[i + 1];
    --w.count;
    if (w.victimAttacker == index)
        w.victimAttacker = -1;
    else if (w.victimAttacker > index)
        --w.victimAttacker;
}

// The world's own course before an ask: casts end, the engine picks a victim or leaves, the flag follows the fight
void Settle(World& w, std::uint64_t now)
{
    bool const timed = w.cast == CastKind::LongCast || w.cast == CastKind::ShortCast ||
                       w.cast == CastKind::LongChannel || w.cast == CastKind::HealCast ||
                       w.cast == CastKind::HearthCast;
    if (timed && now >= w.castEndMs)
        w.cast = CastKind::None;
    if (w.engine && w.victim == VictimKind::None)
    {
        int pick = -1;
        for (int i = 0; i < w.count; ++i)
            if (w.kinds[i] == Kind::Fightable && (pick < 0 || DISTANCES[i] < DISTANCES[pick]))
                pick = i;
        if (pick >= 0)
        {
            w.victim = w.stalls ? VictimKind::Still : VictimKind::Falling;
            w.victimAttacker = pick;
            w.victimFallMs = now;
        }
        else
            w.engine = false;
    }
    if (w.victim == VictimKind::Falling)
        while (now - w.victimFallMs >= VICTIM_FALL_MS)
            w.victimFallMs += VICTIM_FALL_MS;
    if (w.count > 0 || w.engine)
        w.flag = true;
}

// The victim carries the reach mark: it is an attacker refused as unreachable
bool MarkedVictim(World const& w)
{
    return w.victim != VictimKind::None && w.victimAttacker >= 0 && w.kinds[w.victimAttacker] == Kind::Lasting &&
           LASTING_CODES[w.victimAttacker % LASTING_CODES.size()] == Refusal::Unreachable;
}

// The bot steps up to its victim: hidden, no blow fallen
bool HiddenVictim(World const& w)
{
    return w.victim == VictimKind::Still && w.victimAttacker >= 0 && w.kinds[w.victimAttacker] == Kind::Hidden;
}

void Fill(World const& w, std::uint64_t now, Facts& facts)
{
    facts.attackers.clear();
    for (int i = 0; i < w.count; ++i)
    {
        Refusal refusal = Refusal::None;
        switch (w.kinds[i])
        {
            case Kind::Passing:
                refusal = PASSING_CODES[i % PASSING_CODES.size()];
                break;
            case Kind::Lasting:
                refusal = LASTING_CODES[i % LASTING_CODES.size()];
                break;
            case Kind::Hidden:
                refusal = Refusal::LineOfSight;
                break;
            case Kind::Dropped:
                refusal = Refusal::Dropped;
                break;
            default:
                break;
        }
        facts.attackers.push_back(w.kinds[i] == Kind::Hidden ? Striker(refusal, DISTANCES[i])
                                                             : A(refusal, DISTANCES[i]));
        facts.attackers[i].measured = w.victim != VictimKind::None && w.victimAttacker == i;
    }
    facts.engineInCombat = w.engine;
    facts.flag = w.flag;
    facts.held = w.held;
    facts.instanced = w.instanced;
    facts.noRetreat = w.leave == LeaveKind::NoRetreat;
    facts.cast = Cast{};
    switch (w.cast)
    {
        case CastKind::LongCast:
        case CastKind::ShortCast:
            facts.cast.state = CastState::Preparing;
            facts.cast.msLeft = static_cast<std::uint32_t>(w.castEndMs - now);
            break;
        case CastKind::Stuck:
            facts.cast.state = CastState::Preparing;
            break;
        case CastKind::HealCast:
            facts.cast.state = CastState::Preparing;
            facts.cast.heal = true;
            facts.cast.msLeft = static_cast<std::uint32_t>(w.castEndMs - now);
            break;
        case CastKind::HearthCast:
            facts.cast.state = CastState::Preparing;
            facts.cast.wayOut = true;
            facts.cast.msLeft = static_cast<std::uint32_t>(w.castEndMs - now);
            break;
        case CastKind::LongChannel:
            facts.cast.state = CastState::Running;
            facts.cast.msLeft = static_cast<std::uint32_t>(w.castEndMs - now);
            break;
        case CastKind::HoldChannel:
            facts.cast.state = CastState::Running;
            facts.cast.hold = true;
            facts.cast.msLeft = static_cast<std::uint32_t>(HOLD_CHANNEL_LEFT_MS);
            break;
        default:
            break;
    }
    facts.victim = w.victim != VictimKind::None;
    facts.victimCreature = facts.victim;
    facts.victimFell = w.victim == VictimKind::Falling;
    facts.victimMarked = MarkedVictim(w);
    facts.victimStillMs = facts.victim ? static_cast<std::uint32_t>(now - w.victimFallMs) : 0;
}

void Answer(World& w, Decision const& d, std::uint64_t now)
{
    auto const enter = [&]
    {
        w.engine = true;
        w.victim = w.stalls ? VictimKind::Still : VictimKind::Falling;
        w.victimAttacker = d.unit;
        w.victimFallMs = now;
    };
    switch (d.act)
    {
        case Act::Interrupt:
            w.cast = CastKind::None;
            if (d.enter)
                enter();
            // The peaceful engine starts its cast again while the bot is still out of combat
            else if (d.step == Step::NonCombatCast && !w.engine && w.held == Held::None && !w.instanced)
                StartCast(w, CastKind::LongCast, now);
            break;
        case Act::Enter:
            enter();
            break;
        case Act::StepUp:
            enter();
            w.victim = VictimKind::Still;
            if (!w.stalls)
            {
                w.kinds[d.unit] = Kind::Fightable;
                w.victim = VictimKind::Falling;
            }
            break;
        case Act::Leave:
            if (w.leave == LeaveKind::Walks)
                w.held = Held::Leaving;
            break;
        case Act::Drop:
            if (w.victimAttacker >= 0)
                w.kinds[w.victimAttacker] = Kind::Dropped;
            w.victim = VictimKind::None;
            w.victimAttacker = -1;
            break;
        default:
            break;
    }
}

// The monitors: each ask against the invariants, from the harness's own clocks
struct Watch
{
    bool inT = false;
    std::uint64_t tMs = 0;
    std::uint64_t tSeenMs = 0;
    bool waitRow = false;
    bool leaveRow = false;
    bool stepRow = false;
    bool took = false;
    std::uint64_t lastTakeMs = 0;
    bool broken = false;  // a cast broken and no fight entered since
    bool stuckSeen = false;
    std::uint64_t stuckSinceMs = 0;
    Held prevHeld = Held::None;
    bool prevHeldFlag = false;
    std::string failure;
};

void Expect(Watch& watch, bool ok, char const* what)
{
    if (!ok && watch.failure.empty())
        watch.failure = what;
}

void Monitor(World const& w, Facts const& facts, Decision const& d, std::uint64_t now, Watch& watch)
{
    bool const fightable = AnyKind(w, Kind::Fightable);
    bool const unfightable = w.count > 0 && !fightable;
    bool const lasting = AnyKind(w, Kind::Lasting) || AnyKind(w, Kind::Dropped);

    if (d.act == Act::Enter || d.enter)
        Expect(watch,
               d.unit >= 0 && d.unit < w.count && w.kinds[d.unit] == Kind::Fightable &&
                   facts.attackers[d.unit].refusal == Refusal::None,
               "I5: entered a unit refused or dropped");

    // I7: a stuck cast is interrupted at the first ask 1 s after it was first seen
    if (w.cast != CastKind::Stuck)
        watch.stuckSeen = false;
    else if (!watch.stuckSeen)
    {
        watch.stuckSeen = true;
        watch.stuckSinceMs = now;
    }
    if (watch.stuckSeen && now - watch.stuckSinceMs >= STUCK_CAST_MS)
    {
        Expect(watch, d.step == Step::StuckCast && d.act == Act::Interrupt, "I7: a stuck cast outlasted 1 s");
        watch.stuckSeen = false;
        if (unfightable && now - watch.tSeenMs < UNFIGHTABLE_GAP_MS)
            watch.tSeenMs = now;
        return;
    }
    Expect(watch, d.step != Step::StuckCast, "I7: a cast interrupted as stuck before its second");

    if (d.act == Act::Enter)
        watch.broken = false;

    // I7: a non-combat cast with a fightable attacker ends within 2 s or by itself; a heal or a way out runs on
    // (CF.286, KG.2). KG.3: the break enters the fight unless held or in an instance, so none is broken twice
    bool const ownCast = w.cast != CastKind::None && w.cast != CastKind::HoldChannel;
    bool const runsOn = w.cast == CastKind::HealCast || w.cast == CastKind::HearthCast;
    if (ownCast && !runsOn && !w.engine && fightable && facts.cast.msLeft > NONCOMBAT_GRACE_MS)
    {
        Expect(watch, d.step == Step::NonCombatCast && d.act == Act::Interrupt,
               "I7: an attacked bot's non-combat cast was not interrupted");
        bool const free = w.held == Held::None && !w.instanced;
        if (free)
        {
            Expect(watch, !watch.broken, "KG.3: a cast broken twice without an enter between");
            watch.broken = !d.enter;
        }
        Expect(watch, d.enter == free, "KG.3: the break enters the fight, not while held or in an instance");
        return;
    }
    Expect(watch, d.step != Step::NonCombatCast, "I7: a cast interrupted that was not to be");

    // I12: one with 2 s or less left, a heal or a way out ends by itself: nothing until then, the enter at the first
    // ask after (I1)
    if (ownCast && !w.engine && fightable && (runsOn || facts.cast.msLeft > 0))
    {
        Expect(watch, d.step == Step::None && d.act == Act::Nothing && !d.row,
               "I12: decided under a non-combat cast with 2 s or less left");
        return;
    }

    // I8: while held only steps 1 and 2 act; the row when a hold begins and at each combat edge under it
    if (w.held != Held::None)
    {
        Expect(watch, d.step == Step::Held && d.act == Act::Nothing && d.held == w.held, "I8: held but acted");
        Expect(watch, d.row == (w.held != watch.prevHeld || w.flag != watch.prevHeldFlag),
               "I8: the held row not at the hold's beginning or a combat edge");
        watch.prevHeld = w.held;
        watch.prevHeldFlag = w.flag;
        watch.inT = false;
        return;
    }
    watch.prevHeld = Held::None;
    if (w.instanced)
    {
        // Here the combat engine always runs under the flag (Settle), so DN11's drop has no place either
        Expect(watch, d.act == Act::Nothing && d.step == Step::None, "I8: acted on an instanced map");
        watch.inT = false;
        return;
    }

    // I1: a fightable attacker, nothing held, open world: the combat engine by the next ask
    if (fightable && !w.engine)
    {
        int nearest = -1;
        for (int i = 0; i < w.count; ++i)
            if (w.kinds[i] == Kind::Fightable && (nearest < 0 || DISTANCES[i] < DISTANCES[nearest]))
                nearest = i;
        Expect(watch, d.act == Act::Enter && d.unit == nearest && d.row, "I1: a fightable attacker not entered");
        watch.inT = false;
        return;
    }
    if (fightable || now - watch.tSeenMs >= UNFIGHTABLE_GAP_MS)
        watch.inT = false;

    // I2, I9 and the R1 answer: a wait while every refusal is passing, else a leave, from T + 5 s with a lasting
    // refusal and T + 60 s whatever, taken only without a fight in progress
    if (unfightable)
    {
        if (!watch.inT)
        {
            watch.inT = true;
            watch.tMs = now;
            watch.waitRow = false;
            watch.leaveRow = false;
            watch.stepRow = false;
            watch.took = false;
        }
        watch.tSeenMs = now;
        std::uint64_t const sinceT = now - watch.tMs;
        bool const fight = w.engine && w.victim != VictimKind::None && !MarkedVictim(w) && !HiddenVictim(w) &&
                           now - w.victimFallMs < VICTIM_MS;
        bool const due = (sinceT >= PASSING_MS || (lasting && sinceT >= UNFIGHTABLE_MS)) && !fight;
        Expect(watch, d.step == Step::NoneFightable, "I2: attackers, none fightable, not step 5");
        if (due)
        {
            Expect(watch, d.leave, "I2: no leave past its bound");
            Expect(watch, d.row == !watch.leaveRow, "I2: the leave row not once");
            watch.leaveRow = true;
            bool const take =
                w.leave != LeaveKind::NoRetreat && (!watch.took || now - watch.lastTakeMs >= TAKE_RETRY_MS);
            Expect(watch, (d.act == Act::Leave) == take, "I2: the take not at its time (once, then every 10 s)");
            if (take)
            {
                watch.took = true;
                watch.lastTakeMs = now;
            }
            Attacker const& named = facts.attackers[d.unit];
            Expect(watch, lasting ? IsLasting(named) : IsPassing(named), "I2: the leave's reason");
            return;
        }
        // BA9: a hidden one beside the bot is attacked while every refusal passes, unless the bot holds it already
        bool const holdsHidden = w.engine && w.victim != VictimKind::None && w.victimAttacker >= 0 &&
                                 w.kinds[w.victimAttacker] == Kind::Hidden;
        if (AnyKind(w, Kind::Hidden) && !lasting && !fight && !holdsHidden && w.cast == CastKind::None)
        {
            Expect(watch, d.act == Act::StepUp && w.kinds[d.unit] == Kind::Hidden, "BA9: a hidden one not attacked");
            Expect(watch, d.row == !watch.stepRow, "BA9: the step-up row not once");
            watch.stepRow = true;
            return;
        }
        Expect(watch, !d.leave && d.act == Act::Nothing, "I9: left before its bound or in a fight in progress");
        if (!lasting)
        {
            Expect(watch, d.row == !watch.waitRow && IsPassing(facts.attackers[d.unit]), "I2: the wait row not once");
            watch.waitRow = true;
        }
        else
            Expect(watch, !d.row, "I2: a row while a lasting refusal is not yet due");
        return;
    }

    // I3 and I4: an open-world victim without progress 30 s is dropped; a falling one never
    if (w.victim != VictimKind::None && now - w.victimFallMs >= VICTIM_MS)
    {
        Expect(watch, d.step == Step::Drop && d.act == Act::Drop, "I3: a victim without progress not dropped");
        return;
    }
    Expect(watch, d.act != Act::Drop, "I4: a fight in progress dropped");
    Expect(watch, d.step == Step::None, "a step acted where none applies");
}

// No state without an exit: after the run the world rests in a fight, a written hold, a written leave or peace
bool Rests(World const& w, Watch const& watch)
{
    if (w.cast != CastKind::None && w.cast != CastKind::HoldChannel)
        return false;
    if (w.held != Held::None || w.instanced)
        return true;
    bool const fightable = AnyKind(w, Kind::Fightable);
    if (fightable && !w.engine)
        return false;
    if (w.victim == VictimKind::Still)
        return w.count > 0 && !fightable && watch.leaveRow;
    if (w.count > 0 && !fightable)
        return watch.leaveRow || (w.engine && w.victim == VictimKind::Falling);
    if (w.engine)
        return w.victim == VictimKind::Falling;
    // The flag without a fight is the core's clock's to end (CFM20), not the rule's
    return true;
}

struct Run
{
    World world;
    Memory memory;
    Watch watch;
    Facts facts;
};

void AskOnce(Run& run, std::uint64_t now)
{
    Settle(run.world, now);
    Fill(run.world, now, run.facts);
    Decision const d = Next(run.facts, run.memory, now);
    Monitor(run.world, run.facts, d, now, run.watch);
    Answer(run.world, d, now);
}

// Asks at cadence from fromMs while below toMs; returns the time of the next ask
std::uint64_t Advance(Run& run, std::uint64_t fromMs, std::uint64_t toMs, std::uint64_t cadence)
{
    std::uint64_t now = fromMs;
    for (; now < toMs && run.watch.failure.empty(); now += cadence)
        AskOnce(run, now);
    return now;
}

// Every start state: attackers up to maxAttackers, each a kind; held and the hold's channel go together
template <typename Visit>
void ForEachState(int maxAttackers, Visit visit)
{
    std::vector<std::vector<Kind>> sets = {{}};
    for (int size = 1; size <= maxAttackers; ++size)
    {
        std::vector<int> pick(size, 0);
        while (true)
        {
            std::vector<Kind> set;
            for (int k : pick)
                set.push_back(static_cast<Kind>(k));
            sets.push_back(set);
            int i = size - 1;
            while (i >= 0 && pick[i] == START_KINDS - 1)
                --i;
            if (i < 0)
                break;
            ++pick[i];
            for (int j = i + 1; j < size; ++j)
                pick[j] = pick[i];
        }
    }
    for (auto const& set : sets)
        for (int engine = 0; engine < 2; ++engine)
            for (Held held : {Held::None, Held::Leaving, Held::Channel})
                for (int instanced = 0; instanced < 2; ++instanced)
                    for (int cast = 0; cast <= static_cast<int>(CastKind::HoldChannel); ++cast)
                    {
                        if ((held == Held::Channel) != (static_cast<CastKind>(cast) == CastKind::HoldChannel))
                            continue;
                        for (int victim = 0; victim < 3; ++victim)
                            for (int flag = 0; flag < 2; ++flag)
                                for (int leave = 0; leave < 3; ++leave)
                                    for (int stalls = 0; stalls < 2; ++stalls)
                                    {
                                        World w;
                                        w.count = static_cast<int>(set.size());
                                        for (int i = 0; i < w.count; ++i)
                                            w.kinds[i] = set[i];
                                        w.engine = engine != 0;
                                        w.held = held;
                                        w.instanced = instanced != 0;
                                        StartCast(w, static_cast<CastKind>(cast), 0);
                                        w.victim = static_cast<VictimKind>(victim);
                                        w.flag = flag != 0;
                                        w.leave = static_cast<LeaveKind>(leave);
                                        w.stalls = stalls != 0;
                                        visit(w);
                                    }
                    }
}

// Every one-step change of a world: one attacker's kind, one more or one fewer attacker, or one other input
template <typename Visit>
void ForEachChange(World const& w, std::uint64_t now, Visit visit)
{
    for (int i = 0; i < w.count; ++i)
    {
        for (int k = 0; k < START_KINDS; ++k)
            if (static_cast<Kind>(k) != w.kinds[i])
            {
                World c = w;
                c.kinds[i] = static_cast<Kind>(k);
                visit(c, "attacker kind");
            }
        World c = w;
        RemoveAttacker(c, i);
        visit(c, "attacker gone");
    }
    if (w.count < MAX_ATTACKERS)
        for (int k = 0; k < START_KINDS; ++k)
        {
            World c = w;
            c.kinds[c.count++] = static_cast<Kind>(k);
            visit(c, "attacker added");
        }
    {
        World c = w;
        c.engine = !c.engine;
        visit(c, "engine");
    }
    for (Held held : {Held::None, Held::Leaving, Held::Order, Held::Carried, Held::Channel})
        if (held != w.held)
        {
            World c = w;
            c.held = held;
            if (held == Held::Channel)
                StartCast(c, CastKind::HoldChannel, now);
            else if (c.cast == CastKind::HoldChannel)
                c.cast = CastKind::None;
            visit(c, "held");
        }
    {
        World c = w;
        c.instanced = !c.instanced;
        visit(c, "instanced");
    }
    for (int cast = 0; cast < static_cast<int>(CastKind::HoldChannel); ++cast)
        if (static_cast<CastKind>(cast) != w.cast && w.held != Held::Channel)
        {
            World c = w;
            StartCast(c, static_cast<CastKind>(cast), now);
            visit(c, "cast");
        }
    for (int victim = 0; victim < 3; ++victim)
        if (static_cast<VictimKind>(victim) != w.victim)
        {
            World c = w;
            c.victim = static_cast<VictimKind>(victim);
            if (c.victim == VictimKind::None)
            {
                // the victim died: an attacker that was it is gone
                if (w.victimAttacker >= 0)
                    RemoveAttacker(c, w.victimAttacker);
                c.victimAttacker = -1;
            }
            else if (w.victim == VictimKind::None)
                c.victimFallMs = now;
            visit(c, "victim");
        }
    {
        World c = w;
        c.flag = !c.flag;
        visit(c, "flag");
    }
    for (int leave = 0; leave < 3; ++leave)
        if (static_cast<LeaveKind>(leave) != w.leave)
        {
            World c = w;
            c.leave = static_cast<LeaveKind>(leave);
            visit(c, "leave");
        }
    {
        World c = w;
        c.stalls = !c.stalls;
        visit(c, "stalls");
    }
}

void Search()
{
    // Held still: every combination, its rule's answers monitored, and its rest at the end
    std::uint64_t index = 0;
    std::uint64_t stillRuns = 0;
    ForEachState(MAX_ATTACKERS,
                 [&](World const& start)
                 {
                     std::uint64_t const cadence = (index++ % 2) ? 1000 : 400;
                     Run run;
                     run.world = start;
                     Advance(run, 0, RUN_MS, cadence);
                     ++stillRuns;
                     bool const ok = run.watch.failure.empty() && Rests(run.world, run.watch);
                     Check(ok, "search, held still " + Describe(start) + ": " +
                                   (run.watch.failure.empty() ? "no exit by its bound, ends " + Describe(run.world)
                                                              : run.watch.failure));
                 });

    // Every one-step change, at a time that varies with the state (before, between and past the bounds)
    constexpr std::array<std::uint64_t, 6> CHANGE_AT = {0, 2000, 6000, 31000, 45000, 61000};
    std::uint64_t changeRuns = 0;
    index = 0;
    ForEachState(2,
                 [&](World const& start)
                 {
                     std::uint64_t const cadence = (index % 3) ? 1000 : 700;
                     std::uint64_t const at = CHANGE_AT[index++ % CHANGE_AT.size()];
                     Run prefix;
                     prefix.world = start;
                     std::uint64_t const next = Advance(prefix, 0, at, cadence);
                     if (!prefix.watch.failure.empty())
                     {
                         Check(false, "search, before a change " + Describe(start) + ": " + prefix.watch.failure);
                         return;
                     }
                     ForEachChange(prefix.world, next,
                                   [&](World const& changed, char const* what)
                                   {
                                       Run run = prefix;
                                       run.world = changed;
                                       Advance(run, next, next + RUN_MS, cadence);
                                       ++changeRuns;
                                       bool const ok = run.watch.failure.empty() && Rests(run.world, run.watch);
                                       Check(ok, "search, change " + std::string(what) + " at " + std::to_string(next) +
                                                     " ms from " + Describe(start) + " to " + Describe(changed) + ": " +
                                                     (run.watch.failure.empty()
                                                          ? "no exit by its bound, ends " + Describe(run.world)
                                                          : run.watch.failure));
                                   });
                 });
    std::cout << "search: " << stillRuns << " held-still runs, " << changeRuns << " one-step changes\n";
}

// I11 (CF.101): one attacker whose reach mark comes and goes in windows of 1 to 4 s (the chase's cast pauses clear
// it), with or without the core's victim through a marked window, its health never falling. The measured unit follows
// Measured; its still time as the ask keeps it (PlayerbotAIEngineRules.cpp: a new unit restarts it, none clears it).
// Dropped within 30 s and a window of its pick, left within 5 s of the drop; each bound with the harness's lag of two
// asks (the measure starts the ask after the pick, the act comes at an ask)
constexpr std::uint64_t MAX_WINDOW_MS = 4000;

std::string Alternate(std::vector<std::uint64_t> const& windows, bool startsMarked, bool victimBetween,
                      std::uint64_t cadence)
{
    Memory memory;
    bool marked = startsMarked;
    std::size_t window = 0;
    std::uint64_t windowEndMs = windows[0];
    bool engine = false;
    bool target = false;
    bool victim = false;
    bool dropped = false;
    bool measuring = false;
    bool picked = false;
    std::uint64_t pickMs = 0;
    std::uint64_t stillSinceMs = 0;
    std::uint64_t dropMs = 0;
    for (std::uint64_t now = 0; now <= 2 * PASSING_MS; now += cadence)
    {
        while (now >= windowEndMs)
        {
            marked = !marked;
            windowEndMs += windows[++window % windows.size()];
        }
        // the core gives the bot its victim when the mark is off; it keeps it, or not, through a marked window
        if (!marked && engine && target)
            victim = true;
        if (marked && !victimBetween)
            victim = false;

        Facts facts = Attacked({A(dropped ? Refusal::Dropped : marked ? Refusal::Unreachable : Refusal::None, 5.0f)});
        facts.engineInCombat = engine;
        if (Measured(engine, victim, target) == Measure::None)
            measuring = false;
        else if (!measuring)
        {
            measuring = true;
            stillSinceMs = now;
        }
        facts.victim = measuring;
        facts.victimCreature = measuring;
        facts.victimMarked = measuring && marked;
        facts.victimStillMs = measuring ? static_cast<std::uint32_t>(now - stillSinceMs) : 0;

        Decision const d = Next(facts, memory, now);
        std::string const at = " at " + std::to_string(now) + " ms";
        switch (d.act)
        {
            case Act::Enter:
                if (marked || dropped)
                    return "I10: entered a marked or dropped attacker" + at;
                if (!picked)
                {
                    picked = true;
                    pickMs = now;
                }
                engine = true;
                target = true;
                victim = true;
                break;
            case Act::Drop:
                dropped = true;
                dropMs = now;
                target = false;
                victim = false;
                break;
            case Act::Leave:
                if (!dropped)
                    return "left before the drop" + at;
                if (now > dropMs + UNFIGHTABLE_MS + 2 * cadence)
                    return "left " + std::to_string(now - dropMs) + " ms after the drop" + at;
                return "";
            default:
                break;
        }
        if (picked && !dropped && now > pickMs + VICTIM_MS + MAX_WINDOW_MS + 2 * cadence)
            return "not dropped " + std::to_string(now - pickMs) + " ms after its pick" + at;
        if (dropped && now > dropMs + UNFIGHTABLE_MS + 2 * cadence)
            return "not left " + std::to_string(now - dropMs) + " ms after the drop" + at;
    }
    return "no exit";
}

void Alternation()
{
    std::uint64_t runs = 0;
    auto run =
        [&](std::vector<std::uint64_t> const& windows, bool startsMarked, bool victimBetween, std::uint64_t cadence)
    {
        ++runs;
        std::string const failure = Alternate(windows, startsMarked, victimBetween, cadence);
        std::string windowText;
        for (std::uint64_t w : windows)
            windowText += std::to_string(w) + " ";
        Check(failure.empty(), "I11: windows " + windowText + "marked first " + std::to_string(startsMarked) +
                                   " victim between " + std::to_string(victimBetween) + " cadence " +
                                   std::to_string(cadence) + ": " + failure);
    };
    std::array<std::uint64_t, 3> const cadences = {400, 700, 1000};
    for (std::uint64_t marked = 1000; marked <= MAX_WINDOW_MS; marked += 1000)
        for (std::uint64_t free = 1000; free <= MAX_WINDOW_MS; free += 1000)
            for (int first = 0; first < 2; ++first)
                for (int between = 0; between < 2; ++between)
                    for (std::uint64_t cadence : cadences)
                        run(first ? std::vector<std::uint64_t>{marked, free} : std::vector<std::uint64_t>{free, marked},
                            first != 0, between != 0, cadence);
    std::mt19937 rng(101);
    std::uniform_int_distribution<std::uint64_t> length(1000, MAX_WINDOW_MS);
    for (int i = 0; i < 300; ++i)
    {
        std::vector<std::uint64_t> windows(40);
        for (std::uint64_t& w : windows)
            w = length(rng);
        run(windows, i % 2 != 0, (i / 2) % 2 != 0, cadences[i % cadences.size()]);
    }
    std::cout << "alternation: " << runs << " runs\n";
}
}  // namespace

int main()
{
    Cases();
    TestChosenNotBegun();
    TestAnswersShooter();
    TestStillForAir();
    TestChosenOutOfWay();
    TestChosenInInstance();
    TestNoWay();
    TestRested();
    TestBeside();
    TestShot();
    TestHide();
    TestStaleMark();
    Mutants();
    TestAskNow();
    ControlCases();
    Search();
    Alternation();
    std::cout << "engine-rules selftest: " << (checks - failed) << "/" << checks << " checks passed\n";
    return failed ? 1 : 0;
}
