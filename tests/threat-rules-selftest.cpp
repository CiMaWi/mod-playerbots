/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the threat percentage and the hold (src/Ai/Base/Value/ThreatRules.h, combat-foundation CFM15, CF16a):
// the four combinations of tank and bot threat (a tank without threat is never divided by), no tank, a fleeing target
// and the upper bound of the result; the held kinds (CF.229, CF.250: a Proc row by its subject), the lines and their
// switch with reach (CF.230), the tank, the clock, the last tenth, a player, fleeing (CF.231), the notice (CF.232)
// credited from the previous look (CF.241), the held damage cooldowns (CF.243), the look's gap and credit (CF.244) and
// the Shed and Redirect conditions (CF.254, CF.255, the victim's turn CF.263, the opening CF.262) and the invariants
// I-D11 and I-D12 over seeded random sequences with random look gaps. Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/Base/Value /I src/Bot/Engine/Table tests/threat-rules-selftest.cpp

#include <cstdio>
#include <random>

#include "ThreatRules.h"

namespace
{
using namespace ThreatRules;

int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::printf("FAILED: %s\n", what);
}

// The notice as a plain time from the moment the condition stands; the server's is the bot's reaction to it
struct NoticeFacts : Facts
{
    std::uint32_t noticeMs = 0;
};

Verdict Hold(NoticeFacts const& facts, State& state)
{
    return ThreatRules::Hold(facts, state,
                             [&facts](Mode, std::uint32_t sinceMs) { return facts.nowMs - sinceMs >= facts.noticeMs; });
}

// Without a living tank ThreatValue passes this as the tank's threat
constexpr float NO_TANK_THREAT = -1.0f;

void TestTankWithoutThreat()
{
    Check(Percent(0.0f, 0.0f, true, true, false) == ABOVE_TANK, "neither has threat, in combat: wait for the tank");
    Check(Percent(0.0f, 0.0f, true, false, false) == 0, "neither has threat, out of combat: nothing to hold back");
    Check(Percent(40.0f, 0.0f, true, true, false) == ABOVE_TANK, "only the bot has threat, in combat: above");
    Check(Percent(40.0f, 0.0f, true, false, false) == ABOVE_TANK, "only the bot has threat, out of combat: above");
}

void TestTankWithThreat()
{
    Check(Percent(0.0f, 200.0f, true, true, false) == 0, "only the tank has threat");
    Check(Percent(100.0f, 200.0f, true, true, false) == 50, "half the tank's threat");
    Check(Percent(300.0f, 200.0f, true, true, false) == 150, "above the tank");
    Check(Percent(1000.0f, 200.0f, true, true, false) == 255, "far above the tank: the highest value");
}

void TestNoTankAndFleeing()
{
    // KE2b: the three movement types of a creature that runs; 5 chases, 12 stands after the run for help
    Check(Runs(MOTION_FLEEING) && Runs(MOTION_TIMED_FLEEING), "a creature in fear runs");
    Check(Runs(MOTION_ASSISTANCE), "a creature on its way for help runs");
    Check(!Runs(5) && !Runs(12) && !Runs(0), "chasing, standing for help and idle do not");
    Check(RunsByItself(MOTION_FLEEING, false) && RunsByItself(MOTION_ASSISTANCE, false), "a runner has to be stopped");
    Check(!RunsByItself(MOTION_FLEEING, true) && !RunsByItself(MOTION_TIMED_FLEEING, true),
          "a feared one is held already");
    Check(!RunsByItself(5, false), "a chaser does not run");

    Check(Percent(40.0f, NO_TANK_THREAT, false, true, false) == 0, "no tank");
    Check(Percent(40.0f, NO_TANK_THREAT, false, true, true) == 0, "no tank, fleeing");
    Check(Percent(100.0f, 200.0f, true, true, true) == 0, "fleeing, tank with threat");
    Check(Percent(40.0f, 0.0f, true, true, true) == 0, "fleeing, tank without threat");
}
// The hold: a tank with threat 1000 on the enemy; the bot's share is botThreat / 10 percent
NoticeFacts Base(std::uint32_t now, float bot, bool ranged = false)
{
    NoticeFacts facts;
    facts.tankAble = true;
    facts.tankThreat = 1000.0f;
    facts.botThreat = bot;
    facts.ranged = ranged;
    facts.nowMs = now;
    return facts;
}

// Starts a hold at the given share (no notice) and returns the state
State Holding(float bot, bool ranged, std::uint32_t now = 1000)
{
    State state;
    Hold(Base(now, 0.0f, ranged), state);
    Verdict const verdict = Hold(Base(now, bot, ranged), state);
    Check(verdict.held && verdict.started, "setup: the hold starts");
    return state;
}

// A kind other than Cooldown ignores the use: both a Damage and a Recover use give the same answer
bool HoldsAnyUse(spec::Kind kind, spec::Subject subject)
{
    return Holds(kind, subject, spec::CooldownUse::Damage) && Holds(kind, subject, spec::CooldownUse::Recover);
}

bool HoldsNoUse(spec::Kind kind, spec::Subject subject)
{
    return !Holds(kind, subject, spec::CooldownUse::Damage) && !Holds(kind, subject, spec::CooldownUse::Recover);
}

void TestHolds()
{
    spec::Kind const striking[] = {spec::Kind::Opener, spec::Kind::Builder, spec::Kind::Spender,
                                   spec::Kind::Filler, spec::Kind::Proc,    spec::Kind::Aoe};
    for (spec::Kind kind : striking)
        Check(HoldsAnyUse(kind, spec::Subject::Target), "a striking kind is held");
    spec::Kind const free[] = {spec::Kind::Defensive, spec::Kind::Dispel, spec::Kind::Interrupt, spec::Kind::MoveTool,
                               spec::Kind::Heal,      spec::Kind::Form,   spec::Kind::Recover,   spec::Kind::Control,
                               spec::Kind::Pet,       spec::Kind::Taunt,  spec::Kind::Shed,      spec::Kind::Redirect};
    for (spec::Kind kind : free)
        Check(HoldsNoUse(kind, spec::Subject::Target) && HoldsNoUse(kind, spec::Subject::Attacker),
              "a free kind is not held");
    Check(HoldsAnyUse(spec::Kind::Renewal, spec::Subject::Target), "renewal on the target");
    Check(HoldsAnyUse(spec::Kind::Renewal, spec::Subject::TargetMine), "renewal on the target, mine");
    Check(HoldsAnyUse(spec::Kind::Renewal, spec::Subject::Attacker), "renewal on an attacker");
    Check(HoldsNoUse(spec::Kind::Renewal, spec::Subject::Self), "renewal on self is free");
    Check(HoldsNoUse(spec::Kind::Renewal, spec::Subject::Party), "renewal on the party is free");
    Check(HoldsNoUse(spec::Kind::Renewal, spec::Subject::Totem), "renewal on a totem is free");
    Check(HoldsNoUse(spec::Kind::Renewal, spec::Subject::Pet), "renewal on a pet is free");

    // CF.243: a Cooldown row of use Damage (a burst) is held, every other use stays free; a Cooldown row has no subject
    Check(Holds(spec::Kind::Cooldown, spec::Subject::Self, spec::CooldownUse::Damage), "a damage cooldown is held");
    Check(Holds(spec::Kind::Cooldown, spec::Subject::Target, spec::CooldownUse::Damage),
          "a damage cooldown is held whatever the subject");
    spec::CooldownUse const freeUses[] = {spec::CooldownUse::Recover, spec::CooldownUse::Reset,
                                          spec::CooldownUse::Move,    spec::CooldownUse::Threat,
                                          spec::CooldownUse::Revive,  spec::CooldownUse::Guard};
    for (spec::CooldownUse use : freeUses)
        Check(!Holds(spec::Kind::Cooldown, spec::Subject::Self, use) &&
                  !Holds(spec::Kind::Cooldown, spec::Subject::Target, use),
              "a cooldown of another use is free");
    // CF.250: a Proc row reads its subject as a Renewal row does
    spec::Subject const subjects[] = {spec::Subject::Self,       spec::Subject::Party, spec::Subject::Target,
                                      spec::Subject::TargetMine, spec::Subject::Totem, spec::Subject::Pet,
                                      spec::Subject::Attacker};
    spec::CooldownUse const uses[] = {spec::CooldownUse::Damage, spec::CooldownUse::Recover};
    for (spec::Subject subject : subjects)
        for (spec::CooldownUse use : uses)
            Check(Holds(spec::Kind::Proc, subject, use) == Holds(spec::Kind::Renewal, subject, use),
                  "a Proc row holds by its subject as a Renewal row");
    Check(Held(true, true), "a striking action is held");
    Check(!Held(true, false), "one free row frees the action");
    Check(!Held(false, true), "an action no row names is free");
    Check(AnyEnemy(spec::Kind::Proc, spec::Subject::Attacker), "proc on attackers: any enemy's hold");
    Check(!AnyEnemy(spec::Kind::Proc, spec::Subject::Target), "proc on the target: its enemy's hold");
    Check(AnyEnemy(spec::Kind::Aoe, spec::Subject::Target), "aoe: any enemy's hold");
    // an area attack in a row of another kind (Whirlwind, Starfall): its threat type decides
    ThreatRules::ActionHold const oneEnemy{true, false};
    Check(ThreatRules::ByThreat(oneEnemy, true).byAnyEnemy, "a held area attack: any enemy's hold");
    Check(ThreatRules::ByThreat(oneEnemy, true).byTarget, "a held area attack keeps its target's hold");
    Check(!ThreatRules::ByThreat(oneEnemy, false).byAnyEnemy, "mutant refused: every held action by any enemy");
    ThreatRules::ActionHold const freeAction = ThreatRules::ByThreat(ThreatRules::ActionHold{}, true);
    Check(!freeAction.byTarget && !freeAction.byAnyEnemy, "mutant refused: a free area action held");
    Check(AnyEnemy(spec::Kind::Renewal, spec::Subject::Attacker), "renewal on attackers: any enemy's hold");
    Check(!AnyEnemy(spec::Kind::Renewal, spec::Subject::Target), "renewal on the target: its enemy's hold");
    Check(!AnyEnemy(spec::Kind::Builder, spec::Subject::Target), "a builder: its enemy's hold");
}

// CF.254, CF.255: the Shed and Redirect conditions, each clause alone
NoticeFacts Shape(float bot, float tank, bool ranged = false)
{
    NoticeFacts facts;
    facts.tankAble = true;
    facts.tankThreat = tank;
    facts.botThreat = bot;
    facts.ranged = ranged;
    return facts;
}

void TestShed()
{
    Check(ShedOf(Shape(1500.0f, 1000.0f), true) == Shift::Victim, "shed: the victim is the bot at 150 %");
    Check(ShedOf(Shape(0.0f, 1000.0f), false) == Shift::None, "shed: not the victim, no threat: none");
    // CF.263: the victim keeps the bot until the tank passes the bot's threat by the melee turn line
    Check(ShedOf(Shape(1000.0f, 1090.0f), true) == Shift::Victim, "shed victim: the tank at 109 % of the bot");
    Check(ShedOf(Shape(1000.0f, 1100.0f), true) == Shift::None, "shed victim: the tank at 110 % of the bot turns it");
    Check(ShedOf(Shape(1000.0f, 1200.0f), true) == Shift::None, "shed victim: the tank at 120 % of the bot");
    Check(ShedOf(Shape(1000.0f, 1200.0f, true), true) == Shift::None, "shed victim: the melee line, also out of reach");
    Check(ShedOf(Shape(0.0f, 1000.0f), true) == Shift::None, "shed victim: no threat of the bot");
    Check(ShedOf(Shape(1000.0f, 1000.0f), true) == Shift::Victim, "shed victim: the tank level with the bot");
    Check(ShedOf(Shape(1099.0f, 1000.0f), false) == Shift::None, "shed melee: 109 % is under the turn line");
    Check(ShedOf(Shape(1100.0f, 1000.0f), false) == Shift::Limit, "shed melee: 110 % is at the turn line");
    Check(ShedOf(Shape(1299.0f, 1000.0f, true), false) == Shift::None, "shed ranged: 129 % is under the turn line");
    Check(ShedOf(Shape(1300.0f, 1000.0f, true), false) == Shift::Limit, "shed ranged: 130 % is at the turn line");
    Check(ShedOf(Shape(1100.0f, 1000.0f, true), false) == Shift::None, "shed: the ranged line is not the melee one");
    Check(TurnLine(false) == 110 && TurnLine(true) == 130 && TurnLine(false) > HoldLine(false) &&
              TurnLine(true) > HoldLine(true),
          "the turn lines, above the hold lines");
    NoticeFacts facts = Shape(2000.0f, 1000.0f);
    facts.tankAble = false;
    Check(ShedOf(facts, true) == Shift::None && ShedOf(facts, false) == Shift::None, "shed: no able tank");
    facts = Shape(2000.0f, 0.0f);
    Check(ShedOf(facts, true) == Shift::None && ShedOf(facts, false) == Shift::None, "shed: the tank has no threat");
    facts = Shape(2000.0f, 1000.0f);
    facts.creature = false;
    Check(ShedOf(facts, true) == Shift::None && ShedOf(facts, false) == Shift::None, "shed: a player");
    facts = Shape(2000.0f, 1000.0f);
    facts.fleeing = true;
    Check(ShedOf(facts, true) == Shift::None && ShedOf(facts, false) == Shift::None, "shed: a fleeing enemy");
    facts = Shape(2000.0f, 1000.0f);
    facts.enemyHealthPct = LAST_TENTH_PCT;
    Check(ShedOf(facts, true) == Shift::None && ShedOf(facts, false) == Shift::None, "shed: the last tenth");
    facts.enemyHealthPct = 10.5f;
    Check(ShedOf(facts, true) == Shift::Victim && ShedOf(facts, false) == Shift::Limit, "shed: just above the tenth");
}

void TestRedirect()
{
    Check(RedirectOf(Shape(0.0f, 1000.0f)) == Shift::Pull, "redirect: no threat of the bot: the pull");
    Check(RedirectOf(Shape(0.0f, 0.0f)) == Shift::Pull, "redirect: the pull before the tank has threat");
    Check(RedirectOf(Shape(749.0f, 1000.0f)) == Shift::None, "redirect melee: 74 % is under the line");
    Check(RedirectOf(Shape(750.0f, 1000.0f)) == Shift::Lead, "redirect melee: 75 % leads");
    Check(RedirectOf(Shape(949.0f, 1000.0f, true)) == Shift::None, "redirect ranged: 94 % is under the line");
    Check(RedirectOf(Shape(950.0f, 1000.0f, true)) == Shift::Lead, "redirect ranged: 95 % leads");
    Check(RedirectOf(Shape(800.0f, 1000.0f, true)) == Shift::None, "redirect: the ranged line is not the melee one");
    NoticeFacts facts = Shape(0.0f, 1000.0f);
    facts.tankAble = false;
    Check(RedirectOf(facts) == Shift::None, "redirect: no able tank");
    facts = Shape(0.0f, 1000.0f);
    facts.creature = false;
    Check(RedirectOf(facts) == Shift::None, "redirect: a player");
    facts = Shape(0.0f, 1000.0f);
    facts.fleeing = true;
    Check(RedirectOf(facts) == Shift::None, "redirect: a fleeing enemy");
    facts = Shape(0.0f, 1000.0f);
    facts.enemyHealthPct = LAST_TENTH_PCT;
    Check(RedirectOf(facts) == Shift::None, "redirect: the last tenth");
    facts.enemyHealthPct = 10.5f;
    Check(RedirectOf(facts) == Shift::Pull, "redirect: just above the tenth");

    // CF.262: the opening keeps the pull once the bot has threat, under the same gates
    facts = Shape(100.0f, 1000.0f);
    Check(RedirectOf(facts) == Shift::None, "redirect: 10 % without the opening");
    facts.opening = true;
    Check(RedirectOf(facts) == Shift::Pull, "redirect: 10 % in the opening: the pull");
    facts = Shape(750.0f, 1000.0f);
    facts.opening = true;
    Check(RedirectOf(facts) == Shift::Pull, "redirect: 75 % in the opening: the pull");
    facts = Shape(749.0f, 1000.0f);
    Check(RedirectOf(facts) == Shift::None, "redirect: 74 % without the opening");
    facts = Shape(750.0f, 1000.0f);
    Check(RedirectOf(facts) == Shift::Lead, "redirect: 75 % without the opening leads");
    facts = Shape(100.0f, 1000.0f);
    facts.opening = true;
    facts.creature = false;
    Check(RedirectOf(facts) == Shift::None, "redirect opening: a player");
    facts = Shape(100.0f, 1000.0f);
    facts.opening = true;
    facts.tankAble = false;
    Check(RedirectOf(facts) == Shift::None, "redirect opening: no able tank");
    facts = Shape(100.0f, 1000.0f);
    facts.opening = true;
    facts.fleeing = true;
    Check(RedirectOf(facts) == Shift::None, "redirect opening: a fleeing enemy");
    facts = Shape(100.0f, 1000.0f);
    facts.opening = true;
    facts.enemyHealthPct = LAST_TENTH_PCT;
    Check(RedirectOf(facts) == Shift::None, "redirect opening: the last tenth");
    NoticeFacts shed = Shape(1000.0f, 1050.0f);
    shed.opening = true;
    Check(ShedOf(shed, false) == Shift::None, "shed: the opening is the redirect's only");
}

void TestLines()
{
    State state;
    Hold(Base(1000, 0.0f), state);
    Check(!Hold(Base(1000, 899.0f), state).held, "melee: 89 % is under the line");
    Verdict verdict = Hold(Base(1000, 900.0f), state);
    Check(verdict.held && verdict.started && verdict.startReason == Reason::Melee && verdict.percent == 90,
          "melee: 90 % holds");
    Check(Hold(Base(1100, 760.0f), state).held, "melee: 76 % stays held (between the lines)");
    Check(Hold(Base(1150, 750.0f), state).held, "melee: 75 % stays held (the release line is under it)");
    verdict = Hold(Base(1200, 749.0f), state);
    Check(!verdict.held && verdict.ended && verdict.endReason == Reason::Release && verdict.endedMode == Mode::Hold,
          "melee: under 75 % releases at once");
    Check(!Hold(Base(1300, 800.0f), state).held, "melee: 80 % does not start again");

    State ranged;
    Hold(Base(1000, 0.0f, true), ranged);
    Check(!Hold(Base(1000, 1099.0f, true), ranged).held, "ranged: 109 % is under the line");
    verdict = Hold(Base(1000, 1100.0f, true), ranged);
    Check(verdict.held && verdict.startReason == Reason::Ranged, "ranged: 110 % holds");
    Check(Hold(Base(1100, 960.0f, true), ranged).held, "ranged: 96 % stays held");
    Check(Hold(Base(1150, 950.0f, true), ranged).held, "ranged: 95 % stays held (the release line is under it)");
    Check(!Hold(Base(1200, 949.0f, true), ranged).held, "ranged: under 95 % releases");

    // The lines follow the reach: a hold at 100 % in melee reach is released when the bot steps out of it
    State walker = Holding(1000.0f, false);
    Check(Hold(Base(1100, 1000.0f, false), walker).held, "100 % in reach: held");
    verdict = Hold(Base(1200, 940.0f, true), walker);
    Check(!verdict.held && verdict.endReason == Reason::Release, "94 % outside reach: the ranged line releases");
    Check(!Hold(Base(1300, 1000.0f, true), walker).held, "100 % outside reach is under the ranged hold line");
    Check(Hold(Base(1400, 1000.0f, false), walker).held, "100 % back in reach holds again");
}

void TestTankFacts()
{
    // I-D11: no able tank, no hold
    State state = Holding(1000.0f, false);
    NoticeFacts facts = Base(1100, 1000.0f);
    facts.tankAble = false;
    Verdict verdict = Hold(facts, state);
    Check(!verdict.held && verdict.ended && verdict.endReason == Reason::Tank, "the tank is gone: the hold ends");
    NoticeFacts noTank = Base(1200, 5000.0f);
    noTank.tankAble = false;
    State fresh;
    Check(!Hold(noTank, fresh).held && !Hold(noTank, fresh).started, "no able tank: a bot that pulls is free");
    noTank.tankThreat = -1.0f;
    Check(!Hold(noTank, fresh).held, "no able tank, tank threat below 0: free");

    state = Holding(1000.0f, false);
    facts = Base(1100, 1000.0f);
    facts.creature = false;
    verdict = Hold(facts, state);
    Check(!verdict.held && verdict.endReason == Reason::Creature, "a player as target: free");
    State player;
    facts.nowMs = 1000;
    Check(!Hold(facts, player).held, "a player as target never holds");

    state = Holding(1000.0f, false);
    facts = Base(1100, 1000.0f);
    facts.enemyHealthPct = 10.0f;
    verdict = Hold(facts, state);
    Check(!verdict.held && verdict.endReason == Reason::Tenth, "the last tenth: the hold ends");
    State dying;
    Hold(Base(1000, 0.0f), dying);
    facts = Base(1000, 5000.0f);
    facts.enemyHealthPct = 10.0f;
    Check(!Hold(facts, dying).held, "the last tenth never starts a hold");
    facts.enemyHealthPct = 10.5f;
    Check(Hold(facts, dying).held, "above the last tenth holds");

    state = Holding(1000.0f, false);
    facts = Base(1100, 1000.0f);
    facts.fleeing = true;
    verdict = Hold(facts, state);
    Check(!verdict.held && verdict.endReason == Reason::Release, "a fleeing target: released");
}

void TestClock()
{
    // A tank without threat: the bot waits from the first sight, 3 s at most
    State state;
    NoticeFacts facts = Base(1000, 50.0f);
    facts.tankThreat = 0.0f;
    Verdict verdict = Hold(facts, state);
    Check(
        verdict.held && verdict.started && verdict.startedMode == Mode::Wait && verdict.startReason == Reason::NoThreat,
        "a tank without threat: wait");
    facts.nowMs = 3999;
    Check(Hold(facts, state).held, "the wait stands at 2999 ms");
    facts.nowMs = 4000;
    verdict = Hold(facts, state);
    Check(!verdict.held && verdict.ended && verdict.endReason == Reason::Stall && verdict.heldMs == 3000,
          "the wait ends at 3000 ms (stall)");
    facts.nowMs = 5000;
    Check(!Hold(facts, state).held, "no second wait for the same enemy");

    // The tank's threat arrives during a wait: the wait ends, a bot above the line holds at once
    State arriving;
    facts = Base(1000, 0.0f);
    facts.tankThreat = 0.0f;
    Hold(facts, arriving);
    facts = Base(1500, 950.0f);
    verdict = Hold(facts, arriving);
    Check(verdict.ended && verdict.endedMode == Mode::Wait && verdict.endReason == Reason::Release && verdict.started &&
              verdict.startedMode == Mode::Hold && verdict.held,
          "the tank's threat arrives: wait ends, hold starts");
    State arrivingLow;
    facts = Base(1000, 0.0f);
    facts.tankThreat = 0.0f;
    Hold(facts, arrivingLow);
    verdict = Hold(Base(1500, 100.0f), arrivingLow);
    Check(verdict.ended && !verdict.started && !verdict.held, "the tank's threat arrives: a low bot is free");

    // A hold ends 3 s after the tank's threat last rose; a rise keeps it
    State holding = Holding(950.0f, false, 1000);
    NoticeFacts steady = Base(2000, 950.0f);
    Check(Hold(steady, holding).held, "the hold stands, the tank's threat rose at the start");
    NoticeFacts rising = Base(3500, 950.0f);
    rising.tankThreat = 1010.0f;
    Check(Hold(rising, holding).held, "a rise at 3500 keeps the hold");
    steady = Base(6499, 1010.0f);
    steady.tankThreat = 1010.0f;
    Check(Hold(steady, holding).held, "2999 ms after the last rise: held");
    steady.nowMs = 6500;
    verdict = Hold(steady, holding);
    Check(!verdict.held && verdict.endReason == Reason::Stall && verdict.endedMode == Mode::Hold, "3000 ms: stall");
    steady.nowMs = 7000;
    Check(!Hold(steady, holding).held, "stalled: no new hold");
    rising = Base(7500, 1010.0f);
    rising.tankThreat = 1100.0f;
    rising.botThreat = 1100.0f;
    Check(Hold(rising, holding).held, "a later rise starts the lines again");

    // The first sight counts as a rise: a hold at the first tick lives 3 s
    State first;
    verdict = Hold(Base(10000, 1000.0f), first);
    Check(verdict.held, "first sight above the line holds");
    Check(Hold(Base(12999, 1000.0f), first).held, "first sight: held at 2999 ms");
    Check(!Hold(Base(13000, 1000.0f), first).held, "first sight: stalled at 3000 ms");
}

void TestNotice()
{
    // CF.232: a hold begins once its condition has stood for the notice; a release is at once
    State state;
    NoticeFacts facts = Base(1000, 950.0f);
    facts.noticeMs = 200;
    Check(!Hold(facts, state).held, "notice: not at once");
    facts.nowMs = 1199;
    Check(!Hold(facts, state).held, "notice: 199 ms");
    facts.nowMs = 1200;
    Verdict verdict = Hold(facts, state);
    Check(verdict.held && verdict.started, "notice: held after 200 ms");
    facts.nowMs = 1300;
    facts.botThreat = 500.0f;
    Check(!Hold(facts, state).held, "release is at once");

    // A condition that drops resets the notice
    State blink;
    facts = Base(1000, 950.0f);
    facts.noticeMs = 200;
    Hold(facts, blink);
    facts.nowMs = 1100;
    facts.botThreat = 100.0f;
    Hold(facts, blink);
    facts.nowMs = 1250;
    facts.botThreat = 950.0f;
    Check(!Hold(facts, blink).held, "the notice starts anew");
    facts.nowMs = 1450;
    Check(Hold(facts, blink).held, "and holds after it");

    // Skill 1 (3000 ms) never waits for a tank without threat: its notice is as long as the wait
    State slow;
    facts = Base(1000, 50.0f);
    facts.tankThreat = 0.0f;
    facts.noticeMs = 3000;
    Check(!Hold(facts, slow).held, "slow notice: no wait at the first sight");
    facts.nowMs = 3999;
    Check(!Hold(facts, slow).held, "slow notice: no wait at 2999 ms");
    facts.nowMs = 4000;
    Check(!Hold(facts, slow).held && !Hold(facts, slow).started, "slow notice: the wait is over");

    // A wait begins after a short notice and still ends at 3 s from the first sight
    State quick;
    facts = Base(1000, 50.0f);
    facts.tankThreat = 0.0f;
    facts.noticeMs = 200;
    Check(!Hold(facts, quick).held, "quick notice: not at once");
    facts.nowMs = 1200;
    Check(Hold(facts, quick).held, "quick notice: waits after 200 ms");
    facts.nowMs = 4000;
    Check(!Hold(facts, quick).held, "quick notice: the wait still ends at 3 s from the first sight");
}

// CF.241's looks: the tank's threat rises with the clock (no stall), the bot's share is the given percent
NoticeFacts Look(std::uint32_t now, float sharePct, std::uint32_t noticeMs)
{
    NoticeFacts facts;
    facts.tankAble = true;
    facts.tankThreat = 1000.0f + static_cast<float>(now);
    facts.botThreat = facts.tankThreat * (sharePct + 0.5f) / 100.0f;
    facts.nowMs = now;
    facts.noticeMs = noticeMs;
    return facts;
}

// A look through the free branch: no able tank, so the multiplier reads no threat
NoticeFacts FreeLook(std::uint32_t now, std::uint32_t noticeMs)
{
    NoticeFacts facts;
    facts.nowMs = now;
    facts.noticeMs = noticeMs;
    return facts;
}

void TestCredit()
{
    // A look under the line, the next 2 s later over it: credited from the first, held at once with a short notice
    State sparse;
    Verdict verdict = Hold(Look(1000, 50.0f, 200), sparse);
    Check(!verdict.held && verdict.gapMs == 0 && verdict.creditMs == 0, "credit: the first sight under the line");
    verdict = Hold(Look(3000, 95.0f, 200), sparse);
    Check(verdict.held && verdict.started && verdict.gapMs == 2000 && verdict.creditMs == 2000,
          "credit: over the line 2 s after a look under it holds at once");

    // Notice 3000, looks 2 s apart: the second look over the line holds
    State slow;
    Hold(Look(1000, 50.0f, 3000), slow);
    verdict = Hold(Look(3000, 95.0f, 3000), slow);
    Check(!verdict.held && verdict.creditMs == 2000, "credit: 2000 of 3000 ms at the first look over the line");
    verdict = Hold(Look(5000, 95.0f, 3000), slow);
    Check(verdict.held && verdict.started && verdict.creditMs == 4000, "credit: held at the second look over it");

    // Dense looks (100 ms), notice 200: held 200 ms after the last look under the line
    State dense;
    for (std::uint32_t now = 1000; now <= 1200; now += 100)
        Hold(Look(now, 50.0f, 200), dense);
    verdict = Hold(Look(1300, 95.0f, 200), dense);
    Check(!verdict.held && verdict.creditMs == 100, "dense looks: 100 ms after the last look under the line");
    verdict = Hold(Look(1400, 95.0f, 200), dense);
    Check(verdict.held && verdict.started && verdict.creditMs == 200,
          "dense looks: held 200 ms after the last look under");

    // The first sight over the line earns no credit: held only after the notice
    State first;
    verdict = Hold(Look(1000, 95.0f, 200), first);
    Check(!verdict.held && verdict.gapMs == 0 && verdict.creditMs == 0, "first sight over the line: no credit");
    verdict = Hold(Look(1100, 95.0f, 200), first);
    Check(!verdict.held && verdict.gapMs == 100 && verdict.creditMs == 100, "first sight: 100 ms later, not yet");
    Check(Hold(Look(1200, 95.0f, 200), first).started, "first sight: held once the notice passed");

    // Looks through the free branch count: the first sight without an able tank credits the next look
    State freeFirst;
    Check(!Hold(FreeLook(1000, 200), freeFirst).held, "a free look: no hold");
    verdict = Hold(Look(3000, 95.0f, 200), freeFirst);
    Check(verdict.held && verdict.gapMs == 2000 && verdict.creditMs == 2000, "after a free look: credited from it");
    // A free look between two others is the previous look of the third
    State freeMiddle;
    Hold(Look(1000, 50.0f, 200), freeMiddle);
    verdict = Hold(FreeLook(2000, 200), freeMiddle);
    Check(!verdict.held && verdict.gapMs == 1000, "a free look's gap");
    verdict = Hold(Look(2100, 95.0f, 200), freeMiddle);
    Check(!verdict.held && verdict.gapMs == 100 && verdict.creditMs == 100, "credited from the free look, not before");
    Check(Hold(Look(2200, 95.0f, 200), freeMiddle).started, "and held after the notice");

    // A look through the wait branch is the previous look as well
    State waitMiddle;
    Hold(Look(1000, 50.0f, 200), waitMiddle);
    NoticeFacts noThreat = Look(2000, 50.0f, 200);
    noThreat.tankThreat = 0.0f;
    verdict = Hold(noThreat, waitMiddle);
    Check(verdict.started && verdict.startedMode == Mode::Wait && verdict.creditMs == 1000,
          "a wait credited from the look before");
    verdict = Hold(Look(2100, 95.0f, 200), waitMiddle);
    Check(verdict.ended && !verdict.held && verdict.gapMs == 100 && verdict.creditMs == 100,
          "the tank's threat arrives: the hold credited from the wait's look");
    Check(Hold(Look(2200, 95.0f, 200), waitMiddle).started, "and held after the notice");

    // An open episode credits nothing; a release is at once
    verdict = Hold(Look(2300, 95.0f, 200), waitMiddle);
    Check(verdict.held && !verdict.started && verdict.creditMs == 0, "held: no condition waits out the notice");
    verdict = Hold(Look(2400, 60.0f, 200), waitMiddle);
    Check(verdict.ended && !verdict.held, "release at once");

    // Skill 1 (3000 ms) still never waits for a tank without threat, even credited from an earlier free look
    State skillOne;
    Hold(FreeLook(1000, 3000), skillOne);
    NoticeFacts late = Look(4100, 50.0f, 3000);
    late.tankThreat = 0.0f;
    verdict = Hold(late, skillOne);
    Check(!verdict.held && !verdict.started, "skill 1: a credited wait is past the 3 s clock");
}

void TestEnd()
{
    State state = Holding(1000.0f, false, 1000);
    Verdict verdict = End(state, 4500, Reason::Gone);
    Check(
        verdict.ended && verdict.endReason == Reason::Gone && verdict.heldMs == 3500 && verdict.endedMode == Mode::Hold,
        "End: gone, the episode's length");
    Check(!End(state, 5000, Reason::Gone).ended, "End: nothing open, no row");
    State wait;
    NoticeFacts facts = Base(1000, 0.0f);
    facts.tankThreat = 0.0f;
    Hold(facts, wait);
    Check(End(wait, 1500, Reason::Gone).endedMode == Mode::Wait, "End closes a wait");
}

// I-D11 and I-D12 over seeded random sequences, against a model of the tank's rises that the rule does not share
void TestInvariants()
{
    std::mt19937 rng(0x7e7a11u);
    int sequences = 0;
    int holdTicks = 0;
    for (int seq = 0; seq < 400; ++seq)
    {
        State state;
        std::uint32_t now = rng() % 5000;
        float tank = rng() % 3 == 0 ? 0.0f : static_cast<float>(rng() % 2000);
        std::uint32_t lastRise = now;
        bool first = true;
        int open = 0;
        std::uint32_t firstSight = now;
        std::uint32_t previousLook = now;
        for (int tick = 0; tick < 120; ++tick)
        {
            // CF.241: random look gaps, dense (a melee check) and sparse (a cast, a channel)
            now += rng() % 4 == 0 ? rng() % 4000 : rng() % 400;
            NoticeFacts facts;
            facts.nowMs = now;
            facts.tankAble = rng() % 8 != 0;
            facts.creature = rng() % 20 != 0;
            facts.fleeing = rng() % 25 == 0;
            facts.ranged = rng() % 2 == 0;
            facts.enemyHealthPct = rng() % 15 == 0 ? 5.0f : 60.0f;
            facts.noticeMs = rng() % 3 == 0 ? 3000 : (rng() % 2 ? 200 : 0);
            facts.targetInCombat = true;
            float const before = tank;
            if (rng() % 3 == 0)
                tank += static_cast<float>(rng() % 300);
            else if (rng() % 17 == 0)
                tank = 0.0f;
            facts.tankThreat = tank;
            facts.botThreat = static_cast<float>(rng() % 3000);
            if (first)
            {
                lastRise = now;
                firstSight = now;
                previousLook = now;
            }
            else if (facts.tankAble && tank > before)
                lastRise = now;
            first = false;

            bool const wasOpen = state.mode != Mode::None;
            Verdict const verdict = Hold(facts, state);
            ++sequences;
            Check(verdict.held == (state.mode != Mode::None), "I: held matches the state");
            Check(verdict.gapMs == now - previousLook, "CF.241: every look, any path, is the next one's previous look");
            previousLook = now;
            Check(verdict.creditMs <= now - firstSight, "CF.241: no credit before the first sight");
            if (verdict.started)
                Check(verdict.creditMs >= facts.noticeMs, "CF.241: a start has waited out the notice");
            if (!facts.tankAble || !facts.creature || facts.enemyHealthPct <= LAST_TENTH_PCT)
                Check(!verdict.held, "I-D11: no able tank, no player, no last tenth: never held");
            if (verdict.held)
            {
                ++holdTicks;
                Check(now - lastRise < WAIT_MAX_MS, "I-D12: no hold or wait stands 3 s after the tank's last rise");
            }
            if (verdict.ended)
            {
                Check(wasOpen, "I: an end needs an open episode");
                --open;
            }
            if (verdict.started)
                ++open;
            Check(open == (verdict.held ? 1 : 0), "I: every start has one end, no overlap");
        }
        Verdict const gone = End(state, now, Reason::Gone);
        if (gone.ended)
            --open;
        Check(open == 0, "I: the exit closes the last episode");
    }
    Check(holdTicks > 1000, "the random sequences exercise the hold");
    Check(sequences == 400 * 120, "all ticks ran");
}
}  // namespace

int main()
{
    TestTankWithoutThreat();
    TestTankWithThreat();
    TestNoTankAndFleeing();
    TestHolds();
    TestShed();
    TestRedirect();
    TestLines();
    TestTankFacts();
    TestClock();
    TestNotice();
    TestCredit();
    TestEnd();
    TestInvariants();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
