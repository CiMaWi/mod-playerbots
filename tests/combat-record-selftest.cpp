/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of what the combat record's hooks compute (combat-foundation CFM3a; src/Bot/Engine/
// CombatRecordRules.h, MEASURES §1): the overheal, the heal slot (an empty slot, a periodic heal's second store),
// the health before a heal, the damage table (merge, overflow to the rest row, overkill, self-damage, what comes
// between two pulls), the hostile-only rule for periodic
// calls, the targets window, the key and seconds packing, the off and dispel words, the unit row's first drop
// (CFM13b). It also times the hook's off path
// (CombatRecord::Any with no traced bot), the cost every server pays per hook call.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /O2 /I src/Bot/Engine tests/combat-record-selftest.cpp

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>

#include "CombatRecord.h"
#include "CombatRecordRules.h"

namespace
{
using namespace CombatRecordRules;

int passed = 0;
int failed = 0;

void Check(bool pass, std::string const& name)
{
    std::printf("%s %s\n", pass ? "PASS" : "FAIL", name.c_str());
    (pass ? passed : failed)++;
}

void Heal()
{
    Check(Overheal(1000, 1000) == 0, "overheal 0: all of it landed");
    Check(Overheal(1000, 400) == 600, "overheal partial: 600 of 1000");
    Check(Overheal(1000, 0) == 1000, "overheal full: the target was full");
    Check(Overheal(0, 300) == 0, "overheal never negative");

    HealSlot slot;
    HealSlot const empty = slot.Take();
    Check(!empty.set && empty.spell == 0 && empty.amount == 0, "empty slot: spell 0, amount 0");
    Check(Overheal(empty.amount, 500) == 0, "empty slot: over 0");

    slot.Store(800, 139);
    slot.Store(900, 139);  // a periodic heal: the tick, then the heal itself
    HealSlot const taken = slot.Take();
    Check(taken.set && taken.amount == 900 && taken.spell == 139, "slot: the later store wins");
    Check(!slot.set && slot.amount == 0, "slot: take clears it");

    Check(HealthPctBefore(1000, 0, 1000) == 100, "hp before: full target");
    Check(HealthPctBefore(800, 300, 1000) == 50, "hp before: 50 % before a 300 heal");
    Check(HealthPctBefore(100, 300, 1000) == 0, "hp before: never below 0");
    Check(HealthPctBefore(100, 0, 0) == 0, "hp before: no max health");
}

void Table()
{
    DealtTable table;
    table.Add(DealtMode::Melee, 0, 100, 7, 1000);
    table.Add(DealtMode::Melee, 0, 150, 7, 3000);
    table.Add(DealtMode::Direct, 133, 400, 7, 1500);
    Check(table.used == 2, "table: two rows for melee and one spell");
    Check(table.rows[0].sum == 250 && table.rows[0].hits == 2, "table: melee merged, 250 in 2 hits");
    Check(table.rows[1].spell == 133 && table.rows[1].mode == DealtMode::Direct, "table: spell row keyed");
    table.Add(DealtMode::Pet, 133, 50, 7, 1600);
    Check(table.used == 3, "table: the same spell from the pet is its own row");

    DealtTable full;
    for (std::uint32_t spell = 1; spell <= DEALT_SPELLS; ++spell)
        full.Add(DealtMode::Direct, spell, 10, 1, spell * 1000);
    Check(full.used == DEALT_SPELLS && !full.HasRest(), "table: 24 spells fill it");
    full.Add(DealtMode::Direct, 99, 30, 1, 50000);
    full.Add(DealtMode::Periodic, 98, 20, 2, 51000);
    full.Add(DealtMode::Direct, 5, 10, 1, 52000);
    DealtRow const& rest = full.rows[DEALT_SPELLS];
    Check(full.HasRest() && rest.mode == DealtMode::Rest && rest.sum == 50 && rest.hits == 2,
          "table overflow: spells 25 and 26 go to the rest row");
    Check(full.rows[4].sum == 20 && full.rows[4].hits == 2, "table overflow: a known spell still merges");
    full.Clear();
    Check(full.used == 0 && !full.HasRest() && full.totals.done == 0, "table: clear");

    Check(CountsAsDamage(false, false), "direct damage counts whatever the relation");
    Check(CountsAsDamage(true, true), "periodic on a hostile target counts");
    Check(!CountsAsDamage(true, false), "periodic on a friend (a heal's tick) does not count");
    Check(DEALT_WORDS[static_cast<std::size_t>(DealtMode::Rest)] == "rest", "dealt words: rest last");
}

// Overkill, self-damage and what comes between two pulls
void Counted()
{
    Check(DoneOf(500, 120, false) == 120, "overkill: a hit counts no more than the victim's health");
    Check(DoneOf(80, 120, false) == 80 && Landed(500, 120) == 120, "overkill: a smaller hit is whole, taken too");
    Check(DoneOf(50, 1000, true) == 0, "self-damage: not damage done");
    Check(Landed(50, 1000) == 50, "self-damage: still damage taken");

    DealtTable table;
    table.AddHealed(300, 1000);
    table.ClearStale(9000);
    Check(table.totals.healed == 0, "between pulls: a heal older than 1 s is not the next fight's");

    table.Add(DealtMode::Direct, 133, 400, 7, 10000);
    table.ClearStale(10000 + DEALT_STALE_MS);
    Check(table.used == 1, "pull: a spell's damage 1 s before the fight stays");

    table.AddHealed(300, 20000);
    table.ClearStale(25000);
    table.AddHealed(40, 25000);
    table.ClearStale(25500);
    Check(table.used == 0 && table.totals.healed == 40, "between pulls: an add out of combat drops the older one");

    table.AddDone(10, false, 25600);
    table.AddDone(20, true, 25700);
    table.AddTaken(30, 0xFFFFFF00u);
    table.ClearStale(200);
    Check(table.totals.done == 10 && table.totals.pet == 20 && table.totals.taken == 30,
          "stale: the last entry's age across the clock's wrap");
}

void Targets()
{
    TargetsWindow w;
    w.Hit(1, 1000);
    w.Hit(2, 1050);
    w.Hit(3, 1100);
    w.Hit(2, 1150);
    Check(w.most == 3, "targets: three units in 0.2 s");
    w.Hit(4, 1300);  // a new window from 1300
    w.Hit(5, 1350);
    Check(w.most == 3 && w.count == 2, "targets: a later window of two keeps the most at 3");
    for (std::uint32_t key = 10; key < 40; ++key)
        w.Hit(key, 2000);
    Check(w.most == TARGETS_KEYS, "targets: capped at the window's keys");
    TargetsWindow wrap;
    wrap.Hit(1, 0xFFFFFFF0u);
    wrap.Hit(2, 0x00000010u);  // getMSTime wrapped: 32 ms later
    Check(wrap.most == 2, "targets: the window across the clock's wrap");
}

void Packing()
{
    Check(KeyNumber(12345) == 12345.0f, "key: exact below 2^24");
    Check(KeyNumber(KEY_EXACT_MAX) == 16777216.0f, "key: 2^24 itself is exact");
    Check(KeyNumber(KEY_EXACT_MAX + 1) == 0.0f, "key: above 2^24 written as 0");
    Check(Seconds(-1) == -1.0f && Seconds(1500) == 1.5f && Seconds(0) == 0.0f, "seconds: none, 1.5, 0");
    Check(OffWord(RemoveMode::Expire) == "expired" && OffWord(RemoveMode::EnemySpell) == "dispelled" &&
              OffWord(RemoveMode::Cancel) == "cancelled" && OffWord(RemoveMode::Death) == "death" &&
              OffWord(RemoveMode::Default) == "other" && OffWord(RemoveMode::None) == "other",
          "off words");
    Check(DispelWord(1) == "magic" && DispelWord(2) == "curse" && DispelWord(3) == "disease" &&
              DispelWord(4) == "poison" && DispelWord(9) == "enrage" && DispelWord(0) == "none" &&
              DispelWord(5) == "none",
          "dispel words");
}

// combat_offengine's unit row (CFM13b): the attackers value's first filter that drops a unit, in the code's order
void UnitDrops()
{
    UnitFacts kept;
    kept.onThreatList = kept.validAttack = kept.inRange = kept.realThreat = kept.visible = kept.seen = true;
    kept.creature = kept.claimable = kept.inSight = true;
    Check(FirstDrop(kept) == UnitDrop::Kept && UnitDropWord(FirstDrop(kept)) == "kept", "unit: every test passes");

    UnitFacts off = kept;
    off.onThreatList = false;
    off.validAttack = false;
    Check(UnitDropWord(FirstDrop(off)) == "no_threat", "unit: off the threat list is the first drop");

    UnitFacts distant = kept;
    distant.inRange = false;
    distant.evading = true;
    distant.inSight = false;
    Check(UnitDropWord(FirstDrop(distant)) == "far", "unit: far before evade and line of sight");

    UnitFacts dead = kept;
    dead.realThreat = false;
    dead.dead = true;
    Check(UnitDropWord(FirstDrop(dead)) == "not_threat", "unit: hasRealThreat drops the dead before the dead test");

    UnitFacts evade = kept;
    evade.evading = true;
    evade.claimable = false;
    Check(UnitDropWord(FirstDrop(evade)) == "evade", "unit: evade before claimed");

    UnitFacts claimed = kept;
    claimed.claimable = false;
    Check(UnitDropWord(FirstDrop(claimed)) == "claimed", "unit: a creature no clause allows");

    UnitFacts player = kept;
    player.creature = false;
    player.claimable = false;
    player.evading = true;
    Check(FirstDrop(player) == UnitDrop::Kept, "unit: a player is never evade or claimed");

    UnitFacts unseen = kept;
    unseen.seen = false;
    unseen.inSight = false;
    Check(UnitDropWord(FirstDrop(unseen)) == "undetected", "unit: undetected before line of sight");

    UnitFacts hidden = kept;
    hidden.inSight = false;
    Check(UnitDropWord(FirstDrop(hidden)) == "los", "unit: line of sight is the last test");

    Check(UNIT_DROP_WORDS.size() == static_cast<std::size_t>(UnitDrop::Kept) + 1 &&
              UnitDropWord(UnitDrop::PvpProhibited) == "pvp_prohibited" && UnitDropWord(UnitDrop::Critter) == "critter",
          "unit: one word per drop");
    std::uint32_t const all = UNIT_FACT_PLAYER | UNIT_FACT_PVP_REF | UNIT_FACT_THREAT_LIST | UNIT_FACT_IN_SIGHT |
                              UNIT_FACT_EVADING | UNIT_FACT_IMMUNE_PC | UNIT_FACT_NOT_SELECTABLE |
                              UNIT_FACT_NON_ATTACKABLE | UNIT_FACT_SEEN | UNIT_FACT_SUPPRESSED | UNIT_FACT_IN_COMBAT |
                              UNIT_FACT_BOT_VICTIM;
    Check(all == 4095 && KeyNumber(all) == static_cast<float>(all), "unit: the facts mask is exact in the row's float");
}

// CF.173 (2), CF.186, CF.248: the rule's verdict where the damage started, at each edge; the last argument the age of
// the bot's last decision (-1 none)
using RuleFn = BreakRule (*)(std::int64_t, std::int64_t, std::int64_t, bool, std::int64_t);

int RuleFails(RuleFn rule, bool report)
{
    struct Case
    {
        std::int64_t start, controlAge, freeAge;
        bool timer;
        std::int64_t decisionAge;
        BreakRule expect;
        char const* what;
    };
    Case const cases[] = {
        {1001, 1000, 5000, false, 300, BreakRule::OnItsWay, "started 1 ms before the control landed"},
        {1000, 1000, 5000, false, 300, BreakRule::FreeEnemy, "started as the control landed, an enemy free"},
        {500, 1000, 500, false, 300, BreakRule::FreeEnemy, "the free bit on exactly since the start"},
        {500, 1000, 499, false, 300, BreakRule::NoneFree, "the free bit turned on 1 ms after the start"},
        {500, 1000, -1, false, 300, BreakRule::NoneFree, "the free bit off"},
        {0, 3000, -1, true, 5000, BreakRule::NoneFree, "a swing, no enemy free"},
        {9000, 800, 20000, false, 300, BreakRule::OnItsWay, "a dot older than the control, whatever the bit"},
        {135, 142, 5000, true, 900, BreakRule::Timer, "an Auto Shot 7 ms after the catch, no decision since"},
        {0, 800, 5000, true, 1200, BreakRule::Timer, "a swing, no decision since the landing"},
        {0, 800, 5000, true, 300, BreakRule::FreeEnemy, "a swing, a decision between the landing and the hit"},
        {0, 5000, 400, true, 1200, BreakRule::Timer, "the free enemy back after the last decision"},
        {0, 800, 5000, true, -1, BreakRule::FreeEnemy, "no decision stamped"},
        {0, 800, 5000, true, 800, BreakRule::FreeEnemy, "a decision as the control landed (a tie)"},
        {0, 5000, 400, true, 400, BreakRule::FreeEnemy, "a decision as the free bit turned on (a tie)"},
        {250, 2000, 5000, true, 100, BreakRule::FreeEnemy, "a decision during the shot's flight"},
        {135, 142, 5000, false, 900, BreakRule::FreeEnemy, "a cast 7 ms after the catch is no timer's hit"},
        {200, 150, 5000, true, 900, BreakRule::OnItsWay, "a shot that left before the landing is on its way"},
        {50, 100, 10, true, 900, BreakRule::NoneFree, "a timer's hit with no enemy free reads 0"},
    };
    int fails = 0;
    for (Case const& c : cases)
    {
        if (rule(c.start, c.controlAge, c.freeAge, c.timer, c.decisionAge) == c.expect)
            continue;
        ++fails;
        if (report)
            Check(false, std::string("break rule: ") + c.what);
    }
    return fails;
}

// The rule as written but for one change (a mutant)
enum class Mutant
{
    FreeAtHit,
    StartEqualOnWay,
    ControlAgeAlone,
    TieIsTimer,
    NoStampIsTimer,
    TimerFirst
};

template <Mutant M>
BreakRule MutantRule(std::int64_t start, std::int64_t controlAge, std::int64_t freeAge, bool timer,
                     std::int64_t decisionAge)
{
    if (M == Mutant::TimerFirst && timer && decisionAge > std::min(controlAge, freeAge))
        return BreakRule::Timer;
    if (M == Mutant::StartEqualOnWay ? start >= controlAge : start > controlAge)
        return BreakRule::OnItsWay;
    if (freeAge < 0 || (M != Mutant::FreeAtHit && freeAge < start))
        return BreakRule::NoneFree;
    std::int64_t const refused = M == Mutant::ControlAgeAlone ? controlAge : std::min(controlAge, freeAge);
    bool const stamped = M == Mutant::NoStampIsTimer || decisionAge >= 0;
    bool const later = M == Mutant::TieIsTimer ? decisionAge >= refused : decisionAge > refused;
    return timer && stamped && (later || decisionAge < 0) ? BreakRule::Timer : BreakRule::FreeEnemy;
}

void BreakRules()
{
    Check(RuleFails(RuleAtStart, true) == 0, "break rule: 18 cases at its edges");
    Check(RuleFails(MutantRule<Mutant::FreeAtHit>, false) > 0, "mutant refused: the free bit read at the hit");
    Check(RuleFails(MutantRule<Mutant::StartEqualOnWay>, false) > 0,
          "mutant refused: a start equal to the control's age read as on its way");
    Check(RuleFails(MutantRule<Mutant::ControlAgeAlone>, false) > 0,
          "mutant refused: the refusal's start read from the control's age alone");
    Check(RuleFails(MutantRule<Mutant::TieIsTimer>, false) > 0, "mutant refused: >= for > (a tie read as rule 3)");
    Check(RuleFails(MutantRule<Mutant::NoStampIsTimer>, false) > 0, "mutant refused: no stamp read as rule 3");
    Check(RuleFails(MutantRule<Mutant::TimerFirst>, false) > 0, "mutant refused: the timer ahead of on its way");
    // the timer bit: a swing (0) or an auto-repeat shot; an unknown hit (-1) and a cast are none
    Check(TimerHit(0, false) && TimerHit(75, true), "a swing and an auto-repeat shot run on a timer");
    Check(!TimerHit(-1, false) && !TimerHit(133, false), "an unknown hit and a cast run on none");
    Check(OwnSpellHit(1776, 1776), "the control's own spell breaks none (Gouge's damage)");
    Check(!OwnSpellHit(1776, 75) && !OwnSpellHit(1776, 0) && !OwnSpellHit(1776, -1),
          "another spell, a swing and an unknown hit break it");
    Check(RuleFails([](std::int64_t start, std::int64_t controlAge, std::int64_t freeAge, bool, std::int64_t decision)
                    { return RuleAtStart(start, controlAge, freeAge, true, decision); }, false) > 0,
          "mutant refused: rule 3 given to a spell that is not auto-repeat");
}

// CF.237, CF.185: where a hit's damage started, from its readings (-1: none applies); CF14c6's trap row: the lay 1333
// ms before the hit, the control 1284 ms old, an enemy free
using StartFn = std::int64_t (*)(std::int64_t, std::int64_t, std::int64_t, std::int64_t, bool);

int StartFails(StartFn start, bool report)
{
    struct Case
    {
        std::int64_t lay, aura, sender, direct;
        bool periodic;
        std::int64_t expect;
        char const* what;
    };
    Case const cases[] = {
        {1333, -1, -1, 0, false, 1333, "a laid trap's spring: its lay (CF14c6's row)"},
        {1333, 400, -1, 0, true, 1333, "a trap zone's tick: its lay, not its aura's age"},
        {-1, 6140, -1, 0, true, 6140, "a sting's tick: its aura's cast"},
        {-1, -1, -1, 0, true, 0, "a tick whose aura is gone: unknown, 0"},
        {-1, -1, 900, 0, false, 900, "a hit an aura sent: that aura's cast"},
        {-1, -1, -1, 250, false, 250, "a direct hit: its cast and flight"},
    };
    int fails = 0;
    for (Case const& c : cases)
    {
        if (start(c.lay, c.aura, c.sender, c.direct, c.periodic) == c.expect)
            continue;
        ++fails;
        if (report)
            Check(false, std::string("start: ") + c.what);
    }
    return fails;
}

constexpr std::int64_t NoStamp(std::int64_t, std::int64_t aura, std::int64_t sender, std::int64_t direct, bool periodic)
{
    return StartFrom(-1, aura, sender, direct, periodic);
}

constexpr std::int64_t StampAfterAura(std::int64_t lay, std::int64_t aura, std::int64_t sender, std::int64_t direct,
                                      bool periodic)
{
    if (periodic && aura >= 0)
        return aura;
    return StartFrom(lay, aura, sender, direct, periodic);
}

void Starts()
{
    Check(StartFails(StartFrom, true) == 0, "start: 6 readings in their order");
    Check(RuleAtStart(StartFrom(1333, -1, -1, 0, false), 1284, 5000, false, -1) == BreakRule::OnItsWay,
          "CF14c6's trap row reads rule 2 at its lay");
    Check(StartFails(NoStamp, false) > 0 &&
              RuleAtStart(NoStamp(1333, -1, -1, 0, false), 1284, 5000, false, -1) == BreakRule::FreeEnemy,
          "mutant refused: the trap's hit without its stamp (CF14c6's row reads rule 1)");
    Check(StartFails(StampAfterAura, false) > 0, "mutant refused: the stamp read after the aura");

    Lays lays{};
    Check(LayAge(lays, 49064, 5000) == -1 && LayAge(lays, 0, 5000) == -1, "lay: none noted, none read");
    NoteLay(lays, 49064, 1000);
    NoteLay(lays, 14309, 1500);
    NoteLay(lays, 49064, 2000);
    Check(LayAge(lays, 49064, 3333) == 1333 && LayAge(lays, 14309, 3333) == 1833, "lay: the latest lay per trap spell");
    NoteLay(lays, 27024, 2100);
    NoteLay(lays, 13797, 2200);
    NoteLay(lays, 3355, 2300);
    Check(LayAge(lays, 14309, 3333) == -1 && LayAge(lays, 49064, 3333) == 1333 && LayAge(lays, 3355, 3333) == 1033,
          "lay: a fifth trap spell takes the oldest entry");
    Lays wrap{};
    NoteLay(wrap, 49064, 4294967000u);
    Check(LayAge(wrap, 49064, 704) == 1000, "lay: the age across the ms clock's wrap");
}

// CF.238: the core's dummy tick that sends a hit (SpellAuraEffects.cpp HandlePeriodicDummyAuraTick)
using DummyFn = bool (*)(std::uint32_t, std::uint32_t, std::uint32_t);

int DummyFails(DummyFn sends)
{
    struct Case
    {
        std::uint32_t family, flags1, hit;
        bool expect;
    };
    Case const cases[] = {
        {9, 0x80000000u, 53352, true},  {9, 0x80000001u, 53352, true},  {9, 0x00000001u, 53352, false},
        {3, 0x80000000u, 53352, false}, {9, 0x80000000u, 53301, false},
    };
    int fails = 0;
    for (Case const& c : cases)
        fails += sends(c.family, c.flags1, c.hit) != c.expect ? 1 : 0;
    return fails;
}

void Dummies()
{
    Check(DummyFails(DummySends) == 0, "dummy: Explosive Shot's tick sends 53352, nothing else does");
    Check(DummyFails([](std::uint32_t family, std::uint32_t, std::uint32_t hit)
                     { return family == DUMMY_FAMILY_HUNTER && hit == SPELL_EXPLOSIVE_SHOT_TICK; }) > 0,
          "mutant refused: DummySends without the flag test");
    Check(DummyFails([](std::uint32_t, std::uint32_t flags1, std::uint32_t hit)
                     { return (flags1 & DUMMY_FLAGS1_EXPLOSIVE_SHOT) != 0 && hit == SPELL_EXPLOSIVE_SHOT_TICK; }) > 0,
          "mutant refused: DummySends for another family");
    Check(AreaBitsWord(true, true) == "held_free" && AreaBitsWord(true, false) == "held" &&
              AreaBitsWord(false, true) == "free" && AreaBitsWord(false, false) == "none",
          "area: the gate's two bits as the row's reason");
}

// The hook's off path: the relaxed load and the branch, timed over many calls
void OffPath()
{
    constexpr std::uint64_t CALLS = 200000000;
    std::uint64_t hits = 0;
    auto const start = std::chrono::steady_clock::now();
    for (std::uint64_t i = 0; i < CALLS; ++i)
        if (CombatRecord::Any())
            ++hits;
    auto const ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
    std::printf("off path: %.3f ns per hook call (%llu calls)\n", ns / static_cast<double>(CALLS),
                static_cast<unsigned long long>(CALLS));
    Check(hits == 0, "off path: no traced bot, every call returns");
}
}  // namespace

int main()
{
    Heal();
    Table();
    Counted();
    Targets();
    Packing();
    UnitDrops();
    BreakRules();
    Starts();
    Dummies();
    OffPath();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
