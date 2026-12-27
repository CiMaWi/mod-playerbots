/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the fight tally, second version (combat-foundation CFM2; src/Bot/Engine/CombatTally.h, MEASURES
// §2): a case for each share of the sort rule, the invariant that the five shares sum to the fight's length exactly in
// tenths, a fight without a tick (all idle, marked), the split at the bot's update every 50 minutes (CF.32), the
// 0.1 s rule (CF.30), getMSTime's wrap, the power gate's window, the packed rows' round trip with the mark (CF.31);
// FightActs (CFD1): its acts and swinging time, their split and short part, the row's round trip with its caps, the
// big cooldown's length and CanStop's flag table (CombatRecordRules.h).
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Bot/Engine tests/combat-tally-selftest.cpp

#include <cstdint>
#include <cstdio>
#include <string>

#include "CombatRecordRules.h"
#include "CombatTally.h"

namespace
{
using namespace CombatTally;

int passed = 0;
int failed = 0;

void Check(bool pass, std::string const& name)
{
    std::printf("%s %s\n", pass ? "PASS" : "FAIL", name.c_str());
    (pass ? passed : failed)++;
}

std::uint64_t SumTenths(Summary const& s)
{
    std::uint64_t sum = 0;
    for (std::uint64_t const t : ShareTenths(s))
        sum += t;
    return sum;
}

bool AddsUp(Summary const& s)
{
    std::uint32_t ms = 0;
    for (std::uint32_t const part : s.shareMs)
        ms += part;
    return ms == s.lengthMs && SumTenths(s) == Tenths(s.lengthMs);
}

TickFacts InReach()
{
    TickFacts f;
    f.hasTarget = true;
    f.targetInReach = true;
    return f;
}

void TestShares()
{
    // A rage user without rage: nothing ran, the target in reach, a gate unmet (or a cast failed for lack of power)
    TickFacts rage = InReach();
    rage.gateUnmet = true;
    Check(Classify(rage) == Share::Waiting, "a rage user without rage is waiting (gate)");
    TickFacts noPower = InReach();
    noPower.noPowerFailed = true;
    Check(Classify(noPower) == Share::Waiting, "a cast failed for lack of power is waiting");
    TickFacts other = rage;
    other.otherFailed = true;
    Check(Classify(other) == Share::Idle, "a gate unmet but another candidate failed otherwise is idle");

    // A caster out of range: no target in reach, a move that leaves the target out of reach, a sight failure
    TickFacts far;
    far.hasTarget = true;
    Check(Classify(far) == Share::Reach, "a caster out of range is out of reach");
    TickFacts none;
    Check(Classify(none) == Share::Reach, "no target is out of reach");
    TickFacts moving = far;
    moving.executed = true;
    moving.executedMove = true;
    Check(Classify(moving) == Share::Reach, "a move toward a target out of reach is out of reach");
    TickFacts step = InReach();
    step.executed = true;
    step.executedMove = true;
    Check(Classify(step) == Share::Acting, "a move with the target in reach is acting");
    TickFacts sight = InReach();
    sight.sightFailed = true;
    sight.gateUnmet = true;
    Check(Classify(sight) == Share::Reach, "a cast test failed for sight is out of reach before waiting");

    // A stunned bot is controlled, also when an action ran; silenced only when nothing ran
    TickFacts stunned = InReach();
    stunned.lostControl = true;
    stunned.executed = true;
    Check(Classify(stunned) == Share::Controlled, "a stunned bot is controlled");
    TickFacts dead;
    dead.dead = true;
    Check(Classify(dead) == Share::Controlled, "a dead bot is controlled");
    TickFacts silenced = InReach();
    silenced.silenced = true;
    Check(Classify(silenced) == Share::Controlled, "a silenced bot that did nothing is controlled");
    silenced.executed = true;
    Check(Classify(silenced) == Share::Acting, "a silenced bot that hit is acting");

    // A bot that could pay and did nothing is idle
    Check(Classify(InReach()) == Share::Idle, "a bot that could pay and did nothing is idle");

    // A bot in a cast is acting; the global cooldown and an action that ran too
    TickFacts casting;
    casting.casting = true;
    Check(Classify(casting) == Share::Acting, "a bot in a cast is acting");
    TickFacts gcd;
    gcd.globalCooldown = true;
    gcd.gateUnmet = true;
    Check(Classify(gcd) == Share::Acting, "the global cooldown is acting");
    TickFacts cast;
    cast.executed = true;
    Check(Classify(cast) == Share::Acting, "a cast that ran is acting");

    // CF.103: a tick on which the bot's flight or the layer's Fight moves it sorts as a move that ran
    TickFacts layer = InReach();
    layer.layerMoves = true;
    Check(Classify(layer) == Share::Acting, "the layer's move with the target in reach is acting, never idle");
    TickFacts layerGate = layer;
    layerGate.gateUnmet = true;
    Check(Classify(layerGate) == Share::Acting, "the layer's move with a gate unmet is acting, not waiting");
    TickFacts layerFar = layer;
    layerFar.targetInReach = false;
    Check(Classify(layerFar) == Share::Reach, "the layer's move with the target beyond is out of reach");
    TickFacts layerNone;
    layerNone.layerMoves = true;
    Check(Classify(layerNone) == Share::Reach, "the layer's move without a target is out of reach");
    TickFacts layerSilenced = layer;
    layerSilenced.silenced = true;
    Check(Classify(layerSilenced) == Share::Acting, "a silenced bot the layer moves is acting in reach");
    TickFacts layerStunned = layer;
    layerStunned.lostControl = true;
    Check(Classify(layerStunned) == Share::Controlled, "a stunned bot is controlled, also while the layer moves it");
    TickFacts layerDead = layer;
    layerDead.dead = true;
    Check(Classify(layerDead) == Share::Controlled, "a dead bot is controlled, also while the layer moves it");
    Check(NeedsReach(layer) && NeedsReach(layerSilenced) && !NeedsReach(layerStunned) && !NeedsReach(layerDead),
          "a distance on a tick the layer moves, none while controlled");

    // The one distance: only where the rule needs it
    Check(!NeedsReach(cast) && !NeedsReach(casting) && !NeedsReach(stunned) && !NeedsReach(gcd),
          "no distance on a tick that cast, casts, is controlled or on the global cooldown");
    Check(NeedsReach(TickFacts()) && NeedsReach(moving), "a distance on an empty tick and a move");
}

void TestFight()
{
    TickReading full;
    full.healthPct = 100;
    full.powerPct = 40;

    // Ticks of every share; the time before the first tick belongs to the first tick's share
    Fight fight;
    fight.Open(1000, 1, full, false);
    fight.Tick(1450, Share::Waiting, 1, false, full);  // 1000-1450 waiting, then 1450-2000 waiting
    TickReading hurt = full;
    hurt.healthPct = 37;
    hurt.atCap = true;
    fight.Tick(2000, Share::Acting, 2, true, hurt);       // 2000-2730 acting, at the cap
    fight.Tick(2730, Share::Reach, 1, false, full);       // 2730-3333
    fight.Tick(3333, Share::Controlled, 1, false, full);  // 3333-4001
    fight.Tick(4001, Share::Idle, 3, false, full);        // 4001-5099
    std::optional<Summary> const s = fight.Close(5099);
    Check(s && s->lengthMs == 4099, "the fight's length");
    Check(s && s->Of(Share::Waiting) == 1000 && s->Of(Share::Acting) == 730 && s->Of(Share::Reach) == 603 &&
              s->Of(Share::Controlled) == 668 && s->Of(Share::Idle) == 1098,
          "each stretch belongs to the earlier tick's share, the first to the first tick's");
    Check(s && AddsUp(*s), "the five shares sum to the length, in ms and exactly in tenths");
    Check(s && s->capMs == 730 && s->lowestHealthPct == 37 && s->maxEnemies == 3 && s->casts == 1,
          "cap time, lowest health, most enemies and casts");
    Check(s && ShareTenths(*s)[static_cast<std::size_t>(Share::Acting)] == 40 - 10 - 6 - 6 - 10,
          "acting holds the rounding rest");

    // The invariant over many odd stretches
    Fight odd;
    odd.Open(7, 1, full, true);
    std::uint32_t now = 7;
    for (std::uint32_t i = 0; i < 997; ++i)
    {
        now += 37 + (i * 7919) % 613;
        odd.Tick(now, static_cast<Share>(i % SHARE_COUNT), 1, false, full);
    }
    std::optional<Summary> const o = odd.Close(now + 99);
    Check(o && AddsUp(*o), "the invariant holds over 997 odd stretches");

    // A fight without a tick is all idle
    Fight quiet;
    quiet.Open(500, 2, full, false);
    std::optional<Summary> const q = quiet.Close(5600);
    Check(q && q->Of(Share::Idle) == 5100 && AddsUp(*q) && q->casts == 0 && q->groupSize == 2,
          "a fight without a tick is all idle");

    // getMSTime wraps
    Fight wrap;
    wrap.Open(0xFFFFFF00u, 1, full, false);
    wrap.Tick(0x00000100u, Share::Acting, 1, false, full);
    std::optional<Summary> const w = wrap.Close(0x00000300u);
    Check(w && w->lengthMs == 0x400 && w->Of(Share::Acting) == 0x400 && AddsUp(*w), "the wrap of getMSTime");

    // A repeated close and an open while open
    Fight twice;
    twice.Open(0, 1, full, false);
    twice.Open(400, 5, full, false);
    std::optional<Summary> const first = twice.Close(1000);
    Check(first && first->lengthMs == 1000 && first->groupSize == 1, "an open while open is ignored");
    Check(!twice.Close(1100) && !twice.IsOpen(), "a second close returns nothing");
    twice.Tick(1200, Share::Idle, 1, false, full);
    Check(!twice.IsOpen() && !twice.Close(1300), "a tick without a fight does nothing");
}

void TestWritten()
{
    TickReading full;
    Check(!Written(0) && !Written(99) && Written(100) && Written(101),
          "0 and 99 ms are not written, 100 and 101 ms are");

    // A second fight opened and closed in the millisecond another closed
    Fight fight;
    std::uint32_t written = 0;
    fight.Open(1000, 1, full, false);
    if (std::optional<Summary> const a = fight.Close(6000); a && Written(a->lengthMs))
        ++written;
    fight.Open(6000, 1, full, false);
    if (std::optional<Summary> const b = fight.Close(6000); b && Written(b->lengthMs))
        ++written;
    Check(written == 1, "a fight opened and closed in the millisecond another closed leaves one written pair");

    // Without a tick: marked and all idle; one tick clears the mark
    Fight quiet;
    quiet.Open(200, 1, full, false);
    std::optional<Summary> const q = quiet.Close(3300);
    Check(q && !q->ticked && q->Of(Share::Idle) == 3100 && q->casts == 0 && AddsUp(*q),
          "a fight closed without a tick carries the mark and is all idle");
    Fight once;
    once.Open(200, 1, full, false);
    once.Tick(900, Share::Acting, 1, true, full);
    std::optional<Summary> const t = once.Close(3300);
    Check(t && t->ticked && t->Of(Share::Acting) == 3100 && AddsUp(*t), "one tick clears the mark");
}

void TestSplit()
{
    TickReading pull;
    pull.healthPct = 90;
    pull.powerPct = 10;
    TickReading later;
    later.healthPct = 55;
    later.powerPct = 70;

    // 101 minutes without a tick, an update every 1.5 s: two running parts, each all idle and marked
    Fight quiet;
    quiet.Open(100, 1, pull, false);
    std::uint32_t now = 100;
    std::uint32_t parts = 0;
    bool partsIdle = true;
    std::optional<Summary> first;
    while (now < 100 + 101 * 60 * 1000)
    {
        now += 1500;
        if (std::optional<Summary> const part = quiet.Split(now, later))
        {
            ++parts;
            partsIdle = partsIdle && !part->ticked && part->Of(Share::Idle) == part->lengthMs && AddsUp(*part) &&
                        part->lengthMs >= SPLIT_MS && part->lengthMs < SPLIT_MS + 1500 &&
                        Tenths(part->lengthMs) < TIME_MAX;
            if (!first)
                first = part;
        }
    }
    std::optional<Summary> const rest = quiet.Close(now + 500);
    Check(parts == 2, "a fight of 101 minutes without a tick writes two running parts at its updates");
    Check(partsIdle, "each part is 50 minutes, all idle, marked, below the cap, and its shares sum to its length");
    Check(first && first->pullHealthPct == 90 && first->pullPowerPct == 10, "the first part keeps the pull");
    Check(rest && !rest->ticked && rest->pullHealthPct == 55 && rest->pullPowerPct == 70 && AddsUp(*rest) &&
              rest->lengthMs < SPLIT_MS,
          "the sums start again at the split, the update's reading as the next part's pull");

    // Ticks for 10 minutes, then none: the part at the update at 50 minutes, the 40 minutes in the last tick's share
    Fight stalled;
    stalled.Open(0, 1, pull, false);
    now = 0;
    std::optional<Summary> written;
    std::uint32_t lastTickMs = 0;
    while (now < SPLIT_MS + 60000 && !written)
    {
        now += 1500;
        if (now <= 10 * 60 * 1000)
        {
            stalled.Tick(now, now <= 9 * 60 * 1000 ? Share::Acting : Share::Waiting, 1, false, later);
            lastTickMs = now;
        }
        written = stalled.Split(now, later);
    }
    Check(written && written->ticked && now >= SPLIT_MS && now < SPLIT_MS + 1500 && AddsUp(*written),
          "a fight that stops ticking writes its part at the update at 50 minutes");
    // the first waiting tick is the one after 9 minutes; the stretch before it belongs to the last acting tick
    Check(written && written->Of(Share::Waiting) == now - (9 * 60 * 1000 + 1500) &&
              now - lastTickMs >= 40 * 60 * 1000 - 1500,
          "the 40 minutes without a tick are in the last tick's share");
    std::optional<Summary> const next = stalled.Close(now + 20000);
    Check(next && !next->ticked && next->Of(Share::Idle) == 20000 && AddsUp(*next), "its next part is marked");

    // A tick at 50 minutes writes nothing by itself; Split before 50 minutes returns nothing
    Fight edge;
    edge.Open(1000, 1, pull, false);
    Check(!edge.Split(1000 + SPLIT_MS - 1, later) && !edge.SplitDue(1000 + SPLIT_MS - 1),
          "Split before 50 minutes returns nothing");
    edge.Tick(1000 + SPLIT_MS, Share::Acting, 1, true, later);
    std::optional<Summary> const due = edge.Split(1000 + SPLIT_MS, later);
    Check(due && due->lengthMs == SPLIT_MS && due->casts == 1 && due->ticked,
          "a tick at 50 minutes writes no part by itself (the update's Split does)");

    // A part that closes under 0.1 s after a split is not written
    std::optional<Summary> const tail = edge.Close(1000 + SPLIT_MS + 99);
    Check(tail && tail->lengthMs == 99 && !Written(tail->lengthMs),
          "a part closed under 0.1 s after a split is not written");
}

void TestGate()
{
    PowerGate gate;
    Check(!gate.Unmet(Resource::Rage, 0, 0) && gate.Recent(0) == 0, "no gate noted: no waiting");
    gate.NewTick();
    gate.Note(Resource::Rage, 40, 1000, 3);
    gate.Note(Resource::Rage, 25, 1001);
    gate.Note(Resource::Rage, 60, 1002);
    Check(gate.Unmet(Resource::Rage, 1500, 24) && !gate.Unmet(Resource::Rage, 1500, 25),
          "the lowest amount of a tick wins");
    Check(gate.Row() == 3, "a note without a row (the cast gate's) keeps the tick's row");
    Check(!gate.Unmet(Resource::Rage, 1001 + GATE_WINDOW_MS + 1, 0), "a gate older than its window is no evidence");
    gate.NewTick();
    gate.Note(Resource::Rage, 60, 4000, 7);
    Check(gate.NotedThisTick(Resource::Rage) && gate.Unmet(Resource::Rage, 4000, 59) && gate.Row() == 7,
          "a new tick replaces the note");
    gate.NewTick();
    Check(!gate.NotedThisTick(Resource::Rage) && gate.Unmet(Resource::Rage, 4100, 59) && gate.Row() == NO_ROW,
          "the note outlives its tick inside the window, the row does not");

    // Resources do not mix (a cat's mana heal, a death knight's runes)
    gate.NewTick();
    gate.Note(Resource::Energy, 60, 5000, 2);
    gate.Note(Resource::Mana, 5, 5001);
    Check(gate.Amount(Resource::Energy) == 60 && gate.Amount(Resource::Mana) == 5 && gate.Row() == 2,
          "a mana note neither lowers the energy note nor takes its row");
    Check(gate.NotedThisTick(Resource::Energy) && gate.NotedThisTick(Resource::Mana) &&
              !gate.NotedThisTick(Resource::Rage),
          "the scheduler's energy wake sees the energy note alone");
    Check(gate.Unmet(Resource::Energy, 5100, 59) && !gate.Unmet(Resource::Mana, 5100, 5),
          "each note compares with its own resource");
    std::uint32_t const recent = gate.Recent(5100);
    Check(recent == ((1u << static_cast<unsigned>(Resource::Energy)) | (1u << static_cast<unsigned>(Resource::Mana)) |
                     (1u << static_cast<unsigned>(Resource::Rage))),
          "the recent resources: energy, mana and the rage of 1.1 s ago");
    gate.Note(Resource::Energy, 40, 5002, 9);
    gate.Note(Resource::Energy, 70, 5003, 4);
    Check(gate.Row() == 9 && gate.Amount(Resource::Energy) == 40, "the lowest row note of a tick names the row");
    gate.Note(Resource::Runes, 1, 5004);
    Check(
        gate.Unmet(Resource::Runes, 5004 + GATE_WINDOW_MS, 0) && !gate.Unmet(Resource::Runes, 5005 + GATE_WINDOW_MS, 0),
        "a rune note is evidence while it is recent");

    // The cast gate's refusals per resource (Recover, CF9f); a reagent is no evidence of waiting
    gate.Note(Resource::Reagent, 1, 6000);
    Check((gate.Recent(6000) & (1u << static_cast<unsigned>(Resource::Reagent))) == 0, "a reagent is never noted");
    Check(!gate.RefusedWithin(Resource::Reagent, 6000, 2000), "never refused: no refusal");
    gate.Refused(Resource::Reagent, 6000);
    Check(gate.RefusedWithin(Resource::Reagent, 8000, 2000) && !gate.RefusedWithin(Resource::Reagent, 8001, 2000) &&
              !gate.RefusedWithin(Resource::Ammo, 6000, 2000),
          "a refusal for its resource within the window");
}

void TestPacking()
{
    Summary s;
    s.lengthMs = 123456;
    s.shareMs = {10099, 20050, 30001, 4099, 123456 - 10099 - 20050 - 30001 - 4099};
    s.capMs = 7000;
    s.pullHealthPct = 100;
    s.pullPowerPct = 33;
    std::uint64_t const fight = FightAmount(s);
    std::uint64_t const more = MoreAmount(s);
    Check(UnpackTime(fight, 0) == 1234 && UnpackTime(fight, 1) == 100 && UnpackTime(fight, 2) == 200 &&
              UnpackTime(fight, 3) == 300,
          "Fight amount: length, idle, waiting, out of reach");
    Check(UnpackTime(more, 0) == 40 && UnpackTime(more, 1) == 1234 - 100 - 200 - 300 - 40 &&
              UnpackTime(more, 2) == 70 && ((more >> 45) & PERCENT_MASK) == 100 && ((more >> 52) & PERCENT_MASK) == 33,
          "FightMore amount: controlled, acting, cap, health and power at the pull");
    Check((SkillBand(0) >> 59) == 1 && (SkillBand(1) >> 59) == 2 && (SkillBand(35) >> 59) == 2 &&
              (SkillBand(36) >> 59) == 3 && (SkillBand(65) >> 59) == 3 && (SkillBand(66) >> 59) == 4 &&
              (SkillBand(99) >> 59) == 4,
          "the skill third: none, low, mid, high at their edges");
    Summary full = s;
    full.pullPowerPct = 100;
    std::uint64_t const banded = MoreAmount(full) | SkillBand(99);
    Check(MoreAmount(full) < (std::uint64_t{1} << 59) && ((banded >> 52) & PERCENT_MASK) == 100 &&
              (banded & ((std::uint64_t{1} << 59) - 1)) == MoreAmount(full) && banded < (std::uint64_t{1} << 63),
          "the skill third sits above the fields and leaves them unchanged");
    std::uint32_t const id = FightId((5u) | (3u << 10) | (2u << 20));
    Check((id >> VERSION_SHIFT) == 1 && (id & 1023) == 5 && ((id >> 10) & 1023) == 3 && ((id >> 20) & 1023) == 2,
          "Fight id carries version 1 above the counts");
    std::uint32_t const moreId = MoreId(80, 11, 2, 3, 12, 100);
    Check((moreId & 127) == 80 && ((moreId >> 7) & 15) == 11 && ((moreId >> 11) & 3) == 2 &&
              ((moreId >> 13) & 7) == 3 && ((moreId >> 16) & 127) == 12 && ((moreId >> 23) & 127) == 100,
          "FightMore id: level, class, tab, power kind, lowest health, final power");
    std::uint32_t const marked = MoreId(80, 11, 2, 3, 12, 100, true);
    Check((marked & ~(1u << UNTICKED_SHIFT)) == moreId && (marked >> UNTICKED_SHIFT) == 1 && (moreId >> 30) == 0,
          "MoreId sets bit 30 for the mark and leaves the fields below it unchanged");
    Check(PowerPoints(PowerKind::Rage, 455, 1000) == 45 && PowerPoints(PowerKind::Mana, 500, 2000) == 25 &&
              PowerPoints(PowerKind::Energy, 70, 100) == 70,
          "power points as the gates compare them");
    Check(AtCap(PowerKind::Energy, 100, 100) && !AtCap(PowerKind::Mana, 100, 100) && !AtCap(PowerKind::Rage, 999, 1000),
          "the cap counts for energy, not for mana");
}

void TestActs()
{
    TickReading pull;
    TickReading swing;
    swing.swinging = true;
    swing.rank = 1;
    TickReading still;

    // Idle swinging 0-3 s (the first tick's reading counts from the open), acting 3-4 s, idle not swinging 4-5 s
    Fight fight;
    fight.NoteHeal(9, 9);
    fight.Open(0, 1, pull, false);
    fight.Tick(1000, Share::Idle, 1, false, swing);
    fight.Tick(3000, Share::Acting, 1, true, still);
    fight.Tick(4000, Share::Idle, 2, false, still);
    fight.NoteInterrupt(false);
    fight.NoteInterrupt(true);
    fight.NoteInterrupt(true);
    fight.NoteOwnMoveCut();
    fight.NoteAreaOnControlled();
    fight.NoteAreaOnControlled();
    fight.NoteBigCooldown();
    fight.NoteHeal(1000, 250);
    fight.NoteHeal(500, 0);
    fight.NoteRank(3);
    fight.NoteRank(2);
    fight.NoteBigReady();
    std::optional<Summary> const s = fight.Close(5000);
    Check(s && s->swingMs == 3000 && s->Of(Share::Idle) == 4000 && s->Of(Share::Acting) == 1000,
          "swinging time is the idle time of swinging ticks, attributed as the cap's");
    Check(s && s->interrupts == 3 && s->interruptsVain == 2 && s->ownMoveCuts == 1 && s->areaOnControlled == 2 &&
              s->bigCooldowns == 1 && s->healLanded == 1500 && s->healOver == 250 && s->topRank == 3 && s->bigReady,
          "the acts of the open fight sum; a note before the open is ignored; the highest rank stays");
    fight.NoteInterrupt(true);
    fight.NoteHeal(7, 7);
    Check(!fight.Close(6000), "a note after the close opens nothing");

    // A short part: its acts go with it, the next fight starts at zero
    Fight brief;
    brief.Open(0, 1, pull, false);
    brief.NoteHeal(100, 100);
    brief.NoteInterrupt(true);
    std::optional<Summary> const shortPart = brief.Close(50);
    brief.Open(100, 1, pull, false);
    std::optional<Summary> const next = brief.Close(1100);
    Check(shortPart && !Written(shortPart->lengthMs) && next && next->healLanded == 0 && next->interrupts == 0 &&
              next->swingMs == 0,
          "a part under 0.1 s writes no row and its acts are not carried into the next fight");

    // The split: the part keeps its acts; the next part starts them again and keeps the rank and the ready bit
    Fight longFight;
    longFight.Open(0, 1, pull, false);
    longFight.NoteBigReady();
    longFight.Tick(1000, Share::Idle, 1, false, swing);
    longFight.NoteBigCooldown();
    longFight.NoteOwnMoveCut();
    std::optional<Summary> const part = longFight.Split(SPLIT_MS, pull);
    longFight.Tick(SPLIT_MS + 1000, Share::Idle, 1, false, still);
    std::optional<Summary> const after = longFight.Close(SPLIT_MS + 2000);
    Check(part && part->swingMs == SPLIT_MS && part->bigCooldowns == 1 && part->ownMoveCuts == 1 && part->bigReady &&
              part->topRank == 1,
          "the running part carries its acts and swinging time");
    Check(after && after->swingMs == 0 && after->bigCooldowns == 0 && after->ownMoveCuts == 0 && after->bigReady &&
              after->topRank == 1,
          "after the split the acts start again, the rank and the ready bit go on");

    // The row's round trip
    Summary r;
    r.lengthMs = 60000;
    r.shareMs = {20000, 0, 0, 0, 40000};
    r.swingMs = 12345;
    r.interrupts = 5;
    r.interruptsVain = 2;
    r.topRank = 2;
    r.bigReady = true;
    r.healLanded = 123456;
    r.healOver = 7890;
    r.bigCooldowns = 3;
    r.ownMoveCuts = 4;
    r.areaOnControlled = 1;
    std::uint64_t const id = ActsId(r);
    std::uint64_t const amount = ActsAmount(r);
    Check(ActsField(id, 0, TIME_BITS) == 123 && ActsField(id, ACTS_INTERRUPT_SHIFT, ACTS_COUNT_BITS) == 5 &&
              ActsField(id, ACTS_VAIN_SHIFT, ACTS_COUNT_BITS) == 2 &&
              ActsField(id, ACTS_RANK_SHIFT, ACTS_RANK_BITS) == 2 && ActsField(id, ACTS_READY_SHIFT, 1) == 1 &&
              (id >> VERSION_SHIFT) == ACTS_VERSION,
          "FightActs id: swinging tenths, interrupts, vain, rank, ready, version 1");
    Check(ActsField(amount, 0, ACTS_HEAL_BITS) == 123456 &&
              ActsField(amount, ACTS_OVER_SHIFT, ACTS_HEAL_BITS) == 7890 &&
              ActsField(amount, ACTS_BIG_SHIFT, ACTS_COUNT_BITS) == 3 &&
              ActsField(amount, ACTS_CUT_SHIFT, ACTS_SMALL_BITS) == 4 &&
              ActsField(amount, ACTS_AREA_SHIFT, ACTS_SMALL_BITS) == 1 && (amount >> 62) == 0,
          "FightActs amount: landed, over, big cooldowns, own-move cuts, area on controlled; the sign bit clear");

    Summary capped = r;
    capped.swingMs = 50000;  // more than the idle, which cannot be: the row never says more
    capped.interrupts = 100;
    capped.interruptsVain = 200;
    capped.topRank = 9;
    capped.healLanded = 20000000;
    capped.healOver = 1ull << 40;
    capped.bigCooldowns = 64;
    capped.ownMoveCuts = 32;
    capped.areaOnControlled = 1000;
    std::uint64_t const cid = ActsId(capped);
    std::uint64_t const camount = ActsAmount(capped);
    Check(ActsField(cid, 0, TIME_BITS) == 200 && ActsField(cid, ACTS_INTERRUPT_SHIFT, ACTS_COUNT_BITS) == 63 &&
              ActsField(cid, ACTS_VAIN_SHIFT, ACTS_COUNT_BITS) == 63 &&
              ActsField(cid, ACTS_RANK_SHIFT, ACTS_RANK_BITS) == 3 && (cid >> VERSION_SHIFT) == ACTS_VERSION,
          "FightActs id saturates each field without spilling into the next");
    Check(ActsField(camount, 0, ACTS_HEAL_BITS) == (1u << ACTS_HEAL_BITS) - 1 &&
              ActsField(camount, ACTS_OVER_SHIFT, ACTS_HEAL_BITS) == (1u << ACTS_HEAL_BITS) - 1 &&
              ActsField(camount, ACTS_BIG_SHIFT, ACTS_COUNT_BITS) == 63 &&
              ActsField(camount, ACTS_CUT_SHIFT, ACTS_SMALL_BITS) == 31 &&
              ActsField(camount, ACTS_AREA_SHIFT, ACTS_SMALL_BITS) == 31 && (camount >> 62) == 0,
          "FightActs amount saturates each field; it stays a positive int64");

    Check(BigByRecovery(120000, 0) && BigByRecovery(0, 180000) && !BigByRecovery(119999, 60000),
          "a big cooldown is two minutes or longer, the spell's own recovery or its category's");

    // FightStops (class-combat-3 KE4a)
    Fight stopping;
    stopping.NoteStop(CastKind::Heal, true);
    stopping.Open(0, 1, pull, false);
    stopping.NoteStop(CastKind::Heal, false);
    stopping.NoteStop(CastKind::Summon, true);
    stopping.NoteStop(CastKind::Control, false);
    stopping.NoteStop(CastKind::Area, false);
    stopping.NoteStop(CastKind::Area, false);
    for (int i = 0; i < 3; ++i)
        stopping.NoteStop(CastKind::Bolt, i > 0);
    std::optional<Summary> const stopped = stopping.Split(SPLIT_MS, pull);
    std::optional<Summary> const none = stopping.Close(SPLIT_MS + 1000);
    Check(stopped && HasStops(*stopped) &&
              StopsId(*stopped) == (1u | 1u << 5 | 1u << 10 | 2u << 15 | 3u << 20 | 2u << 25 | 1u << 30) &&
              StopsAmount(*stopped) == 3,
          "FightStops: the kinds, the bolts by a long tool, version 1; amount: all stops by a long tool");
    Check(none && !HasStops(*none), "a part without a stop writes no FightStops");
    Summary many;
    many.stops = {40, 0, 32, 0, 99};
    many.stopsLong = 99;
    many.stopsLongBolt = 99;
    Check(StopsId(many) == (31u | 31u << 10 | 31u << 20 | 31u << 25 | 1u << 30) && StopsAmount(many) == 31,
          "FightStops saturates each field without spilling into the next");
    Check(LongTool(20000, 0) && LongTool(0, 60000) && !LongTool(19999, 10000), "a long tool: 20 s or longer");
    Check(LongStop(60000, 0, true) && !LongStop(60000, 0, false) && !LongStop(10000, 0, true),
          "a long tool's stop counts only on its interrupt pick");

    using CombatRecordRules::CanStop;
    constexpr std::uint32_t CAST = CombatRecordRules::CAST_FLAG_INTERRUPT;
    constexpr std::uint32_t CHANNEL = CombatRecordRules::CHANNEL_FLAG_INTERRUPT;
    constexpr std::uint32_t SILENCE = CombatRecordRules::PREVENTION_SILENCE;
    Check(CanStop(false, CAST, 0, SILENCE, false) && !CanStop(false, 0, CHANNEL, SILENCE, false) &&
              !CanStop(false, 0, 0, SILENCE, false),
          "a cast stops by its own interrupt flag, not by the channel flag");
    Check(CanStop(true, 0, CHANNEL, SILENCE, false) && !CanStop(true, CAST, 0, SILENCE, false) &&
              !CanStop(true, 0, 0, SILENCE, false),
          "a channel stops by the channel flag, not by the cast's flag");
    Check(!CanStop(false, CAST, CHANNEL, 0, false) && !CanStop(true, CAST, CHANNEL, 2, false) &&
              !CanStop(false, CAST, CHANNEL, SILENCE, true) && !CanStop(true, CAST, CHANNEL, SILENCE, true),
          "no stop without silence prevention or against an immune caster");
}
}  // namespace

int main()
{
    TestShares();
    TestFight();
    TestWritten();
    TestSplit();
    TestGate();
    TestPacking();
    TestActs();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
