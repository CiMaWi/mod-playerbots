/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the crowd-control hold (src/Bot/Engine/ControlRules.h, combat-foundation CF14b, CF.139 to
// CF.142): I-CC1 (a hold is due only if every test holds, the mark skipping only the reasons), the fixed order of the
// first failing word over the whole input grid against an independent oracle, the held-by-tank, pack and overlap
// parts, the pick, the spell-level break test, and I-CC2 and I-CC3 (the shared control test: a seen claim of a
// breaking control reads as controlled; no claim, the core's answer). Exit code 1 on a failed check.
#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "ControlRules.h"
#include "HealRules.h"
#include "HoldFirstRules.h"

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

using namespace ControlRules;

// AX7d1: the creature the bot promised to hold first is judged as a marked one while the promise stands
void Promised()
{
    HoldFirstRules::Promise promise{1, 2, 118};
    HoldFirstRules::Facts facts;
    facts.targetStands = facts.heldStands = facts.castable = true;
    auto const word = [&]
    {
        HoldInput in;
        in.marked = HoldFirstRules::Stands(HoldFirstRules::StateOf(promise, facts));
        in.danger = 0.1f;
        in.healthPct = 40.0f;
        in.healthBar = 60.0f;
        in.dr = DrStep::Half;
        return HoldDue(in);
    };
    Check(word() == Word::None, "promised, before the fight, under the bar: due");
    facts.fights = true;
    Check(word() == Word::None, "promised, resisted, under the bar: due again");
    promise.begun = true;
    facts.fights = false;
    Check(word() == Word::Danger, "the promise over: under the bar, not due");
}

// The oracle: the failing tests as a list in the design's order, written apart from HoldDue
Word Oracle(HoldInput const& in)
{
    bool const m = in.marked;
    std::array<std::pair<Word, bool>, 12> tests = {{
        {Word::Target, in.isTarget && !m},
        {Word::Danger, !m && in.danger < 0.4f},
        {Word::Immune, !in.lands},
        {Word::Occupied, in.occupied},
        {Word::Cast, !in.castOk || !in.inRange},
        {Word::Health, !m && in.healthPct <= in.healthBar},
        {Word::Tank, !m && in.heldByTank},
        {Word::Pack, !m && in.inPack},
        {Word::Controlled, in.controlled},
        {Word::Dr, in.dr == DrStep::Quarter || in.dr == DrStep::Immune},
        {Word::Claimed, in.claimed},
        {Word::Dot, in.toolBreaks && in.dot},
    }};
    for (auto const& t : tests)
        if (t.second)
            return t.first;
    return Word::None;
}

// Every check of I-CC1 spelled out for a unit the rule calls due
bool AllHold(HoldInput const& in)
{
    bool reasons = in.marked || (in.healthPct > in.healthBar && !in.heldByTank && !in.inPack);
    bool danger = in.marked || in.danger >= 0.4f;
    bool notTarget = !in.isTarget || in.marked;
    return notTarget && danger && reasons && in.lands && !in.occupied && in.castOk && in.inRange && !in.controlled &&
           in.dr != DrStep::Quarter && in.dr != DrStep::Immune && !in.claimed && !(in.toolBreaks && in.dot);
}

// Every cell of the grid: the twelve bits, the danger, the health and the DR step
template <class Visit>
void EachCell(Visit visit)
{
    for (int bits = 0; bits < (1 << 12); ++bits)
        for (float danger : {0.0f, 0.39f, 0.4f, 0.9f})
            for (float health : {0.0f, 64.0f, 65.0f, 66.0f, 100.0f})
                for (DrStep step : {DrStep::Full, DrStep::Half, DrStep::Quarter, DrStep::Immune})
                {
                    HoldInput in;
                    in.marked = bits & 1;
                    in.isTarget = bits & 2;
                    in.lands = bits & 4;
                    in.castOk = bits & 8;
                    in.heldByTank = bits & 16;
                    in.inPack = bits & 32;
                    in.controlled = bits & 64;
                    in.claimed = bits & 128;
                    in.toolBreaks = bits & 256;
                    in.dot = bits & 512;
                    in.occupied = bits & 1024;
                    in.inRange = bits & 2048;
                    in.danger = danger;
                    in.healthPct = health;
                    in.healthBar = 65.0f;
                    in.dr = step;
                    visit(in);
                }
}

// The oracle's word in every cell for a rule (HoldDue, or a mutant of it)
template <class Due>
bool OracleHolds(Due due)
{
    bool ok = true;
    EachCell([&](HoldInput const& in) { ok = ok && due(in) == Oracle(in); });
    return ok;
}

void Grid()
{
    std::uint64_t cells = 0;
    std::uint64_t due = 0;
    bool dueOk = true;
    bool notDueOk = true;
    EachCell(
        [&](HoldInput const& in)
        {
            ++cells;
            if (HoldDue(in) == Word::None)
            {
                ++due;
                dueOk = dueOk && AllHold(in);
            }
            else
                notDueOk = notDueOk && !AllHold(in);
        });
    bool const oracleOk = OracleHolds(HoldDue);
    Check(cells == 4096u * 4 * 5 * 4, "the grid has every cell");
    Check(oracleOk, "the first failing word is the oracle's in every cell of the grid");
    Check(dueOk, "I-CC1: a unit the rule calls due passes every test");
    Check(notDueOk, "I-CC1: a unit that fails a test is not due");
    Check(due > 0, "some cells are due");
    // CF14c4's mutant: the rule without the occupied line (CF.169 (2)) fails the oracle
    Check(!OracleHolds(
              [](HoldInput const& in)
              {
                  HoldInput without = in;
                  without.occupied = false;
                  return HoldDue(without);
              }),
          "mutant refused: HoldDue without the occupied line");
    Check(!OracleHolds(
              [](HoldInput const& in)
              {
                  HoldInput without = in;
                  without.inRange = true;
                  return HoldDue(without);
              }),
          "mutant refused: HoldDue without the range");
}

HoldInput Free()
{
    HoldInput in;
    in.danger = 0.5f;
    in.healthPct = 100.0f;
    in.healthBar = 65.0f;
    return in;
}

void Order()
{
    HoldInput in = Free();
    Check(HoldDue(in) == Word::None, "a free unit in a dangerous fight is due");
    in.isTarget = true;
    Check(HoldDue(in) == Word::Target, "the bot's target is no candidate");
    in.marked = true;
    Check(HoldDue(in) == Word::None, "the marked target is due");
    in = Free();
    in.danger = 0.39f;
    Check(HoldDue(in) == Word::Danger, "under the bar: the fight's danger");
    in.danger = 0.4f;
    Check(HoldDue(in) == Word::None, "at the bar: due");
    in.danger = 0.0f;
    in.marked = true;
    in.healthPct = 10.0f;
    in.heldByTank = true;
    in.inPack = true;
    Check(HoldDue(in) == Word::None, "the mark skips the danger and every reason");
    in.lands = false;
    Check(HoldDue(in) == Word::Immune, "the mark never skips a check: immune");
    in = Free();
    in.lands = false;
    in.castOk = false;
    Check(HoldDue(in) == Word::Immune, "immune before the cast test");
    in = Free();
    in.marked = true;
    in.inRange = false;
    Check(HoldDue(in) == Word::Cast, "a unit out of the tool's range is not due, the mark's neither");
    Check(!EndsPick(HoldDue(in), false), "out of range the pick goes on to the next unit");
    in = Free();
    in.occupied = true;
    in.castOk = false;
    Check(HoldDue(in) == Word::Occupied, "CF.169 (2): occupied after the land test, before the cast test");
    in.lands = false;
    Check(HoldDue(in) == Word::Immune, "immune before occupied");
    in = Free();
    in.marked = true;
    in.occupied = true;
    Check(HoldDue(in) == Word::Occupied, "the mark never skips occupied");
    Check(std::string(WordName(Word::Occupied)) == "occupied", "the trace word: occupied");
    Check(!Occupied(0, false) && !Occupied(1, true), "no other enemy within the trap's reach: free to lay");
    Check(Occupied(1, false) && Occupied(2, true), "another enemy within reach: occupied");
    in = Free();
    in.healthPct = 65.0f;
    Check(HoldDue(in) == Word::Health, "health at the bar is not above it");
    in.healthPct = 66.0f;
    Check(HoldDue(in) == Word::None, "health above the bar");
    in.healthBar = 70.0f;
    Check(HoldDue(in) == Word::Health, "the bar is the input's: 66 is under 70");
    in.healthBar = 65.0f;
    in.heldByTank = true;
    Check(HoldDue(in) == Word::Tank, "held by a tank");
    in.inPack = true;
    Check(HoldDue(in) == Word::Tank, "tank before pack");
    in.heldByTank = false;
    Check(HoldDue(in) == Word::Pack, "in the pack's middle");
    in = Free();
    in.dr = DrStep::Half;
    Check(HoldDue(in) == Word::None, "half duration passes");
    in.dr = DrStep::Quarter;
    Check(HoldDue(in) == Word::Dr, "a quarter is refused");
    in.dr = DrStep::Immune;
    Check(HoldDue(in) == Word::Dr, "an immune step is refused");
    in = Free();
    in.dot = true;
    Check(HoldDue(in) == Word::None, "a damage over time stops no tool that damage does not break");
    in.toolBreaks = true;
    Check(HoldDue(in) == Word::Dot, "a damage over time stops a tool damage breaks");
    in.claimed = true;
    Check(HoldDue(in) == Word::Claimed, "claimed before dot");
    in.controlled = true;
    Check(HoldDue(in) == Word::Controlled, "controlled before claimed");
    Check(std::string(WordName(Word::Claimed)) == "claimed" && std::string(WordName(Word::Dr)) == "dr" &&
              std::string(WordName(Word::None)).empty() && std::string(WordName(Word::Target)).empty(),
          "the trace's words");
}

void Parts()
{
    Check(HeldByTank(true, true, false, true), "a group tank's victim");
    Check(!HeldByTank(false, true, false, true), "alone never");
    Check(!HeldByTank(true, true, true, true), "the bot itself is not a tank to spare");
    Check(!HeldByTank(true, false, false, true), "a pet is no tank");
    Check(!HeldByTank(true, true, false, false), "a player that is no tank");
    Check(InPackMiddle(3, 4.0f, 5.0f) && InPackMiddle(3, 5.0f, 5.0f), "the pack's middle, edge included");
    Check(!InPackMiddle(2, 1.0f, 5.0f), "two are no pack");
    Check(!InPackMiddle(3, 5.1f, 5.0f), "outside the pack");
    Check(!ControlBlocks(false, 5000, 1500), "no control, none blocks");
    Check(ControlBlocks(true, 5000, 1500), "a control with more time left than the cast blocks");
    Check(!ControlBlocks(true, 1500, 1500), "one that ends as this lands does not block");
    Check(!ControlBlocks(true, 1000, 1500), "one that ends before the cast lands does not block");
    Check(ControlBlocks(true, 1, 0), "an instant tool needs a free unit");
    Check(ControlBlocks(true, 0, 0), "an instant tool needs a free unit, whatever time is left");
    Check(ControlBlocks(true, -1, 1500), "an aura without an end blocks");
}

// The rows of the bot's own control, for the rule and its mutants
template <class Rule>
bool RenewRows(Rule blocks)
{
    return blocks(20000, 20000, 1500, false) && blocks(5501, 20000, 1500, false) && !blocks(5500, 20000, 1500, false) &&
           !blocks(1000, 20000, 1500, false) && blocks(500, 20000, 1500, true) && blocks(500, 20000, 0, false) &&
           blocks(-1, -1, 1500, false) && !blocks(5500, 11000, 1500, false) && blocks(5500, 10999, 1500, false) &&
           blocks(1000, 6000, 1500, false);
}

void Renewal()
{
    Check(RenewRows(OwnControlBlocks), "the own control is due at the cast time and the slack before its end");
    Check(!RenewRows([](std::int32_t left, std::int32_t, std::uint32_t cast, bool)
                     { return ControlBlocks(true, left, cast); }),
          "mutant refused: the own control without the slack");
    Check(!RenewRows([](std::int32_t left, std::int32_t duration, std::uint32_t cast, bool)
                     { return OwnControlBlocks(left, duration, cast, false); }),
          "mutant refused: a player's control renewed early");
    Check(!RenewRows([](std::int32_t left, std::int32_t duration, std::uint32_t cast, bool player)
                     { return OwnControlBlocks(left, duration, cast ? cast : 1, player); }),
          "mutant refused: the slack for an instant tool");
    Check(!RenewRows([](std::int32_t left, std::int32_t, std::uint32_t cast, bool player)
                     { return OwnControlBlocks(left, 60000, cast, player); }),
          "mutant refused: a short hold cast again as soon as it lands");
}

void Picks()
{
    std::vector<Due> due;
    Check(Pick(due, true) == NO_PICK, "no unit due, no pick");
    due = {{false, false, 5.0f}, {false, false, 9.0f}, {false, false, 9.0f}};
    Check(Pick(due, true) == 1, "the farthest from the tanks, the first on a tie");
    Check(Pick(due, false) == 0, "alone the first found");
    due[2].lacksRole = true;
    Check(Pick(due, true) == 2, "a unit lacking a tank or a damage dealer first");
    due[0].lacksRole = true;
    Check(Pick(due, true) == 0, "the first one lacking");
    due[1].marked = true;
    Check(Pick(due, true) == 1 && Pick(due, false) == 1, "the mark first, grouped or alone");

    due = {{false, false, 5.0f}, {false, true, 9.0f}, {false, false, 1.0f, true}};
    Check(Pick(due, true) == 2 && Pick(due, false) == 2, "the own unit before the others, grouped or alone");
    Check(Pick(due, true, true) == 2, "the own control running out: its unit is picked");
    std::vector<Due> const others = {{false, false, 5.0f}, {false, false, 9.0f}};
    Check(Pick(others, true, true) == NO_PICK && Pick(others, false, true) == NO_PICK,
          "the own control running out and its unit refused: no other enemy");
    Check(Pick(others, true) == 1 && Pick(others, false) == 0, "the own control ended: the others are picked again");
    std::vector<Due> const marked = {{false, false, 5.0f}, {true, false, 9.0f}};
    Check(Pick(marked, true, true) == 1, "the mark is an order, whatever the own control does");
    std::vector<Due> without = due;
    without[2].own = false;
    Check(Pick(without, true) != 2 && Pick(without, false) != 2, "mutant refused: Pick without the own unit");
    due[0].marked = true;
    Check(Pick(due, true) == 0 && Pick(due, false) == 0, "the mark before the own unit");
}

ReliefInput Ready()
{
    ReliefInput in;
    in.kind = ReliefKind::Stun;
    in.victimOk = true;
    return in;
}

// The oracle of the relieve order, a list apart from ReliefDue
Word ReliefOracle(ReliefInput const& in)
{
    bool const snare = in.kind == ReliefKind::Snare;
    std::array<std::pair<Word, bool>, 9> tests = {{
        {Word::Target, in.kind == ReliefKind::None || (!in.victimOk && !in.runs)},
        {Word::Health, in.spared},
        {Word::Immune, !in.lands},
        {Word::Cast, !in.castOk || !in.inRange},
        {Word::Still, snare && !in.onItsWay && !in.runs},
        {Word::Controlled, in.controlled || (snare && in.anySnare)},
        {Word::Dr, in.dr == DrStep::Quarter || in.dr == DrStep::Immune},
        {Word::Claimed, in.claimed},
        {Word::Caster, in.kept},
    }};
    for (auto const& t : tests)
        if (t.second)
            return t.first;
    return Word::None;
}

void Relief()
{
    // the tool: a stun, root or slow that damage does not break
    Check(ReliefKindOf(true, false, false, false) == ReliefKind::Stun, "a stun relieves");
    Check(ReliefKindOf(false, true, false, false) == ReliefKind::Snare, "a root relieves as a snare");
    Check(ReliefKindOf(false, false, true, false) == ReliefKind::Snare, "a slow relieves as a snare");
    Check(ReliefKindOf(true, true, true, false) == ReliefKind::Stun, "a tool with a stun relieves anywhere");
    Check(ReliefKindOf(true, true, true, true) == ReliefKind::None, "a control damage breaks relieves nothing");
    Check(ReliefKindOf(false, false, false, false) == ReliefKind::None, "a tool with none of the three");
    // the victim
    Check(ReliefVictim(true, false), "the bot or a group player, no tank");
    Check(!ReliefVictim(true, true), "a tank is no victim to spare");
    Check(!ReliefVictim(false, false), "a pet or a stranger is no victim");
    Check(OnItsWay(true, false), "moving, outside the reach");
    Check(!OnItsWay(true, true) && !OnItsWay(false, false), "at the reach, or standing: not on its way");
    // the order, over the whole grid, against the oracle
    std::uint64_t cells = 0;
    bool oracleOk = true;
    for (int kind = 0; kind < 3; ++kind)
        for (int bits = 0; bits < 2048; ++bits)
            for (DrStep step : {DrStep::Full, DrStep::Half, DrStep::Quarter, DrStep::Immune})
            {
                ReliefInput in;
                in.kind = static_cast<ReliefKind>(kind);
                in.victimOk = bits & 1;
                in.lands = bits & 2;
                in.castOk = bits & 4;
                in.onItsWay = bits & 8;
                in.controlled = bits & 16;
                in.anySnare = bits & 32;
                in.claimed = bits & 64;
                in.kept = bits & 128;
                in.inRange = bits & 256;
                in.spared = bits & 512;
                in.runs = bits & 1024;
                in.dr = step;
                ++cells;
                oracleOk = oracleOk && ReliefDue(in) == ReliefOracle(in);
            }
    Check(cells == 3u * 2048 * 4, "the relieve grid has every cell");
    Check(oracleOk, "the relieve word is the oracle's in every cell");
    ReliefInput in = Ready();
    Check(ReliefDue(in) == Word::None, "a stun at a free attacker standing in reach is due");
    in.onItsWay = false;
    in.kind = ReliefKind::Snare;
    Check(ReliefDue(in) == Word::Still, "a slow or a root at an attacker not on its way");
    in.onItsWay = true;
    Check(ReliefDue(in) == Word::None, "a slow at an attacker on its way");
    in.anySnare = true;
    Check(ReliefDue(in) == Word::Controlled, "a snare on a unit with a snare");
    in.kind = ReliefKind::Stun;
    Check(ReliefDue(in) == Word::None, "a stun over a snare is due");
    in.controlled = true;
    Check(ReliefDue(in) == Word::Controlled, "a stun on a controlled unit");
    // KC32: the cast test passes a unit out of the tool's range
    in = Ready();
    in.inRange = false;
    Check(ReliefDue(in) == Word::Cast, "an attacker out of the tool's range is not due");
    in.controlled = true;
    Check(ReliefDue(in) == Word::Cast, "out of range before controlled");
    Check(!EndsPick(ReliefDue(in), false), "out of range the pick goes on to the next attacker");
    in = Ready();
    in.victimOk = false;
    Check(ReliefDue(in) == Word::Target, "the victim is no candidate: nothing is written");
    in = Ready();
    in.kind = ReliefKind::None;
    Check(ReliefDue(in) == Word::Target, "no relieve tool, no candidate");
    Check(std::string(WordName(Word::Still)) == "still", "the word still");
    // KE2b: a creature that runs has no victim and is on its way
    in = Ready();
    in.victimOk = false;
    in.runs = true;
    Check(ReliefDue(in) == Word::None, "a stun at a runner without a victim is due");
    in.kind = ReliefKind::Snare;
    in.onItsWay = false;
    Check(ReliefDue(in) == Word::None, "a slow at a runner without a victim is due");
    in.controlled = true;
    Check(ReliefDue(in) == Word::Controlled, "a feared runner stays controlled");
    // CF.318: a tool kept for a caster's cast
    in = Ready();
    in.kept = true;
    Check(ReliefDue(in) == Word::Caster, "every relieve test passes and the tool is kept: caster");
    in.claimed = true;
    Check(ReliefDue(in) == Word::Claimed, "a kept tool on a claimed unit: claimed first");
    Check(KeptForCasts(true, true), "an Interrupt row's tool with a caster in reach is kept");
    Check(!KeptForCasts(true, false), "an Interrupt row's tool with no caster in reach relieves");
    Check(!KeptForCasts(false, true) && !KeptForCasts(false, false), "a tool of no Interrupt row is never kept");
    Check(std::string(WordName(Word::Caster)) == "caster", "the word caster");
    // KC.213: who keeps a stun from a healthy victim
    in = Ready();
    in.spared = true;
    Check(ReliefDue(in) == Word::Health, "a spared tool on a healthy victim: health");
    Check(SparesHealthy("kidney shot", false, 20) && SparesHealthy("kidney shot", true, 80),
          "kidney shot spares every healthy victim");
    Check(SparesHealthy("hammer of justice", true, 24) && SparesHealthy("hammer of justice", true, 80),
          "the hammer spares a healthy bot from level 24");
    Check(!SparesHealthy("hammer of justice", true, 23), "below level 24 the hammer is spent as before");
    Check(!SparesHealthy("hammer of justice", false, 60), "a member's attacker is hammered at any health");
    Check(!SparesHealthy("war stomp", true, 60), "another tool spares nobody");
    auto const everyVictim = [](std::string_view tool, std::uint32_t level)
    { return tool == "hammer of justice" && level >= HAMMER_HEALTH_LEVEL; };
    Check(everyVictim("hammer of justice", 60) != SparesHealthy("hammer of justice", false, 60),
          "mutant refused: the hammer spared on every victim");
    Check(EndsPick(Word::Cast, true), "a cooldown ends the pick");
    Check(!EndsPick(Word::Cast, false), "another cast word keeps its row and the pick goes on");
    Check(!EndsPick(Word::Immune, true) && !EndsPick(Word::None, true), "only the cast word ends the pick");
    // the pick: the attacker of a healer first, then the bot's target, then the first found
    std::vector<ReliefCandidate> due;
    Check(ReliefPick(due) == NO_PICK, "no unit due, no pick");
    due = {{false, false}, {false, false}};
    Check(ReliefPick(due) == 0, "the first found");
    due = {{false, false}, {false, true}, {false, true}};
    Check(ReliefPick(due) == 1, "the bot's target, the first of them");
    due = {{false, true}, {true, false}, {true, false}};
    Check(ReliefPick(due) == 1, "a healer's attacker before the target, the first of them");
    due = {{false, true}, {true, false}, {true, true}};
    Check(ReliefPick(due) == 2, "a healer's attacker that is the target first");
    // the long heal and its yield
    Check(IsLongHeal(2000, false) && IsLongHeal(3000, false), "2 s or more is long");
    Check(!IsLongHeal(1999, false) && !IsLongHeal(0, false), "under 2 s is short");
    Check(IsLongHeal(0, true), "a channel is long");
    // CF.270: the patient can wait while its effective tier (HealRules) is Medium or milder; bars 25, 45, 65, 85
    auto const canWait = [](std::uint32_t healthPct, float ttl)
    {
        HealRules::Member member;
        member.guid = 1;
        member.health = healthPct * 10;
        member.maxHealth = 1000;
        member.ttl = ttl;
        return HealRules::CanWait(HealRules::Classify(member, HealRules::Bars{}));
    };
    Check(HealYields(true, true, canWait(50, 60.0f)),
          "a long heal yields to a live relieve while the patient can wait");
    Check(HealYields(true, true, canWait(45, 60.0f)), "a patient at LowHealth is Medium and can wait");
    Check(!HealYields(true, true, canWait(44, 60.0f)), "a patient under LowHealth is healed first");
    Check(!HealYields(true, true, canWait(10, 60.0f)), "a Critical patient is healed first");
    Check(!HealYields(true, true, canWait(50, 5.0f)), "a Medium patient under 6 s to live cannot wait");
    Check(!HealYields(false, true, canWait(50, 60.0f)), "a short heal never yields");
    Check(!HealYields(true, false, canWait(50, 60.0f)), "no live relieve row, no yield");
    // the bot's own stun before its long heal
    Check(OwnStunFirst(24, true, true, true), "a self-heal waits for the stun at the bot's attacker");
    Check(!OwnStunFirst(23, true, true, true), "below level 24 the self-heal goes first");
    Check(!OwnStunFirst(60, false, true, true), "a heal on another waits for no own stun");
    Check(!OwnStunFirst(60, true, false, true), "no stun at the bot, no wait");
    Check(!OwnStunFirst(60, true, true, false), "at critical health the heal goes first");
    Check(HealYields(true, true, false, true), "a long self-heal yields though the bot cannot wait");
    Check(!HealYields(false, true, false, true), "a short heal never yields to the own stun");
    Check(HealYields(true, true, false, true) != HealYields(true, true, false),
          "mutant refused: the yield without the own stun");
    // the time used (CF.187): the classes that heal out of combat (warrior 1, paladin 2, hunter 3, rogue 4, priest 5,
    // death knight 6, shaman 7, mage 8, warlock 9, druid 11)
    bool classesRight = true;
    for (std::uint8_t c = 1; c <= 11; ++c)
        classesRight = classesRight && HealsOutOfCombat(c) == (c == 2 || c == 5 || c == 7 || c == 11);
    Check(classesRight, "paladin, priest, shaman and druid heal out of combat, no other class");
    Check(!HealsOutOfCombat(0) && !HealsOutOfCombat(10), "no class 0 or 10");
    auto const noShaman = [](std::uint8_t c) { return c == 2 || c == 5 || c == 11; };
    Check(noShaman(7) != HealsOutOfCombat(7), "mutant refused: the class list without the shaman");
    std::array<std::uint8_t, 2> const priestGroup = {4, 5};
    std::array<std::uint8_t, 2> const meleeGroup = {1, 4};
    Check(HealerNear(1, priestGroup), "a warrior with a priest in its group has a healer near");
    Check(!HealerNear(1, meleeGroup), "a warrior with a warrior and a rogue has none");
    Check(HealerNear(5, {}), "a lone shadow priest heals itself");
    Check(!HealerNear(1, {}), "a lone warrior has none");
    auto const ownOnly = [](std::uint8_t bot, std::span<std::uint8_t const>) { return HealsOutOfCombat(bot); };
    Check(ownOnly(1, priestGroup) != HealerNear(1, priestGroup), "mutant refused: the bot's own class only");
    Check(UsesTime(84.0f, 85.0f, true, false), "a heal due: the patient under AlmostFull, a healer near");
    Check(!UsesTime(85.0f, 85.0f, true, false), "the patient at AlmostFull needs no heal");
    auto const atBar = [](float pct, float bar, bool healer, bool bandage)
    { return (healer && pct <= bar) || bandage; };
    Check(atBar(85.0f, 85.0f, true, false) != UsesTime(85.0f, 85.0f, true, false),
          "mutant refused: UsesTime at <= the bar");
    Check(!UsesTime(10.0f, 85.0f, false, false), "no healer near, no heal due");
    Check(UsesTime(100.0f, 85.0f, false, true), "a bandage on offer");
    Check(!UsesTime(100.0f, 85.0f, true, false), "nothing to heal");
    Check(UsesTime(70.0f, 85.0f, HealerNear(5, {}), false), "a lone shadow priest at 70 % uses the time");
    auto const tableRead = [](bool hasHealRows, float pct, float topBar) { return hasHealRows && pct < topBar; };
    Check(tableRead(false, 70.0f, 85.0f) != UsesTime(70.0f, 85.0f, HealerNear(5, {}), false),
          "mutant refused: the table read (a shadow priest has no Heal row)");
    Check(NeedsTimeUse(true, false, false, false), "a unit damage breaks, no free enemy, no order: read the bit");
    Check(!NeedsTimeUse(false, false, false, false), "an unbreakable unit needs no read");
    Check(!NeedsTimeUse(true, true, false, false), "a banished unit is refused anyway");
    Check(!NeedsTimeUse(true, false, true, false), "a free enemy exists: the bit is not read");
    Check(!NeedsTimeUse(true, false, false, true), "the order exempts: the bit is not read");
}

void Shared()
{
    std::array<EffectKind, 3> e{};
    Check(!ControlBreaks(e, true, false), "no effect, no control");
    e[1] = {true, AuraKind::Stun};
    Check(ControlBreaks(e, true, false), "a stun damage breaks");
    Check(!ControlBreaks(e, false, false), "a spell damage does not interrupt breaks nothing");
    for (AuraKind k : {AuraKind::Confuse, AuraKind::Fear, AuraKind::Root, AuraKind::Transform})
    {
        e[1] = {true, k};
        Check(ControlBreaks(e, true, false), "a breakable kind");
    }
    e[1] = {true, AuraKind::Other};
    e[2] = {false, AuraKind::Stun};
    Check(!ControlBreaks(e, true, false), "another aura, or an effect that applies none");
    Check(ReadsClaims(false, true) && !ReadsClaims(true, true) && !ReadsClaims(false, false),
          "the claims are read for a grouped bot and a unit without a breaking aura");
    // I-CC2 and I-CC3 over the four inputs
    bool cc2 = true;
    bool cc3 = true;
    for (int bits = 0; bits < 8; ++bits)
    {
        bool aura = bits & 1;
        bool grouped = bits & 2;
        bool claim = bits & 4;
        bool r = ControlledBy(aura, grouped, claim);
        cc2 = cc2 && (!(grouped && claim) || r);
        cc3 = cc3 && (claim || r == aura);
        cc3 = cc3 && (grouped || r == aura);
    }
    Check(cc2, "I-CC2: a grouped bot reads a breaking claim as controlled");
    Check(cc3, "I-CC3: with no claim, or alone, the core's answer");
    Check(!ControlledBy(false, false, true), "alone no claim is read");
}

// KC.74: Hex (51514) transforms and pacifies and silences its unit under the core's damage cap, with no take-damage
// flag. Each mutant is refused by a spell of the client data
void Capped()
{
    using Effects = std::array<EffectKind, 3>;
    Effects const hex = {{{true, AuraKind::Transform}, {true, AuraKind::PacifySilence}, {}}};
    Effects const fear = {{{true, AuraKind::Fear}, {true, AuraKind::Other}, {}}};
    Effects const roots = {{{true, AuraKind::Root}, {true, AuraKind::Other}, {}}};
    Effects const coldStun = {{{true, AuraKind::Stun}, {true, AuraKind::Other}, {}}};
    Effects const disguise = {{{true, AuraKind::Other}, {true, AuraKind::Transform}, {}}};
    Effects const silence = {{{true, AuraKind::PacifySilence}, {}, {}}};

    Check(CappedHold(hex, true) && ControlBreaks(hex, false, true), "a hexed unit is held and damage breaks it");
    Check(!CappedHold(hex, false) && !ControlBreaks(hex, false, false), "without a cap no damage ends it");
    Check(!ControlBreaks(fear, false, true), "a capped fear is no control to spare (CF.141 (2))");
    Check(!ControlBreaks(roots, false, true), "nor are Entangling Roots");
    Check(!ControlBreaks(coldStun, false, true), "nor is a capped stun (Hungering Cold)");
    Check(!ControlBreaks(disguise, false, true), "a capped disguise holds nothing: its unit fights on");
    Check(!ControlBreaks(silence, false, true) && !ControlBreaks(silence, true, false),
          "a pacify-silence alone is none of the core's five kinds");
    Effects notApplied = hex;
    notApplied[1].applies = false;
    Check(!CappedHold(notApplied, true), "both effects have to apply");

    auto const flagOnly = [](Effects const& e, bool flag, bool) { return ControlBreaks(e, flag, false); };
    Check(flagOnly(hex, false, true) != ControlBreaks(hex, false, true), "mutant refused: the take-damage flag alone");
    auto const anyCap = [](Effects const& e, bool flag, bool cap) { return ControlBreaks(e, flag || cap, cap); };
    Check(anyCap(fear, false, true) != ControlBreaks(fear, false, true), "mutant refused: every capped control");
    auto const anyTransform = [](Effects const& e, bool cap)
    { return cap && (e[0].kind == AuraKind::Transform || e[1].kind == AuraKind::Transform); };
    Check(anyTransform(disguise, true) != CappedHold(disguise, true), "mutant refused: every capped transform");
}
}  // namespace

int main()
{
    Promised();
    Grid();
    Order();
    Parts();
    Renewal();
    Picks();
    Relief();
    Shared();
    Capped();
    std::cout << "control-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
