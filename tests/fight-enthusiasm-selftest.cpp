/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of a bot's enthusiasm as its AI holds it (src/Ai/World/Pvp/FightEnthusiasm.h, WP23): the seed, the
// engaged edges and a new balance settle with the old state first, a bot enters only above its join threshold and its
// flee floor (the flee threshold plus an even fight's drain in one pick; a bot at its flee threshold never re-enters),
// the scan skip, the pick (WP39: a read makes none; the attack's note does, once), the one-off edits, the entering
// row's terms and the leaving (WP24: engaged by a held target, the group hold, the leave check once per episode, the
// chase, the stalemate, who is left alone, no re-entry; WP38a: the pet's react state saved at the leave edge and given
// back once on the disengaged edge), who starts by the rules, the reach test and the nearest graveyard. The bot's own
// choice (WP59): whom it may take by it, the person it plays with, and the value a start counts with, searched over
// random sequences of time, views, balances, fights and edits: time beside an enemy never starts a fight. Build (Git
// Bash, module root):
//   clang-cl /nologo /std:c++20 /EHsc /W4 /WX /Od /I src/Ai/World/Pvp tests/fight-enthusiasm-selftest.cpp
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "FightEnthusiasm.h"
#include "PvpFlagRules.h"

using namespace WorldPvp;

namespace
{
constexpr uint32_t SECOND = 1000;
constexpr uint32_t MINUTE = 60 * SECOND;
constexpr uint32_t HOUR = 60 * MINUTE;
constexpr double CLOSE = 1e-6;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::printf("FAIL %s\n", what.c_str());
    }
}

bool Near(double a, double b) { return std::fabs(a - b) < CLOSE; }

EnthusiasmValues Defaults() { return FromConfig(WorldPvpConfig()); }

BotEnthusiasm At(double value, uint32_t nowMs)
{
    BotEnthusiasm bot;
    bot.seeded = true;
    bot.state = {value, nowMs};
    return bot;
}

void TestSeed()
{
    EnthusiasmValues const v = Defaults();
    BotEnthusiasm bot;
    Seed(bot, UINT32_MAX / 2, 100, v);
    Check(bot.seeded && Near(bot.seed, StartValue(UINT32_MAX / 2, v)) && Near(bot.state.value, bot.seed) &&
              bot.state.atMs == 100,
          "seed: the first use starts the value at the random draw");
    Seed(bot, 0, 200, v);
    Check(Near(bot.state.value, StartValue(UINT32_MAX / 2, v)) && bot.state.atMs == 100, "seed: only once");
}

void TestEdges()
{
    EnthusiasmValues const v = Defaults();
    // Not engaged for an hour (+15), then engaged for a minute at factor 1 (-20)
    BotEnthusiasm bot = At(40.0, 0);
    Check(!Observe(bot, false, HOUR, v) && Near(bot.state.value, 40.0), "edge: no change, no settle");
    Check(Observe(bot, true, HOUR, v) && Near(bot.state.value, 55.0) && bot.engaged && bot.engagedMs == HOUR,
          "edge: becoming engaged settles the recovery first");
    Check(Near(ValueAt(bot, HOUR + MINUTE, v), 35.0), "edge: engaged, the value drains");
    Check(Observe(bot, false, HOUR + MINUTE, v) && Near(bot.state.value, 35.0) && !bot.engaged,
          "edge: leaving settles the drain first");
    Check(Near(ValueAt(bot, 2 * HOUR + MINUTE, v), 50.0), "edge: not engaged, it recovers again");
    // WP35: the pick holds through the engaged edge, so the scan of the same update finds it open (NoteEntering
    // writes no second entering row and charges no second start cost); the disengaged edge ends it
    SetPick(bot, 42, 2 * HOUR);
    Check(IsPick(bot, 42, 2 * HOUR + SECOND), "pick: open");
    // WP67a: from the pick on the bot is in its own fight, and nobody beside its foe is a threat to its walk
    Check(!bot.engaged && InOwnFight(bot, 2 * HOUR + SECOND) && !InOwnFight(bot, 3 * HOUR),
          "own fight: from the pick on, while it is open");
    Observe(bot, true, 2 * HOUR + SECOND, v);
    Check(IsPick(bot, 42, 2 * HOUR + SECOND) && IsPick(bot, 42, 2 * HOUR + 2 * SECOND),
          "pick: held through the engaged edge (no second entering row, no second cost)");
    Observe(bot, false, 2 * HOUR + 5 * SECOND, v);
    Check(!IsPick(bot, 42, 2 * HOUR + 5 * SECOND) && bot.pickGuid == 0, "pick: ended by the disengaged edge");
}

// Review item 2: a new balance settles with the old factor up to now
void TestBalanceSettle()
{
    EnthusiasmValues const v = Defaults();
    BotEnthusiasm bot = At(80.0, 0);
    Observe(bot, true, 0, v);
    NewBalance(bot, 1.0f, false, 0, v);  // clearly leading: factor 0.5
    Check(Near(bot.factor, 0.5f) && Near(bot.joinShift, -30.0f), "balance: leading, factor and shift");
    NewBalance(bot, 0.0f, false, MINUTE, v);  // a minute at 0.5 (-10), then clearly behind: factor 3
    Check(Near(bot.state.value, 70.0) && bot.state.atMs == MINUTE && Near(bot.factor, 3.0f),
          "balance: settled with the old factor before the new one holds");
    Check(Near(ValueAt(bot, 2 * MINUTE, v), 10.0), "balance: old factor then new (80 - 10 - 60), not 3 throughout");
    // The single-rate reading the settle prevents
    Enthusiasm const unsettled{80.0, 0};
    Check(Read(unsettled, 2 * MINUTE, true, 3.0f, v) == 0.0, "balance: without the settle the new factor counts twice");
    // Not engaged: the factor plays no part
    BotEnthusiasm idle = At(20.0, 0);
    NewBalance(idle, 0.0f, true, HOUR, v);
    Check(Near(idle.state.value, 35.0) && idle.nearGraveyard && idle.balanceKnown && idle.balanceMs == HOUR,
          "balance: not engaged, the settle is the recovery; the graveyard row is cached with it");
    Check(!BalanceDue(idle, HOUR + BALANCE_REFRESH_MS - 1) && BalanceDue(idle, HOUR + BALANCE_REFRESH_MS),
          "balance: due again at the scan's cadence");
}

// Review item 1 and the coordinator's ruling A (WP24c): above the join threshold, and above the flee threshold by
// what an even fight drains while one pick lasts
void TestEnters()
{
    EnthusiasmValues const v = Defaults();
    double const margin = EnterMargin(v);
    Check(margin > 0.0 && Near(margin, v.depletionPerMinute * PICK_MS / RATE_MINUTE_MS) && Near(margin, 20.0 / 3.0),
          "enters: the margin is an even fight's drain in one pick (6.67)");
    Check(Enters(50.0, 40.0f, 15.0f, v), "enters: above both");
    Check(!Enters(40.0, 40.0f, 15.0f, v), "enters: MayJoin is strict");
    Check(!Enters(30.0, 20.0f, 35.0f, v), "enters: between a join threshold below the flee threshold, not entered");
    Check(!Enters(35.0, 20.0f, 35.0f, v), "enters: at the flee threshold, not entered");
    Check(!Enters(35.0 + margin - 0.01, 20.0f, 35.0f, v) && Enters(35.0 + margin, 20.0f, 35.0f, v),
          "enters: from the flee threshold plus the margin on");
    Check(!Enters(10.0, -7.5f, 15.0f, v), "enters: below the flee threshold whatever the join threshold");
    // Every flee threshold the traits and the group hold give: a bot at it never re-enters, whatever its join
    // threshold; one that never leaves (0 or below) has no floor; and the floor stays inside the scale
    bool never = true;
    bool noFloor = true;
    bool possible = true;
    for (int step = -4; step <= 4; ++step)
        for (bool const group : {false, true})
        {
            float const flee = FleeThreshold({step / 4.0f, group}, v);
            if (flee > 0.0f)
                never = never && !Enters(flee, -v.max, flee, v) && !Enters(flee - 0.01, -v.max, flee, v) &&
                        !Enters(flee + margin * 0.99, -v.max, flee, v) && Enters(flee + margin, -v.max, flee, v);
            else
                noFloor = noFloor && Near(EnterFloor(flee, v), 0.0) && Enters(0.0, -v.max, flee, v);
            possible = possible && EnterFloor(flee, v) < v.max && Enters(v.max, v.max - 1.0f, flee, v);
        }
    Check(never, "enters: a bot at its flee threshold never re-enters (every Caution, with and without the hold)");
    Check(noFloor, "enters: a flee threshold of 0 or below (the bot never leaves) puts no floor");
    Check(possible && margin < v.max - FleeThreshold({1.0f, false}, v),
          "enters: the margin is smaller than the scale above the highest flee threshold, entering stays possible");
    // A bot that left a hair below its threshold recovers the margin first: 6.67 / 15 per hour = 26.7 min
    BotEnthusiasm left = At(14.99, 0);
    NewTraits(left, 1.0f, 0.0f, 0.0f, 0.0f, 0, v);
    uint32_t const minute = 60 * SECOND;
    Check(!Enters(ValueAt(left, 6 * SECOND, v), -10.0f, left.fleeNow, v) &&
              !Enters(ValueAt(left, 26 * minute, v), -10.0f, left.fleeNow, v) &&
              Enters(ValueAt(left, 27 * minute, v), -10.0f, left.fleeNow, v),
          "enters: a bot that left (join -10, its side leading) re-enters after 27 min of recovery, not after 6 s");
    // The join rows are untouched: the weakened Aggression rows and the peaceable never-start decide as before
    // wherever the value is above the floor
    JoinFacts peaceable;
    peaceable.aggression = -1.0f;
    JoinFacts joining = peaceable;
    joining.targetAttacksFaction = true;
    joining.helpfulness = -1.0f;
    float const weak = JoinThreshold(joining, v);
    Check(JoinThreshold(peaceable, v) >= v.max && !Enters(v.max, JoinThreshold(peaceable, v), 15.0f, v),
          "enters: Aggression -1 still never starts");
    Check(Near(weak, 70.0f - 30.0f) && weak > EnterFloor(15.0f, v) && !Enters(weak, weak, 15.0f, v) &&
              Enters(weak + 0.01, weak, 15.0f, v) && Enters(weak + 0.01, weak, -5.0f, v),
          "enters: the weakened Aggression join row (40) decides alone up to Caution 0.9 (floor 39.7)");
    // The most careful bot's floor (35 + 6.67) lies 1.67 above that row: there the floor decides, as it does for
    // every join threshold below it
    Check(Near(EnterFloor(35.0f, v), 35.0 + margin) && !Enters(weak + 0.01, weak, 35.0f, v) &&
              Enters(EnterFloor(35.0f, v), weak, 35.0f, v),
          "enters: at Caution 1 the floor (41.67) decides above the weakened row (40)");
    // Starting costs enthusiasm (WP34): the AI's state says who pays; a join and an engaged bot pay nothing
    BotEnthusiasm starter = At(50.0, 0);
    JoinFacts const start;
    JoinFacts joins;
    joins.targetAttacksFaction = true;
    bool const paysIdle = PaysStart(starter, start) && !PaysStart(starter, joins);
    starter.engaged = true;
    Check(paysIdle && !PaysStart(starter, start),
          "enters: a start pays while not engaged; a join and an engaged bot pay nothing");
}

void TestSkip()
{
    EnthusiasmValues const v = Defaults();
    // Neutral: lowest join = min(start 60 - 30, join (60) - 30 - 7.5 - 50 - 30) = -57.5; flee 15
    BotEnthusiasm bot = At(10.0, 0);
    NewTraits(bot, 0.0f, 0.0f, 0.0f, 0.0f, 0, v);
    Check(Near(bot.lowestJoin, LowestJoinThreshold(0.0f, 0.0f, v)) && Near(bot.flee, 15.0f),
          "skip: the cached thresholds of the traits");
    Check(SkipsScan(bot, 0, v), "skip: below the flee threshold the bot can enter nothing");
    NewGroup(bot, GroupHold{true, false}, 0, v);
    Check(Near(bot.fleeNow, 0.0f) && !SkipsScan(bot, 0, v), "skip: a group member's fight lowers it, the bot scans");
    Check(!GroupDue(bot, BALANCE_REFRESH_MS - 1) && GroupDue(bot, BALANCE_REFRESH_MS),
          "skip: the group hold is read again at the balance's cadence");
    NewGroup(bot, GroupHold{false, false}, 0, v);
    bot.state.value = 15.0;
    Check(SkipsScan(bot, 0, v), "skip: at the flee threshold it can enter nothing");
    bot.state.value = 15.0 + EnterMargin(v);
    Check(!SkipsScan(bot, 0, v), "skip: at the flee threshold's floor, above the lowest join, it scans");
    // Cautious: flee 35 (20 with the group hold) above an aggressive bot's lowest join; the skip uses the higher of
    // the lowest join and the flee threshold as it holds now
    BotEnthusiasm cautious = At(30.0, 0);
    NewTraits(cautious, 1.0f, 1.0f, 0.0f, 0.0f, 0, v);
    Check(cautious.lowestJoin < 30.0f && Near(cautious.flee, 35.0f) && Near(cautious.fleeLowest, 20.0f) &&
              SkipsScan(cautious, 0, v),
          "skip: the higher of the lowest join and the flee threshold");
    NewGroup(cautious, GroupHold{true, false}, 0, v);
    Check(!SkipsScan(cautious, 0, v) && Enters(30.0, cautious.lowestJoin, cautious.fleeNow, v),
          "skip: with the group hold the same value scans and may enter");
    // An open pick keeps the scan
    SetPick(bot, 7, 0);
    bot.state.value = 0.0;
    Check(!SkipsScan(bot, SECOND, v) && SkipsScan(bot, PICK_MS, v), "skip: not while a pick is open");
    Check(!ContextDue(bot, ENTHUSIASM_CONTEXT_MS - 1) && ContextDue(bot, ENTHUSIASM_CONTEXT_MS),
          "context: read again after its interval");
}

// WP39: reading the enemy-player target makes no pick, writes no row and charges nothing; the attack's note opens
// the pick, writes its row and charges the start cost once; a second note on the open pick does neither
void TestPickNote()
{
    EnthusiasmValues const v = Defaults();
    BotEnthusiasm bot = At(50.0, 0);
    int checks = 0;
    Entering start;
    start.enters = true;
    start.pays = PaysStart(bot, JoinFacts());
    auto const evaluate = [&]()
    {
        ++checks;
        return start;
    };
    uint32_t const t = MINUTE;
    double const value = ValueAt(bot, t, v);
    bool const read = ReadsEnter(bot, 42, t, evaluate) && ReadsEnter(bot, 42, t, evaluate);
    Check(read && checks == 2 && bot.pickGuid == 0 && !IsPick(bot, 42, t) && Near(ValueAt(bot, t, v), value),
          "pick: a read may enter, yet makes no pick, writes no row and charges nothing");
    BotEnthusiasm paid = bot;
    EditBy(paid, EditCause::Start, t, v);
    PickNote const note = NotePick(bot, 42, t, v, evaluate);
    Check(start.pays && note.enters && note.opened && note.charged && Near(note.before, value) &&
              Near(ValueAt(bot, t, v), ValueAt(paid, t, v)) && ValueAt(bot, t, v) < value && IsPick(bot, 42, t) &&
              checks == 3,
          "pick: the note opens it, writes its row and charges the start cost");
    double const after = ValueAt(bot, t + SECOND, v);  // the value a second on, with no further edit
    PickNote const again = NotePick(bot, 42, t + SECOND, v, evaluate);
    Check(again.enters && !again.opened && !again.charged && Near(ValueAt(bot, t + SECOND, v), after) && checks == 3,
          "pick: a second note on the open pick writes no row and charges nothing, without a new check");
    Check(ReadsEnter(bot, 42, t + SECOND, evaluate) && checks == 3, "pick: a read of the open pick needs no check");
    start.enters = false;
    PickNote const refused = NotePick(bot, 7, t + SECOND, v, evaluate);
    Check(!refused.enters && !refused.opened && !refused.charged && IsPick(bot, 42, t + SECOND) &&
              Near(ValueAt(bot, t + SECOND, v), after),
          "pick: a refused note is no attack: no pick, no row, no cost");
    start.enters = true;
    start.pays = false;
    PickNote const join = NotePick(bot, 9, t + SECOND, v, evaluate);
    Check(join.enters && join.opened && !join.charged && IsPick(bot, 9, t + SECOND) &&
              Near(ValueAt(bot, t + SECOND, v), after),
          "pick: a join opens its pick and row and costs nothing");
}

void TestEdits()
{
    EnthusiasmValues const v = Defaults();
    BotEnthusiasm bot = At(60.0, 0);
    NewTraits(bot, 0.0f, 0.0f, 0.0f, 1.0f, 0, v);
    double const before = EditBy(bot, EditCause::Death, HOUR, v);
    Check(Near(before, 75.0) && Near(ValueAt(bot, HOUR, v), 50.0), "edit: a confident bot's death settles, -25");
    Check(Near(EditBy(bot, EditCause::Start, HOUR, v), 50.0) && Near(ValueAt(bot, HOUR, v), 45.0), "edit: start, -5");
    NewTraits(bot, 0.0f, 0.0f, 0.0f, 0.0f, HOUR, v);
    EditBy(bot, EditCause::GroupDeath, HOUR, v);
    Check(Near(ValueAt(bot, HOUR, v), 30.0), "edit: group death, 30% of 50");
    EditBy(bot, EditCause::Death, HOUR, v);
    Check(ValueAt(bot, HOUR, v) == 0.0, "edit: held at 0");
}

void TestTerms()
{
    EnthusiasmValues const v = Defaults();
    BotEnthusiasm bot = At(50.0, 0);
    NewTraits(bot, 0.0f, 0.0f, 0.0f, 0.0f, 0, v);
    Check(JoinTerms(FactsFor(bot, Colour::Yellow, false, false), v) == 0, "terms: a plain start has none");
    JoinFacts const plain = FactsFor(bot, Colour::Yellow, false, false);
    Check(Near(JoinThreshold(plain, v), 60.0f), "terms: the plain threshold 60");
    Check(JoinTerms(FactsFor(bot, Colour::Green, false, false), v) == TERM_GREEN, "terms: green");
    Check(JoinTerms(FactsFor(bot, Colour::Yellow, true, false), v) == (TERM_FACTION | TERM_HELPFULNESS),
          "terms: faction with a neutral bot's helpfulness, aggression 0 not weakened");
    JoinFacts const group = FactsFor(bot, Colour::Yellow, false, true);
    Check(group.targetAttacksFaction && JoinTerms(group, v) == (TERM_FACTION | TERM_HELPFULNESS | TERM_GROUP),
          "terms: a group member's attacker also attacks the faction");
    bot.nearGraveyard = true;
    bot.balance = 0.0f;
    Check(JoinTerms(FactsFor(bot, Colour::Yellow, false, false), v) == (TERM_GRAVEYARD | TERM_BALANCE),
          "terms: graveyard and balance");
    JoinFacts defending = FactsFor(bot, Colour::Yellow, true, false);
    defending.defendsTown = true;
    Check(JoinTerms(defending, v) == (TERM_FACTION | TERM_HELPFULNESS | TERM_BALANCE),
          "terms: no graveyard row in the defence of a town");
    // The grudge (WP62): the row for a killer still known, for no other target, and for the scan's lowest threshold
    BotEnthusiasm grudging = At(50.0, 0);
    NewTraits(grudging, 0.0f, 0.0f, 0.0f, 0.0f, 0, v);
    float const unremembering = grudging.lowestJoin;
    NoteKiller(grudging, 7, 1000, v);
    Check(Near(grudging.lowestJoin, unremembering - 20.0f), "grudge: the lowest threshold follows the kill at once");
    JoinFacts const stranger = FactsFor(grudging, Colour::Yellow, false, false, 8, 1001);
    JoinFacts const killer = FactsFor(grudging, Colour::Yellow, false, false, 7, 1001);
    Check(JoinTerms(stranger, v) == 0 && Near(JoinThreshold(stranger, v), 60.0f), "grudge: not for a stranger");
    Check(JoinTerms(killer, v) == TERM_GRUDGE && Near(JoinThreshold(killer, v), 40.0f), "grudge: 20 lower");
    Check(!FactsFor(grudging, Colour::Yellow, false, false, 7, 1000 + PvpKeep::KILLER_SECONDS).killedBot,
          "grudge: ends with the memory");
    // The decision itself: at 50, its own flag up, it passes a stranger and begins a fight with its killer
    NewView(grudging, false, 0, v);
    auto const begins = [&](JoinFacts const& facts)
    {
        Entering entering;
        entering.facts = facts;
        Judge(entering, grudging, 0, true, v);
        return entering.enters && entering.pays;
    };
    Check(!begins(stranger) && begins(killer), "grudge: it begins a fight with its killer where it passes a stranger");
    NewTraits(grudging, -1.0f, 0.0f, 0.0f, 0.0f, 0, v);
    JoinFacts const peaceful = FactsFor(grudging, Colour::Yellow, false, false, 7, 1001);
    Check(JoinTerms(peaceful, v) == 0 && Near(JoinThreshold(peaceful, v), 100.0f),
          "grudge: a bot that never starts does not start on its killer");
    BotEnthusiasm holder = At(50.0, 0);
    holder.atObjective = true;
    NewTraits(holder, 0.0f, 0.0f, 0.0f, 0.0f, 0, v);
    JoinFacts const holding = FactsFor(holder, Colour::Yellow, false, false);
    Check(JoinTerms(holding, v) == TERM_OBJECTIVE && Near(JoinThreshold(holding, v), 40.0f) &&
              Near(holder.lowestJoin, LowestJoinThreshold(0.0f, 0.0f, v, true)),
          "terms: at an objective it wants to hold");
    SetObjective(holder, false, v);
    Check(!holder.atObjective && Near(holder.lowestJoin, LowestJoinThreshold(0.0f, 0.0f, v)),
          "terms: the objective left, its lowest threshold follows at once");
    BotEnthusiasm peaceable = At(100.0, 0);
    NewTraits(peaceable, -1.0f, 0.0f, -1.0f, 0.0f, 0, v);
    Check(JoinTerms(FactsFor(peaceable, Colour::Green, false, false), v) == 0 &&
              !Enters(100.0, JoinThreshold(FactsFor(peaceable, Colour::Yellow, false, false), v), peaceable.flee, v),
          "terms: Aggression -1 never starts and applies no terms");
    JoinFacts const helping = FactsFor(peaceable, Colour::Yellow, true, false);
    Check(JoinTerms(helping, v) == (TERM_FACTION | TERM_WEAK_AGGRESSION) &&
              Near(JoinThreshold(helping, v), 70.0f - 30.0f) && Enters(41.0, JoinThreshold(helping, v), 15.0f, v),
          "terms: Aggression -1 joins its faction's fight at the weakened term (least helpful: no helpfulness)");
    // Each term's bit is on exactly when its fact changes the threshold
    for (int mask = 0; mask < 32; ++mask)
    {
        BotEnthusiasm any = At(50.0, 0);
        NewTraits(any, 0.5f, 0.0f, 0.5f, 0.0f, 0, v);
        any.nearGraveyard = (mask & 8) != 0;
        any.balance = (mask & 16) ? 0.9f : EVEN_BALANCE;
        JoinFacts const facts =
            FactsFor(any, (mask & 1) ? Colour::Green : Colour::Yellow, (mask & 2) != 0, (mask & 4) != 0);
        uint32_t const terms = JoinTerms(facts, v);
        JoinFacts off = facts;
        off.colour = Colour::Yellow;
        bool const greenOk = ((terms & TERM_GREEN) != 0) == (JoinThreshold(off, v) != JoinThreshold(facts, v));
        off = facts;
        off.nearGraveyard = false;
        bool const graveOk = ((terms & TERM_GRAVEYARD) != 0) == (JoinThreshold(off, v) != JoinThreshold(facts, v));
        off = facts;
        off.balance = EVEN_BALANCE;
        bool const balanceOk = ((terms & TERM_BALANCE) != 0) == (JoinThreshold(off, v) != JoinThreshold(facts, v));
        bool const ongoingOk = ((terms & TERM_WEAK_AGGRESSION) != 0) == FightOngoing(facts);
        Check(greenOk && graveOk && balanceOk && ongoingOk, "terms: bits match the rows, case " + std::to_string(mask));
    }
}
BotEnthusiasm Engaged(double value, float caution, uint32_t nowMs, EnthusiasmValues const& v)
{
    BotEnthusiasm bot = At(value, nowMs);
    NewTraits(bot, 0.0f, caution, 0.0f, 0.0f, nowMs, v);
    Observe(bot, true, nowMs, v);
    return bot;
}

// Flagged first: a bot chasing a runner out of reach has no combat references, yet holding it as its victim keeps it
// engaged, so it drains, leaves once below its flee threshold and does not take the runner up again
void TestChase()
{
    EnthusiasmValues const v = Defaults();
    Check(IsFoe(true, false, false) && IsFoe(false, true, false) && IsFoe(true, true, false),
          "foe: an enemy, and anybody where all fight all");
    Check(!IsFoe(false, false, false) && !IsFoe(true, false, true) && !IsFoe(false, true, true),
          "foe: not one of its own side after a duel, nor an opponent in one of either side");
    Check(EngagedBy(true, false, true) && EngagedBy(true, true, false) && !EngagedBy(true, false, false) &&
              !EngagedBy(false, true, true),
          "engaged: PvP combat or a held enemy player, open world only");
    BotEnthusiasm bot = At(18.0, 0);  // flee 15, 3 above
    NewTraits(bot, 0.0f, 0.0f, 0.0f, 0.0f, 0, v);
    Check(Observe(bot, EngagedBy(true, false, true), 0, v) && bot.engaged, "chase: holding the runner engages it");
    Check(!Leaves(bot, ValueAt(bot, 8 * SECOND, v), true, true), "chase: above the threshold, it chases");
    double const later = ValueAt(bot, 10 * SECOND, v);
    Check(later < 15.0 && Leaves(bot, later, true, true), "chase: drained below the flee threshold, it leaves");
    SetPick(bot, 42, 9 * SECOND);  // a scan while engaged opened a new pick
    Check(InOwnFight(bot, 10 * SECOND), "own fight: while the bot is engaged");
    MarkLeft(bot, false, 10 * SECOND);
    Check(!InOwnFight(bot, 10 * SECOND), "own fight: not after it left it");
    Check(!IsPick(bot, 42, 10 * SECOND) && bot.pickGuid == 0, "chase: leaving ends the pick");
    Check(bot.left && !bot.attacked && bot.leftMs == 10 * SECOND && !FleesNow(bot),
          "chase: not attacked, it resumes (no flight)");
    Check(!Leaves(bot, ValueAt(bot, 11 * SECOND, v), true, true), "chase: once per engaged episode");
    Check(LeftAloneBy(bot, false), "chase: the runner that does not attack it is left alone");
    // The target dropped: nothing holds it engaged; the edge clears the leave
    Check(Observe(bot, EngagedBy(true, false, false), 12 * SECOND, v) && !bot.engaged && !bot.left,
          "chase: the disengaged edge clears the leave");
    Check(!Enters(ValueAt(bot, 13 * SECOND, v), LowestJoinThreshold(0.0f, 0.0f, v), bot.fleeNow, v) &&
              SkipsScan(bot, 13 * SECOND, v),
          "chase: a left bot is not re-picked by the scan (below its flee threshold)");
}

// The bot that wants to leave goes when it gets away, or once it has waited for that long enough
void TestLeavesNow()
{
    BotEnthusiasm bot;
    bool const chased = HasChance({0.3f, 0.9f, 1, 0, false, false});
    bool const away = HasChance({0.3f, 0.9f, 1, 0, false, true});
    Check(!LeavesNow(bot, false, away, SECOND), "leaves now: not a bot that does not want to");
    Check(LeavesNow(bot, true, away, 2 * SECOND), "leaves now: at once when it gets away");
    bot = BotEnthusiasm();
    Check(!LeavesNow(bot, true, chased, 2 * SECOND) && !LeavesNow(bot, true, chased, 1 * SECOND + LEAVE_WAIT_MS),
          "leaves now: it fights on while it does not get away");
    Check(LeavesNow(bot, true, away, 20 * SECOND), "leaves now: as soon as it does");
    Check(LeavesNow(bot, true, chased, 2 * SECOND + LEAVE_WAIT_MS), "leaves now: the wait ends");
    Check(!LeavesNow(bot, false, chased, 3 * SECOND + LEAVE_WAIT_MS) &&
              !LeavesNow(bot, true, chased, 4 * SECOND + LEAVE_WAIT_MS),
          "leaves now: a new wish waits anew");
    EnthusiasmValues const v = Defaults();
    bot = Engaged(10.0, 0.0f, 0, v);
    LeavesNow(bot, true, chased, SECOND);
    Observe(bot, false, 2 * SECOND, v);
    Observe(bot, true, 60 * SECOND, v);
    Check(!LeavesNow(bot, true, chased, 61 * SECOND), "leaves now: the wait does not outlast its fight");
}

// Flagged first: two bots that take no damage both drain; the first to leave (its wait is over, LeavesNow) is still
// attacked and flees, the second leaves too, and then neither attacks or takes up the other
void TestStalemate()
{
    EnthusiasmValues const v = Defaults();
    BotEnthusiasm a = Engaged(17.0, 0.0f, 0, v);
    BotEnthusiasm b = Engaged(20.0, 0.0f, 0, v);
    uint32_t const aLeaves = 7 * SECOND;  // 17 - 20 x 7/60 = 14.67
    Check(Leaves(a, ValueAt(a, aLeaves, v), true, true) && !Leaves(b, ValueAt(b, aLeaves, v), true, true),
          "stalemate: the lower one leaves first");
    MarkLeft(a, true, aLeaves);  // b still attacks it
    Check(FleesNow(a) && !LeftAloneBy(a, true), "stalemate: attacked, it flees and still answers b");
    uint32_t const bLeaves = 16 * SECOND;  // 20 - 5.33 = 14.67
    Check(Leaves(b, ValueAt(b, bLeaves, v), true, true), "stalemate: the other one leaves at its threshold");
    MarkLeft(b, false, bLeaves);  // a dropped its target at its leave
    a.attacked = false;           // b dropped its target: the next refresh reads no attacker
    Check(!FleesNow(a) && !FleesNow(b) && LeftAloneBy(a, false) && LeftAloneBy(b, false),
          "stalemate: neither attacks, each leaves the other alone");
    Observe(a, false, bLeaves + 5 * SECOND, v);
    Observe(b, false, bLeaves + 5 * SECOND, v);
    float const lowestJoin = LowestJoinThreshold(0.0f, 0.0f, v);
    Check(!Enters(ValueAt(a, bLeaves + 25 * SECOND, v), lowestJoin, a.fleeNow, v) &&
              !Enters(ValueAt(b, bLeaves + 25 * SECOND, v), lowestJoin, b.fleeNow, v),
          "stalemate: 20 s later neither enters on the other again");
}

void TestLeave()
{
    EnthusiasmValues const v = Defaults();
    BotEnthusiasm bot = Engaged(10.0, 0.0f, 0, v);
    Check(Leaves(bot, 10.0, true, true), "leave: engaged below the flee threshold");
    Check(!Leaves(bot, 10.0, false, true), "leave: not dead");
    Check(!Leaves(bot, 10.0, true, false), "leave: not a bot that does not start by the rules");
    Check(!Leaves(bot, 15.0, true, true), "leave: at the threshold it stays (MustLeave is strict)");
    // Losing: the leave's threshold rises, the entering one stays, and the bot has had enough of it
    BotEnthusiasm loser = Engaged(80.0, 0.0f, 0, v);
    Check(!Leaves(loser, 80.0, true, true, LeaveThreshold(loser, 0.5f, v)) &&
              Leaves(loser, 80.0, true, true, LeaveThreshold(loser, 1.0f, v)) && Near(loser.fleeNow, 15.0f),
          "leave: a fight as good as lost is left at an enthusiasm that would go on in an open one");
    SettleLeave(loser, 80.0, 0);
    MarkLeft(loser, true, 0);
    Check(Near(ValueAt(loser, 0, v), 15.0) && !Enters(ValueAt(loser, 0, v), -10.0f, loser.fleeNow, v),
          "leave: after it the bot enters no fight");
    BotEnthusiasm drained = Engaged(10.0, 0.0f, 0, v);
    SettleLeave(drained, 10.0, 0);
    Check(Near(ValueAt(drained, 0, v), 10.0), "leave: a drained bot keeps what it has");
    // The real master's guard, every way: only a bot with no real master, engaged and below its flee threshold leaves
    for (int flags = 0; flags < 8; ++flags)
    {
        BotEnthusiasm probe = Engaged(10.0, 0.0f, 0, v);
        probe.realMaster = (flags & 1) != 0;
        probe.engaged = (flags & 2) != 0;
        double const value = (flags & 4) != 0 ? 10.0 : 20.0;
        bool const expected = !probe.realMaster && probe.engaged && value < probe.fleeNow;
        Check(Leaves(probe, value, true, true) == expected,
              "leave: real master " + std::to_string(flags & 1) + ", engaged " + std::to_string((flags >> 1) & 1) +
                  ", below the flee threshold " + std::to_string((flags >> 2) & 1) +
                  (expected ? ": it leaves" : ": it stays"));
    }
    bot.realMaster = true;
    Check(!Leaves(bot, 10.0, true, true), "leave: a bot with a real master never leaves");
    bot.realMaster = false;
    BotEnthusiasm idle = At(10.0, 0);
    NewTraits(idle, 0.0f, 0.0f, 0.0f, 0.0f, 0, v);
    Check(!Leaves(idle, 10.0, true, true), "leave: not engaged, nothing to leave");
    MarkLeft(bot, true, SECOND);
    Check(bot.left && FleesNow(bot) && !Leaves(bot, 0.0, true, true), "leave: attacked it flees; once per episode");
    Check(LeftAloneBy(bot, false) && !LeftAloneBy(bot, true) && !LeftAloneBy(idle, false),
          "leave: left alone exactly who does not attack a bot that left");
    BotEnthusiasm wayless;
    NoWay::Leave(wayless.noWay, 7, 0);
    Check(LeftForNoWay(wayless, 7, SECOND) && !LeftForNoWay(wayless, 8, SECOND) &&
              !LeftForNoWay(wayless, 7, NoWay::ALONE_MS),
          "no way: that player alone, for a while");
    wayless.realMaster = true;
    Check(!LeftForNoWay(wayless, 7, SECOND), "no way: a real master's bot takes its master's targets still");
    Check(!Observe(bot, true, 2 * SECOND, v) && bot.left, "leave: no edge, the leave holds");
    Check(Observe(bot, false, 3 * SECOND, v) && !bot.left && !bot.attacked && !FleesNow(bot),
          "leave: the disengaged edge clears it");
    Observe(bot, true, 4 * SECOND, v);
    Check(Leaves(bot, ValueAt(bot, 4 * SECOND, v), true, true), "leave: a new engaged episode checks again");
    // An edit while left does not undo the leave
    MarkLeft(bot, false, 4 * SECOND);
    EditBy(bot, EditCause::GroupDeath, 5 * SECOND, v);
    Check(bot.left, "leave: an edit leaves the leave alone");
    // A flee threshold of 0 or below never fires: the value stops at 0
    BotEnthusiasm daring = Engaged(0.0, -1.0f, 0, v);
    Check(Near(daring.fleeNow, -5.0f) && !Leaves(daring, ValueAt(daring, HOUR, v), true, true),
          "leave: Caution -1 (threshold -5) never leaves");
    BotEnthusiasm held = Engaged(0.0, 0.0f, 0, v);
    NewGroup(held, GroupHold{true, false}, 0, v);
    Check(Near(held.fleeNow, 0.0f) && !Leaves(held, ValueAt(held, HOUR, v), true, true),
          "leave: Caution 0 with the group hold (threshold 0) never leaves");
}

// WP38a: the leave edge (CheckLeave: MarkLeft, then the pet set passive) keeps the pet's react state, and Refresh
// gives it back once after the disengaged edge, never while the leave holds or on the engaged edge
void TestPetReact()
{
    EnthusiasmValues const v = Defaults();
    constexpr uint8_t PASSIVE = 0;  // ReactStates
    constexpr uint8_t DEFENSIVE = 1;
    constexpr uint8_t AGGRESSIVE = 2;
    BotEnthusiasm bot = Engaged(10.0, 0.0f, 0, v);
    Check(bot.petReact == NO_PET_REACT && RestoredPetReact(bot) == NO_PET_REACT, "pet: nothing saved before a leave");
    SetPick(bot, 42, 0);
    MarkLeft(bot, false, SECOND);
    SavePetReact(bot, DEFENSIVE);
    Check(bot.left && bot.pickGuid == 0 && bot.petReact == DEFENSIVE,
          "pet: the leave edge ends the pick and keeps the pet's react state");
    SavePetReact(bot, PASSIVE);  // the pet is passive by then
    Check(bot.petReact == DEFENSIVE, "pet: a second save before the restore keeps the first state");
    Check(RestoredPetReact(bot) == NO_PET_REACT && bot.petReact == DEFENSIVE, "pet: nothing given back while left");
    Check(!Observe(bot, true, 2 * SECOND, v) && RestoredPetReact(bot) == NO_PET_REACT && bot.petReact == DEFENSIVE,
          "pet: no edge, the pet stays passive");
    Check(Observe(bot, false, 3 * SECOND, v) && RestoredPetReact(bot) == DEFENSIVE,
          "pet: the disengaged edge gives the state back");
    Check(RestoredPetReact(bot) == NO_PET_REACT && bot.petReact == NO_PET_REACT, "pet: the state is given back once");
    // A new episode: its engaged edge gives nothing back, its leave saves the state it finds
    Check(Observe(bot, true, 4 * SECOND, v) && RestoredPetReact(bot) == NO_PET_REACT,
          "pet: the engaged edge gives nothing back");
    MarkLeft(bot, true, 5 * SECOND);
    SavePetReact(bot, AGGRESSIVE);
    Check(RestoredPetReact(bot) == NO_PET_REACT, "pet: a fleeing bot's pet stays passive");
    Observe(bot, false, 6 * SECOND, v);
    Check(RestoredPetReact(bot) == AGGRESSIVE, "pet: the next leave keeps the state it found");
    // A bot without a pet at its leave saves nothing: nothing to give back
    BotEnthusiasm lone = Engaged(10.0, 0.0f, 0, v);
    MarkLeft(lone, false, SECOND);
    Observe(lone, false, 2 * SECOND, v);
    Check(RestoredPetReact(lone) == NO_PET_REACT, "pet: no pet at the leave, nothing given back");
    // A stance nobody ordered (a new pet's default) waits for the fight's end
    BotEnthusiasm held = Engaged(10.0, 0.0f, 0, v);
    Check(!PetStaysBack(held, DEFENSIVE) && held.petReact == NO_PET_REACT, "pet: before a leave a stance is set");
    MarkLeft(held, true, SECOND);
    SavePetReact(held, AGGRESSIVE);
    Check(PetStaysBack(held, DEFENSIVE) && held.petReact == AGGRESSIVE,
          "pet: a stance during the leave waits, the saved one stays");
    Observe(held, false, 2 * SECOND, v);
    Check(RestoredPetReact(held) == AGGRESSIVE && !PetStaysBack(held, DEFENSIVE), "pet: and nothing waits after it");
    MarkLeft(lone, false, 3 * SECOND);
    Check(PetStaysBack(lone, DEFENSIVE), "pet: one summoned during the leave is held back too");
    lone.left = false;
    Check(RestoredPetReact(lone) == DEFENSIVE, "pet: and gets the default stance when the fight is over");
    // The leave dismisses guardians only: the pet (a guardian too) goes passive, a totem or companion stays
    Check(DismissedAtLeave(true, false, false), "pet: the leave dismisses a guardian");
    Check(!DismissedAtLeave(true, true, false), "pet: the leave keeps the pet");
    Check(DismissedAtLeave(false, false, true), "pet: the leave dismisses a fire totem");
    Check(!DismissedAtLeave(false, false, false), "pet: the leave keeps another totem or a companion");
}

void TestGroup()
{
    EnthusiasmValues const v = Defaults();
    GroupMember member;
    member.alive = true;
    member.engaged = true;
    member.yards = 40.0f;
    Check(GroupMemberHolds(member, v), "group: a living engaged member within 40 yd holds");
    member.yards = 40.5f;
    Check(!GroupMemberHolds(member, v), "group: farther than 40 yd it does not");
    member.yards = 10.0f;
    member.alive = false;
    Check(!GroupMemberHolds(member, v), "group: a dead member does not (its death ends the hold at once)");
    member.alive = true;
    member.engaged = false;
    Check(!GroupMemberHolds(member, v), "group: a member whose PvP combat lapsed does not");
    // The bot stays while its member fights, and leaves once the hold fades
    BotEnthusiasm bot = Engaged(8.0, 0.0f, 0, v);
    Check(Near(bot.flee, 15.0f) && Near(bot.fleeLowest, 0.0f) && Near(bot.fleeNow, 15.0f),
          "group: plain 15, held 0, now plain");
    NewGroup(bot, GroupHold{true, false}, 0, v);
    Check(Near(bot.fleeNow, 0.0f) && !Leaves(bot, 8.0, true, true), "group: held, below the plain threshold it stays");
    float const lowestJoin = LowestJoinThreshold(0.0f, 0.0f, v);
    Check(Enters(8.0, lowestJoin, bot.fleeNow, v) && !Enters(8.0, lowestJoin, bot.flee, v),
          "group: the entering check uses the threshold as it holds now");
    NewGroup(bot, GroupHold{false, false}, SECOND, v);
    Check(Near(bot.fleeNow, 15.0f) && Leaves(bot, 8.0, true, true), "group: the hold faded, it leaves");
    // Open-world fights VW8: the bot stays in a person's fight, whatever is left of its value, until the person is out
    // of it, dead or away; a bot of the group holds by the threshold alone
    BotEnthusiasm companion = Engaged(8.0, 0.0f, 0, v);
    NewTraits(companion, 0.0f, 1.0f, 0.0f, 0.0f, 0, v);
    GroupMember friendBot{true, 10.0f, true, false};
    GroupMember person{true, 10.0f, true, true};
    auto const holdOf = [&v](GroupMember const& first, GroupMember const& second)
    {
        GroupHold hold;
        hold.Add(first, v);
        hold.Add(second, v);
        return hold;
    };
    NewGroup(companion, holdOf(friendBot, person), 0, v);
    Check(!Leaves(companion, 0.0, true, true), "person: the bot stays in the person's fight");
    NewGroup(companion, holdOf(friendBot, {false, 10.0f, true, true}), 0, v);
    Check(companion.groupEngaged && Leaves(companion, 8.0, true, true), "person: dead, the bot may leave");
    NewGroup(companion, holdOf({true, 40.5f, true, true}, friendBot), 0, v);
    Check(companion.groupEngaged && Leaves(companion, 8.0, true, true), "person: away, the bot may leave");
    NewGroup(companion, holdOf({true, 10.0f, false, true}, friendBot), 0, v);
    Check(companion.groupEngaged && Leaves(companion, 8.0, true, true), "person: out of the fight, the bot may leave");
    // A trait change keeps the hold
    NewGroup(bot, GroupHold{true, false}, 2 * SECOND, v);
    NewTraits(bot, 0.0f, 1.0f, 0.0f, 0.0f, 0, v);
    Check(Near(bot.flee, 35.0f) && Near(bot.fleeNow, 20.0f), "group: new traits keep the cached hold");
}

// AW44: of all 128 combinations of the facts, exactly one refuses the player; WP59: whom the bot's own choice allows
void TestTake()
{
    int refused = 0;
    for (int bits = 0; bits < 128; ++bits)
    {
        TakeFacts facts;
        facts.pvpRealm = bits & 1;
        facts.openWorld = bits & 2;
        facts.battleground = bits & 4;
        facts.duel = bits & 8;
        facts.fightsBot = bits & 16;
        facts.fightsGroup = bits & 32;
        facts.chosen = bits & 64;
        bool const expected = bits != 2;  // only the open world: a normal realm, no duel, nobody fought
        Check(MayTakePlayer(facts) == expected, "take: facts " + std::to_string(bits));
        refused += MayTakePlayer(facts) ? 0 : 1;
    }
    Check(refused == 1, "take: refused in exactly one case");
    // A pet only with the player the bot entered on: no check of its own follows for it
    for (int bits = 0; bits < 32; ++bits)
    {
        ChoiceFacts facts;
        facts.on = bits & 1;
        facts.willing = bits & 2;
        facts.entered = bits & 4;
        facts.attacksFaction = bits & 8;
        facts.pet = bits & 16;
        Check(Chosen(facts) == ((bits & 1) && (bits & (facts.pet ? 4 : 14))), "choice: facts " + std::to_string(bits));
    }
}

// WP59: the person of the group, near or in another part of the map, in a fight or not; its flag; and the company of a
// person who is elsewhere
void TestCompany()
{
    EnthusiasmValues const v = Defaults();
    GroupMember const friendBot{true, 10.0f, true, false, true};
    for (bool const alive : {false, true})
        for (bool const engaged : {false, true})
            for (bool const flagged : {false, true})
                for (float const yards : {10.0f, 900.0f})
                {
                    GroupHold hold;
                    hold.Add(friendBot, v);
                    Check(!hold.personHere && !hold.personFlagged && !hold.Full(), "company: a bot is no person");
                    hold.Add({alive, yards, engaged, true, flagged}, v);
                    bool const holds = alive && engaged && yards <= v.groupHoldYards;
                    Check(hold.personHere && hold.personFlagged == flagged && hold.person == holds &&
                              hold.Full() == (holds && flagged),
                          "company: the person's flag counts wherever it is on the map, its fight only near");
                    BotEnthusiasm bot = At(50.0, 0);
                    NewGroup(bot, hold, 0, v);
                    Check(InCompany(bot) && bot.personFlagged == flagged, "company: cached with the group read");
                }
    GroupHold raid;
    raid.Add({true, 10.0f, true, true, true, true}, v);
    Check(raid.person && !raid.personHere && !raid.personFlagged,
          "company: a person in a battleground's raid is no company, its fight still holds");
    BotEnthusiasm bot = At(50.0, 0);
    Check(!InCompany(bot), "company: none without a person");
    bot.personsGroup = true;
    Check(InCompany(bot) && !bot.personFlagged, "company: a person's group while the person is elsewhere");
    NewGroup(bot, {}, 0, v);
    Check(InCompany(bot), "company: the group read leaves it to the context");
}

// WP59: what a start counts with
void TestStartValue()
{
    EnthusiasmValues const v = Defaults();
    JoinFacts start;  // threshold 60, the flee floor 21.67, the cost 5
    JoinFacts join;
    join.targetAttacksFaction = true;
    auto const enters = [&v](BotEnthusiasm const& bot, JoinFacts const& facts, uint32_t nowMs, bool choice)
    {
        Entering entering;
        entering.facts = facts;
        Judge(entering, bot, nowMs, choice, v);
        return entering;
    };

    // A bot that logs in beside an enemy: no start whatever its value, but a join
    BotEnthusiasm login = At(90.0, 0);
    NewTraits(login, 0.0f, 0.0f, 0.0f, 0.0f, 0, v);
    Check(Near(login.line, 60.0f), "start value: the line comes with the traits");
    NewView(login, true, SECOND, v);
    Check(!login.startKnown && !enters(login, start, SECOND, true).enters && enters(login, join, SECOND, true).enters,
          "start value: at login beside an enemy it joins and starts nothing");
    Check(!enters(login, start, 8 * HOUR, true).enters, "start value: nor after hours beside it");
    Check(enters(login, start, SECOND, false).enters, "start value: with the switch off the value now decides");
    NewView(login, false, 9 * HOUR, v);
    NewView(login, true, 9 * HOUR + SECOND, v);
    Entering const met = enters(login, start, 9 * HOUR + SECOND, true);
    Check(met.enters && met.pays && Near(met.join, 60.0f) && Near(met.value, 100.0),
          "start value: once no enemy was in view it starts on the next one, at the start's cost");

    // Recovery beside the enemy starts nothing; the enemy gone and back does
    BotEnthusiasm low = At(55.0, 0);
    NewTraits(low, 0.0f, 0.0f, 0.0f, 0.0f, 0, v);
    NewView(low, false, 0, v);
    NewView(low, true, SECOND, v);
    Check(
        ValueAt(low, HOUR, v) > 60.0 && !enters(low, start, HOUR, true).enters && enters(low, join, HOUR, true).enters,
        "start value: risen over the line beside an enemy it joins and starts nothing");
    NewView(low, false, HOUR, v);
    Check(enters(low, start, HOUR + SECOND, true).enters, "start value: risen before the next enemy it starts");

    // A fight beside a watching enemy: what it took stays taken until no enemy is in view
    BotEnthusiasm tired = At(80.0, 0);
    NewTraits(tired, 0.0f, 0.0f, 0.0f, 0.0f, 0, v);
    NewView(tired, false, 0, v);
    Observe(tired, true, 0, v);
    Observe(tired, false, 90 * SECOND, v);  // 30 points
    Check(Near(StartValueAt(tired, 90 * SECOND, v), 50.0) && Near(StartValueAt(tired, 2 * HOUR, v), 50.0) &&
              !enters(tired, start, 2 * HOUR, true).enters && Near(ValueAt(tired, 2 * HOUR, v), 79.625),
          "start value: a fight lowers it for as long as an enemy stays in view");
    EditBy(tired, EditCause::Death, 2 * HOUR, v);
    Check(Near(StartValueAt(tired, 2 * HOUR, v), 29.625), "start value: a death lowers it too");

    // The cost of a start may take the choice back; the open pick holds the fight
    BotEnthusiasm edge = At(62.0, 0);
    NewTraits(edge, 0.0f, 0.0f, 0.0f, 0.0f, 0, v);
    NewView(edge, false, 0, v);
    PickNote const note = NotePick(edge, 42, 0, v, [&] { return enters(edge, start, 0, true); });
    DropFacts drop;
    drop.value = ValueAt(edge, 0, v);
    drop.line = edge.line;
    Check(note.charged && DropsWilling(drop) && IsPick(edge, 42, SECOND) &&
              Chosen({true, false, IsPick(edge, 42, SECOND), false}),
          "start value: the cost takes the choice back, the entered enemy stays chosen");
}

// WP59, no start by the clock: a bot through random time, views, fights, balances, deaths and setting out. At every
// tick the value a start counts with is the lowest since the last view without an enemy, by an own record of it; and a
// start that is allowed was allowed then too, by a choice made before the enemy came
void TestNoStartByTheClock()
{
    EnthusiasmValues const v = Defaults();
    constexpr int RUNS = 400;
    constexpr int TICKS = 1500;
    int starts = 0;
    int byClock = 0;  // the value now alone would have allowed it
    int raises = 0;
    int drops = 0;
    int wrongValue = 0;
    int rose = 0;
    int fromClock = 0;
    int lateChoice = 0;
    for (int run = 0; run < RUNS; ++run)
    {
        std::mt19937 random(static_cast<uint32_t>(run + 1));
        auto const chance = [&random](int of) { return random() % static_cast<uint32_t>(of) == 0; };
        auto const unit = [&random] { return static_cast<float>(random() % 2001) / 1000.0f - 1.0f; };
        uint32_t nowMs = 0xFFFFFFFFu - static_cast<uint32_t>(random() % HOUR);  // the clock wraps in many runs
        BotEnthusiasm bot = At(random() % 101, nowMs);
        NewTraits(bot, unit(), unit(), unit(), unit(), nowMs, v);
        double const margin = run % 3 * 10.0;
        bool willing = false;
        bool enemy = chance(2);  // logged in beside one
        bool cleared = false;
        double lowest = 0.0;       // own record since the last view without an enemy
        double atClear = 0.0;      // the value in that view
        double lastStart = 0.0;    // StartValueAt one tick ago
        bool chosenClear = false;  // the choice was made in or before that view
        for (int tick = 0; tick < TICKS; ++tick)
        {
            nowMs += SECOND + random() % (!bot.engaged && chance(40) ? 40 * MINUTE : 2 * SECOND);
            if (chance(60))
                enemy = !enemy;
            if (cleared)
                lowest = std::min(lowest, ValueAt(bot, nowMs, v));
            if (chance(bot.engaged ? 8 : 80))
            {
                Observe(bot, !bot.engaged, nowMs, v);
                if (bot.engaged)
                    enemy = true;
            }
            if (chance(8))
                NewBalance(bot, static_cast<float>(random() % 101) / 100.0f, chance(10), nowMs, v);
            DropFacts drop;
            if (bot.engaged && chance(60))
            {
                EditBy(bot, EditCause::Death, nowMs, v);
                drop.killedByPlayer = true;
            }
            if (cleared)
                lowest = std::min(lowest, ValueAt(bot, nowMs, v));
            bool viewed = false;
            if (chance(2))
            {
                NewView(bot, enemy, nowMs, v);
                viewed = !enemy;
            }
            if (viewed)
            {
                cleared = true;
                lowest = atClear = ValueAt(bot, nowMs, v);
                chosenClear = willing;
            }
            // Setting out: the look around is the enemy itself
            RaiseFacts raise;
            raise.setsOut = chance(10);
            raise.inCombat = bot.engaged;
            raise.enemyInView = enemy;
            raise.value = ValueAt(bot, nowMs, v);
            raise.line = bot.line;
            raise.margin = margin;
            if (!willing && RaisesWilling(raise))
            {
                NewView(bot, false, nowMs, v);
                willing = chosenClear = cleared = true;
                lowest = atClear = ValueAt(bot, nowMs, v);
                viewed = true;
                ++raises;
            }
            double const counts = StartValueAt(bot, nowMs, v);
            wrongValue += cleared ? !(std::fabs(counts - lowest) < 1e-6) : std::isfinite(counts);
            rose += tick && !viewed && counts > lastStart + 1e-9;
            lastStart = counts;

            drop.value = ValueAt(bot, nowMs, v);
            drop.line = bot.line;
            if (willing && DropsWilling(drop))
            {
                willing = false;
                ++drops;
            }
            if (!enemy || bot.engaged)
                continue;
            Entering entering;
            entering.facts = FactsFor(bot, chance(3) ? Colour::Green : Colour::Yellow, false, false);
            Judge(entering, bot, nowMs, true, v);
            byClock += !entering.enters && Enters(entering.value, entering.join, bot.fleeNow, v, entering.pays);
            if (!entering.enters || !willing)
                continue;
            ++starts;
            fromClock += !cleared || !Enters(atClear, entering.join, bot.fleeNow, v, entering.pays);
            lateChoice += !chosenClear;
            EditBy(bot, EditCause::Start, nowMs, v);
            Observe(bot, true, nowMs, v);
            lowest = std::min(lowest, ValueAt(bot, nowMs, v));
            lastStart = StartValueAt(bot, nowMs, v);
        }
    }
    std::printf(
        "no start by the clock: %d runs, %d raises, %d drops, %d starts, %d starts refused that the value now "
        "allowed\n",
        RUNS, raises, drops, starts, byClock);
    Check(starts > 100 && byClock > 100 && raises > 100 && drops > 100, "clock: the search exercises both sides");
    Check(wrongValue == 0, "clock: the start's value is the lowest since no enemy was in view (" +
                               std::to_string(wrongValue) + " ticks off)");
    Check(rose == 0, "clock: it never rises while an enemy is in view (" + std::to_string(rose) + ")");
    Check(fromClock == 0, "clock: every start was allowed before the enemy came (" + std::to_string(fromClock) + ")");
    Check(lateChoice == 0,
          "clock: every start's choice was made before the enemy came (" + std::to_string(lateChoice) + ")");
}

// Who starts by the rules and whose engaged edges are tracked (PvpTest's forced fighters too); the pet's call-off; the
// reach test; the nearest graveyard (ported from WP4-WP6's wiring selftest)
void TestPlaces()
{
    BotPlace place;
    place.persistent = true;
    place.openWorld = true;
    Check(StartsByRules(place) && TracksEngaged(place), "a persistent bot in the open world starts by the rules");
    place.forced = true;
    Check(!StartsByRules(place) && TracksEngaged(place), "a PvpTest fighter keeps today's path, its edges tracked");
    place.forced = false;
    place.battleground = true;
    Check(!StartsByRules(place) && !TracksEngaged(place), "a battleground or arena keeps today's path");
    place.battleground = false;
    place.openWorld = false;
    Check(!StartsByRules(place) && !TracksEngaged(place), "a dungeon keeps today's path");
    place.openWorld = true;
    place.persistent = false;
    Check(!StartsByRules(place) && !TracksEngaged(place), "a non-persistent bot keeps today's path");
    place.persistent = true;

    // A bot with a real master is in the rules (the place has no master term): it never starts, it joins its
    // master's fights only (MastersFight); a lone bot under the realmaster constraint has no master to join
    constexpr uint64_t MASTER = 5;
    constexpr uint64_t STRANGER = 9;
    BanFacts ban;
    ban.realMaster = true;
    ban.mastersFight = MastersFight(true, MASTER, MASTER);
    BanReason const mastersOwn = Banned(ban);
    ban.mastersFight = MastersFight(true, STRANGER, MASTER);
    BanReason const stranger = Banned(ban);
    ban.mastersFight = MastersFight(true, 0, MASTER);
    BanReason const noFight = Banned(ban);
    ban.mastersFight = MastersFight(true, STRANGER, 0);
    BanReason const lone = Banned(ban);
    ban.realMaster = false;
    ban.mastersFight = MastersFight(false, MASTER, MASTER);
    BanReason const noMaster = Banned(ban);
    Check(StartsByRules(place) && mastersOwn == BanReason::None && stranger == BanReason::RealMaster &&
              noFight == BanReason::RealMaster && lone == BanReason::RealMaster && noMaster == BanReason::None &&
              !MastersFight(false, MASTER, MASTER) && !MastersFight(true, 0, 0),
          std::string("real master: in the rules; its master's fight ") + Word(mastersOwn) + ", a stranger's " +
              Word(stranger) + ", no fight " + Word(noFight) + ", a lone bot " + Word(lone) + "; no master " +
              Word(noMaster));

    int sightAsked = 0;
    auto const seen = [&sightAsked]()
    {
        ++sightAsked;
        return true;
    };
    auto const unseen = []() { return false; };
    Check(InReach(0.0f, seen) && InReach(29.9f, seen) && InReach(-29.9f, seen),
          "an enemy in sight within the reach height is in reach, above or below");
    Check(!InReach(0.0f, unseen) && !InReach(REACH_HEIGHT_YARDS, seen) && !InReach(-31.0f, seen),
          "an enemy out of sight, or too far above or below, is out of reach");
    Check(sightAsked == 3, "the line of sight is asked only when the height passes");

    std::vector<Point> const graveyards = {{100.0f, 0.0f}, {0.0f, 30.0f}};
    Check(Near(NearestYards(graveyards, 0.0f, 0.0f), 30.0f), "the nearest graveyard's yards");
    Check(NearestYards({}, 0.0f, 0.0f) == FAR_YARDS, "a map without graveyards is far from one");
}
}  // namespace

// The values built once per config load: a second load from a changed one gives its own and
// leaves the first as it was (the published copy is never edited)
void TestConfigValues()
{
    WorldPvpConfig config;
    ConfigValues const first(config);
    config.Enthusiasm.RecoveryPerHour = 40.0f;
    ConfigValues const second(config);
    Check(Near(first.enthusiasm.recoveryPerHour, 15.0), "config values: the first load keeps the defaults");
    Check(Near(second.enthusiasm.recoveryPerHour, 40.0),
          "config values: a reload with another config gives the new rate");
}

int main()
{
    TestSeed();
    TestEdges();
    TestBalanceSettle();
    TestEnters();
    TestSkip();
    TestPickNote();
    TestEdits();
    TestTerms();
    TestChase();
    TestLeavesNow();
    TestStalemate();
    TestLeave();
    TestPetReact();
    TestGroup();
    TestPlaces();
    TestTake();
    TestCompany();
    TestStartValue();
    TestNoStartByTheClock();
    TestConfigValues();
    std::printf("fight-enthusiasm-selftest: %d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
