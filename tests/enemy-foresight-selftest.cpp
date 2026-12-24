/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Class matchups VM19: src/Ai/Awareness/EnemyForesightRules.h. The tables: every usual talent is a chosen tool of its
// class, every sign stands once. By random fights against several enemies: a bot never watches more clocks than its
// ability allows, what it dropped never decided more than what it kept, nothing is remembered beyond its time, a higher
// ability keeps no less; full ability changes nothing and is never wrong. The answers from the surest no to the surest
// yes, with the error of a clock on both sides. A wrong rule, the oldest clock gives way, must be caught. Exit code 1
// on a failed check.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#include "EnemyForesightRules.h"

using namespace EnemyPictureRules;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    ++(ok ? passed : failed);
    if (!ok)
        std::cout << "FAIL: " << what << "\n";
}

constexpr std::uint32_t DIVINE_SHIELD = 642;
constexpr std::uint32_t LAY_ON_HANDS = 633;
constexpr std::uint32_t KICK = 1766;
constexpr std::uint32_t DEEP_FREEZE = 44572;
constexpr std::uint8_t DWARF = 3;
constexpr UnderMasks NONE_UNDER{};
constexpr std::uint32_t PALADIN_JUDGED_MS = 5 * MS;

std::vector<std::uint8_t> WeightsWatched(Memory const& memory, std::uint32_t nowMs)
{
    std::vector<std::uint8_t> weights;
    for (Record const& record : memory.records)
        for (Use const& use : record.uses)
            if (Watched(use, nowMs))
                weights.push_back(WeightOf(TOOLS[use.tool]));
    std::sort(weights.rbegin(), weights.rend());
    return weights;
}

// The wrong rule: of too many the one seen first goes
void ForgetOldest(Memory& memory, Mind const& mind, std::uint32_t nowMs)
{
    while (WeightsWatched(memory, nowMs).size() > mind.clocks)
    {
        Use* oldest = nullptr;
        for (Record& record : memory.records)
            for (Use& use : record.uses)
                if (Watched(use, nowMs) && (!oldest || Since(use.atMs, nowMs) > Since(oldest->atMs, nowMs)))
                    oldest = &use;
        oldest->state = UseState::Forgotten;
    }
}

// Whether the clocks kept are the ones that decide most, after each of many uses
template <class ForgetFn>
bool KeepsTheWeighty(Mind const& mind, ForgetFn const& forget)
{
    std::mt19937 random(7);
    for (int round = 0; round < 200; ++round)
    {
        std::uint32_t nowMs = 0xFFFFFFFFu - 60 * MS;  // the clock wraps in the fight
        Memory memory;
        for (int step = 0; step < 60; ++step)
        {
            nowMs += random() % (6 * MS);
            Enemy const enemy{1 + random() % 5, static_cast<std::uint8_t>(1), Human, 80};
            std::uint8_t const tool = static_cast<std::uint8_t>(random() % TOOLS.size());
            if (TOOLS[tool].kinds & Reset)
                continue;
            NoteTool(Touch(memory, enemy, nowMs), tool, nowMs);
            std::vector<std::uint8_t> const all = WeightsWatched(memory, nowMs);
            forget(memory, mind, nowMs);
            std::vector<std::uint8_t> const kept = WeightsWatched(memory, nowMs);
            if (kept.size() != std::min(all.size(), mind.clocks) || !std::equal(kept.begin(), kept.end(), all.begin()))
                return false;
        }
    }
    return true;
}

void CheckTables()
{
    bool usual = true;
    for (Usual const& row : USUALS)
    {
        std::uint8_t const tool = ToolOf(row.spell);
        if (tool == NO_TOOL || TOOLS[tool].playerClass != row.playerClass || TOOLS[tool].has != Has::Chosen)
        {
            usual = false;
            std::cout << "usual " << row.spell << " is no chosen tool of its class\n";
        }
    }
    Check(usual, "every usual talent is a chosen tool of its class");

    bool once = true;
    for (Sign const& sign : SIGNS)
        once = once && sign.tree >= 1 && sign.tree <= 3 &&
               std::count_if(SIGNS.begin(), SIGNS.end(),
                             [&sign](Sign const& other) { return other.spell == sign.spell; }) == 1;
    Check(once, "every sign stands once, for a tree");
    // a tool that is a sign and usual says the same tree in both
    bool same = true;
    for (Usual const& row : USUALS)
        same = same && (!TreeOf(row.spell) || TreeOf(row.spell) == row.tree);
    Check(same, "signs and usual talents agree on the tree");

    auto const weight = [](std::uint32_t spell) { return WeightOf(TOOLS[ToolOf(spell)]); };
    Check(weight(DIVINE_SHIELD) > weight(LAY_ON_HANDS) && weight(LAY_ON_HANDS) > weight(MEDALLION) &&
              weight(MEDALLION) > weight(KICK) && weight(45438) == weight(DIVINE_SHIELD),
          "the big ones weigh most");
    Check(weight(DEEP_FREEZE) == 50 && weight(13809) == 20 && weight(55694) == 80 && weight(46968) == 50,
          "a short hard control weighs more than a snare");

    // One clock to keep: the medallion of the one it fights before another's shield, a kick for a caster
    constexpr std::uint32_t now = 5000;
    auto const kept = [](std::uint32_t first, std::uint32_t second, Watcher const& watcher)
    {
        Memory memory;
        NoteTool(Touch(memory, Enemy{1, Mage, Orc, 80}, now), ToolOf(first), now);
        NoteTool(Touch(memory, Enemy{2, Rogue, Orc, 80}, now), ToolOf(second), now);
        Forget(memory, Mind{1}, now + 1, watcher);
        return Watched(*UseOf(Find(memory, 1, now), ToolOf(first)), now + 1) ? first : second;
    };
    Check(kept(45438, MEDALLION, Watcher{false, 2}) == MEDALLION && kept(45438, MEDALLION, Watcher{false, 1}) == 45438,
          "the target's medallion before all, another's not");
    Check(kept(12472, KICK, Watcher{true, 1}) == KICK && kept(12472, KICK, Watcher{false, 1}) == 12472,
          "a caster watches the kick, a fighter the burst");
    Check(kept(42292, 59752, Watcher{false, 1}) == 42292 && kept(59752, 42292, Watcher{false, 2}) == 42292,
          "of equals the target's stays");
}

// Share in percent of 20,000 even draws for which `holds` is true
template <class HoldsFn>
int ShareOf(HoldsFn const& holds)
{
    std::mt19937 random(11);
    int count = 0;
    for (int i = 0; i < 20000; ++i)
        count += holds(Draws{static_cast<std::uint32_t>(random()), static_cast<std::uint32_t>(random()),
                             static_cast<std::uint32_t>(random())});
    return (count + 100) / 200;
}

void CheckError()
{
    ToolRow const& shield = TOOLS[ToolOf(DIVINE_SHIELD)];
    ToolRow const& kick = TOOLS[ToolOf(KICK)];
    Mind const weak = MindOf(1);
    Mind const best = MindOf(99);
    Mind const middle{3, 0, 20};  // the error of a use alone

    auto const within = [&](Mind const& mind, int pct)
    { return ShareOf([&](Draws const& draws) { return std::abs(OffPct(mind, shield, draws, false)) <= pct; }); };
    Check(std::abs(within(middle, 20) - 69) <= 3 && std::abs(within(middle, 40) - 96) <= 2 && within(middle, 50) == 100,
          "the error of a use is a bell, cut at its end");
    Check(within(best, 12) >= 65 && within(weak, 32) >= 60 && within(weak, 12) <= 35,
          "the weak err more than the best");

    // the bot's own error: with it alone, all uses are wrong the same way
    Mind const biased{3, 0, 0, 25};
    Check(OffPct(biased, shield, Draws{1, 0xFFFFFFFFu, 3}, false) ==
                  OffPct(biased, shield, Draws{9, 0xFFFFFFFFu, 4}, false) &&
              OffPct(biased, shield, Draws{1, 0xFFFFFFFFu, 3}, false) > 50 &&
              OffPct(biased, shield, Draws{1, 0, 3}, false) < -50,
          "a bot's lasting error is the same for every use");

    // late, by seconds and not by a share, and more under load; a short clock by no more than a quarter
    Mind const late{3, 0, 0, 0, 3, 10};
    Draws const even{0x7F7F8080u, 0x7F7F8080u, 1};
    Check(OffPct(late, shield, even, false) == -1 && OffPct(late, shield, even, true) == -3 &&
              OffPct(late, kick, even, true) == -20 && OffPct(late, TOOLS[ToolOf(LAY_ON_HANDS)], even, true) == -1,
          "a loaded bot notes it late");
    Check(OffPct(MindOf(0), shield, Draws{0, 0, 0}, true) == 0 && KeepOf(MindOf(0), 0) == 0,
          "full ability is never wrong");
    bool bounded = true;
    for (std::uint32_t end : {0u, 0xFFFFFFFFu})
        for (ToolRow const& row : TOOLS)
        {
            int const off = OffPct(weak, row, Draws{end, end, end}, true);
            bounded = bounded && off >= -LATE_MOST_PCT && off <= EARLY_MOST_PCT;
        }
    Check(bounded, "no clock is negative or more than twice as long");

    // half of the uses are gone after the half-life, a quarter left after two
    auto const kept = [](Mind const& mind, std::uint32_t seconds)
    { return ShareOf([&](Draws const& draws) { return KeepOf(mind, draws.keep) * KEEP_UNIT_MS > seconds * MS; }); };
    Check(std::abs(kept(weak, 300) - 50) <= 2 && std::abs(kept(weak, 600) - 25) <= 2 &&
              std::abs(kept(weak, 30) - 93) <= 2,
          "half of the uses last a half-life");
    Check(kept(best, 300) >= 91 && KeepOf(best, 0) * KEEP_UNIT_MS == KEEP_USE_MS && KeepOf(weak, 0xFFFFFFFFu) == 1,
          "the best seldom forget");
}

void CheckMind()
{
    Mind last = MindOf(1);
    Check(last.clocks == 1 && last.halfLifeS == 300 && last.errorPct == 20 && last.lastingPct == 25 && !last.vague,
          "the weakest watches one");
    bool rises = true;
    for (std::uint8_t ability = 2; ability <= 99; ++ability)
    {
        Mind const mind = MindOf(ability);
        rises = rises && mind.clocks >= last.clocks && mind.halfLifeS >= last.halfLifeS &&
                mind.errorPct <= last.errorPct && mind.lastingPct <= last.lastingPct && mind.lateS <= last.lateS &&
                mind.lateLoadedS <= last.lateLoadedS && mind.vague >= last.vague;
        last = mind;
    }
    Check(rises, "a higher ability keeps no less");
    Check(last.clocks == 6 && last.halfLifeS == 2700 && last.errorPct == 12 && !last.lastingPct && !last.lateS &&
              last.lateLoadedS == 2 && last.vague && MindOf(50).clocks == 3 && MindOf(25).halfLifeS == 450,
          "the best watches a handful, not all");
    auto const errs = [](std::uint8_t ability, int error, int lasting, int late, int loaded)
    {
        Mind const mind = MindOf(ability);
        return mind.errorPct == error && mind.lastingPct == lasting && mind.lateS == late && mind.lateLoadedS == loaded;
    };
    Check(errs(1, 20, 25, 3, 10) && errs(25, 19, 18, 3, 9) && errs(50, 18, 10, 2, 7) && errs(75, 15, 0, 0, 4) &&
              errs(99, 12, 0, 0, 2) && MindOf(75).clocks == 4 && MindOf(75).vague && !MindOf(74).vague,
          "the numbers of the table");
    Check(!MindOf(0).errorPct && !MindOf(0).halfLifeS && MindOf(0).clocks >= USES_MAX * RECORDS_MAX,
          "full ability forgets nothing");

    // without the time limit, the number alone
    auto const forget = [](Memory& memory, Mind const& mind, std::uint32_t nowMs) { Forget(memory, mind, nowMs); };
    for (std::size_t clocks : {1, 3, 7, 14})
        Check(KeepsTheWeighty(Mind{clocks}, forget), "keeps the weightiest " + std::to_string(clocks));
    Check(!KeepsTheWeighty(Mind{3}, ForgetOldest), "the wrong rule is caught");
}

void CheckTime()
{
    Enemy const paladin{1, Paladin, Human, 80};
    Memory memory;
    std::uint32_t const start = 1000;
    NoteTool(Touch(memory, paladin, start), ToolOf(DIVINE_SHIELD), start);
    Memory full = memory;
    Mind const weak = MindOf(1);
    NoteTool(Touch(memory, paladin, start), ToolOf(DIVINE_SHIELD), start, Kept{0, 9});
    std::uint32_t const until = start + 9 * KEEP_UNIT_MS;
    Forget(memory, weak, until - 1);
    Check(WeightsWatched(memory, until - 1).size() == 1, "remembered until its time");
    Forget(memory, weak, until);
    Check(WeightsWatched(memory, until).empty() && memory.records.front().known.test(ToolOf(DIVINE_SHIELD)),
          "then forgotten, but known");
    Forget(full, MindOf(0), start + 250 * MS);
    Check(WeightsWatched(full, start + 250 * MS).size() == 1, "full ability forgets nothing");

    // No room for a clock: the practised know that there was a use, the others take the tool for ready
    auto const chance = [&](Mind const& mind, std::uint32_t atMs)
    {
        Memory two;
        NoteTool(Touch(two, paladin, start), ToolOf(DIVINE_SHIELD), start);
        NoteTool(Touch(two, paladin, start), ToolOf(LAY_ON_HANDS), start);
        Forget(two, mind, start + 1);
        Record const* const record = Find(two, 1, start + 1);
        return Foresee(paladin, Look{}, record, Ask{BigHeal}, NONE_UNDER, Expects{}, atMs).chance;
    };
    Mind practised{1};
    practised.vague = true;
    Check(chance(Mind{1}, start + 2) == Chance::Ready, "without room it is ready again");
    Check(chance(practised, start + 2) == Chance::MayBe && chance(practised, start + 1200 * MS) == Chance::Ready,
          "the practised eye says maybe until the clock is over");

    // A vague use ends like any other: with its time, with a reset, and from the end of what it gave
    auto const vague = [&](std::uint8_t playerClass, std::uint32_t spell)
    {
        Record record;
        record.enemy = Enemy{1, playerClass, Human, 80};
        NoteTool(record, ToolOf(spell), start, Kept{0, 3});
        record.uses.front().state = UseState::Vague;
        return record;
    };
    Memory aged;
    Touch(aged, paladin, start) = vague(Paladin, DIVINE_SHIELD);
    Forget(aged, practised, start + 3 * KEEP_UNIT_MS);
    Check(UseOf(Find(aged, 1, start), ToolOf(DIVINE_SHIELD))->state == UseState::Forgotten,
          "a vague use is forgotten too");
    Record mage = vague(Mage, 45438);
    NoteTool(mage, ToolOf(11958), start + 5);
    Check(UseOf(&mage, ToolOf(45438))->state == UseState::Reset, "a reset clears a vague use");
    Record swift = vague(Druid, 17116);
    NoteEnd(swift, ToolOf(17116), start + 5000);
    Check(UseOf(&swift, ToolOf(17116))->atMs == start + 5000, "a vague clock too starts when the effect ends");
}

void CheckForesight()
{
    Enemy const paladin{1, Paladin, BloodElf, 80};
    Expects const all;
    std::uint32_t const now = 5000;
    Look const look;
    auto const chance =
        [&](Record const* record, std::uint32_t kinds, std::uint32_t nowMs, Enemy const& enemy, Expects const& expects)
    { return Foresee(enemy, look, record, Ask{kinds}, NONE_UNDER, expects, nowMs); };

    Check(chance(nullptr, Immunity, now, paladin, all).chance == Chance::Ready, "a paladin may have its shield");
    Check(chance(nullptr, Stealth, now, paladin, all).chance == Chance::None, "a paladin does not vanish");

    Memory memory;
    Record& record = Touch(memory, paladin, now);
    std::uint8_t const shield = ToolOf(DIVINE_SHIELD);
    ToolRow const& row = TOOLS[shield];
    NoteTool(record, shield, now);
    std::uint32_t const later = now + PALADIN_JUDGED_MS;
    Foresight const spent = chance(&record, Immunity, later, paladin, all);
    Check(spent.chance == Chance::Spent && spent.earliestMs == row.shortestS * MS - PALADIN_JUDGED_MS &&
              spent.latestMs == row.longestS * MS - PALADIN_JUDGED_MS,
          "its shield is spent, until its clocks");
    if (row.shortestS < row.longestS)
        Check(chance(&record, Immunity, now + row.shortestS * MS, paladin, all).chance == Chance::MayBe,
              "between the clocks it may be back");
    Check(chance(&record, Immunity, now + row.longestS * MS, paladin, all).chance == Chance::Ready, "then it is back");

    // early and late by the error, and the picture's other answers agree with it
    for (int off : {-30, 30})
    {
        NoteTool(record, shield, now, Kept{static_cast<std::int8_t>(off)});
        std::uint32_t const back = now + row.longestS * MS / 100 * static_cast<std::uint32_t>(100 - off);
        Check(chance(&record, Immunity, back - 1, paladin, all).chance != Chance::Ready &&
                  chance(&record, Immunity, back, paladin, all).chance == Chance::Ready,
              "the error moves its return by " + std::to_string(off));
        Check(!(KindsOf(paladin, &record, now + 1).ready & Immunity), "a wrong clock is still a clock");
    }

    // one of two ready is ready
    Enemy const mage{2, Mage, Undead, 80};
    Record& other = Touch(memory, mage, now);
    NoteTool(other, ToolOf(45438), now);
    Check(chance(&other, Immunity | Interrupt, later, mage, all).chance == Chance::Ready,
          "the strongest answer counts");

    // expectations
    Check(chance(nullptr, Escape, now, Enemy{3, Priest, Human, 80}, Expects{true, false}).chance == Chance::Ready,
          "a human has its birthright");
    Check(chance(&other, Stun, later, mage, all).chance == Chance::None, "a mage of no known tree has no stun");
    other.tree = 3;
    Check(chance(&other, Stun, later, mage, all).chance == Chance::Expected, "a frost mage is expected to");
    Check(chance(&other, Stun, later, mage, Expects{true, false}).chance == Chance::None, "not by one who knows less");
    NoteTool(other, ToolOf(DEEP_FREEZE), later);
    Check(chance(&other, Stun, later + 1, mage, all).chance == Chance::Spent, "seen used it is spent");

    Enemy const priest{4, Priest, DWARF, 80};
    Enemy const warlock{6, Warlock, Gnome, 80};
    Check(chance(nullptr, BreakControl, now, warlock, all).chance == Chance::Expected, "a medallion is expected");
    Check(chance(nullptr, BreakControl, now, warlock, Expects{false, true}).chance == Chance::None,
          "not by a beginner");
    Check(chance(nullptr, BreakControl, now, Enemy{6, Warlock, Gnome, 40}, all).chance == Chance::None,
          "not on a low level");
    Look const shadow{Form::Shadow, Weapon::Unknown};
    Check(Foresee(priest, shadow, nullptr, Ask{Horror}, NONE_UNDER, all, now).chance == Chance::Expected,
          "its form tells the tree");

    // what works on a mate, and what can be pressed under a control
    auto const asks = [&](Enemy const& enemy, Ask const& ask, UnderMasks const& under)
    { return Foresee(enemy, look, nullptr, ask, under, all, now).chance; };
    Enemy const warrior{5, Warrior, Orc, 80};
    Check(asks(paladin, Ask{Defence, 0, Whom::Mate}, NONE_UNDER) == Chance::Ready, "a paladin protects a mate");
    Check(asks(warrior, Ask{Defence, 0, Whom::Mate}, NONE_UNDER) == Chance::None, "a warrior's wall is its own");
    Check(asks(warrior, Ask{Escape, 0, Whom::Mate}, NONE_UNDER) == Chance::Ready &&
              asks(warrior, Ask{Escape, 0, Whom::Itself}, NONE_UNDER) == Chance::Expected,
          "Intervene helps a mate, itself only the medallion");
    UnderMasks under{};
    under[ToolOf(DIVINE_SHIELD)] = Stun | Fear;
    Check(asks(paladin, Ask{Immunity, Stun}, under) == Chance::Ready, "pressed in the stun");
    Check(asks(paladin, Ask{Immunity, Stun | Silence}, under) == Chance::None, "not under both");
    Check(asks(paladin, Ask{Defence, Stun}, under) == Chance::None, "the others are not");
}

// The spells as Spell.dbc has them (3.3.5a, build 12340)
void CheckPress()
{
    auto const immune = [](std::initializer_list<std::int32_t> mechanics)
    {
        std::uint32_t kinds = 0;
        for (std::int32_t const mechanic : mechanics)
            kinds |= KindOfMechanic(mechanic);
        return kinds;
    };
    std::uint32_t const every = LOSS_OF_CONTROL | Silence;
    Press press{45438};
    press.purges = true;
    press.immuneSchools = 1 | 126;
    Check(UnderOf(press) == every, "Ice Block under everything");
    press.immuneSchools = 1;  // Hand of Protection
    Check(UnderOf(press) == 0, "Hand of Protection under none, but what the physical school did");
    press = Press{18499, true};
    press.purges = true;
    press.immuneKinds = immune({5, 14, 30});
    Check(UnderOf(press) == (Silence | Fear), "Berserker Rage under a fear");
    press = Press{1953};
    press.purges = true;
    press.immuneKinds = immune({12, 7});
    Check(UnderOf(press) == Stun, "Blink under a stun, not under a silence");
    press = Press{7744, true};
    press.purges = true;
    press.immuneKinds = immune({5, 10, 1});
    Check(UnderOf(press) == (Silence | Fear | Charm), "Will of the Forsaken under fear, charm and sleep");
    press = Press{48792, true};
    press.immuneKinds = immune({12});
    Check(UnderOf(press) == Silence, "Icebound Fortitude not in a stun: it purges nothing");
    Check(UnderOf(Press{30823, true, true}) == (Silence | Stun), "a stun alone allows no horror");
    Check(UnderOf(Press{33206, true, true}) == Silence, "Pain Suppression asks for a glyph");
    Check(UnderOf(Press{19244}) == every, "a pet acts while its owner cannot");
    Check(UnderOf(Press{MEDALLION, true}) == every, "the medallion under everything");
}

void CheckStates()
{
    Enemy const rogue{7, Rogue, Human, 80};
    Memory memory;
    std::uint32_t const now = 9000;
    Record& record = Touch(memory, rogue, now);
    NoteTool(record, ToolOf(5277), now);   // Evasion
    NoteTool(record, ToolOf(59752), now);  // Every Man for Himself
    NoteTool(record, ToolOf(2983), now);   // Sprint
    NoteTool(record, ToolOf(14185), now);  // Preparation
    Back const defence = BackOf(record, Defence, now + 1);
    Check(defence.known && defence.latestMs == 0, "a reset tool is known to be back");
    Check(BackOf(record, Escape, now + 1).latestMs == 0, "and is the first of its kind back");
    Check(Foresee(rogue, Look{}, &record, Ask{Defence}, NONE_UNDER, Expects{}, now + 1).chance == Chance::Ready,
          "and ready");

    // Kick, which Preparation clears with a glyph alone; what a shown aura forbids; what an arena refuses
    auto const foresees = [&](Enemy const& enemy, Record const* of, Ask const& ask, std::uint32_t nowMs)
    { return Foresee(enemy, Look{}, of, ask, NONE_UNDER, Expects{}, nowMs); };
    NoteTool(record, ToolOf(1766), now);
    NoteTool(record, ToolOf(14185), now);
    Check(foresees(rogue, &record, Ask{Interrupt}, now + 1).chance == Chance::MayBe, "Kick may be back");
    Enemy paladin{8, Paladin, Human, 80};
    Record& holy = Touch(memory, paladin, now);
    NoteShut(holy, FORBEARANCE, 120 * MS, now);
    Foresight const shut = foresees(paladin, &holy, Ask{Immunity}, now + 20 * MS);
    Check(shut.chance == Chance::Spent && shut.earliestMs == 100 * MS && shut.latestMs == 100 * MS,
          "Forbearance rules the shield out for its time");
    NoteTool(holy, ToolOf(642), now, Kept{30});
    Check(foresees(paladin, &holy, Ask{BigHeal | Immunity, 0, Whom::Itself}, now + 1).chance == Chance::Spent,
          "and Lay on Hands on itself");
    Check(foresees(paladin, &holy, Ask{BigHeal | Immunity}, now + 1).chance == Chance::Ready, "but not on a mate");
    paladin.arena = true;
    Check(foresees(paladin, &holy, Ask{BigHeal}, now + 1).chance == Chance::None, "nor in an arena at all");
    // expected, never seen, but the Will of the Forsaken holds it back
    Enemy const undead{9, Warlock, Undead, 80};
    Record& willed = Touch(memory, undead, now);
    NoteTool(willed, ToolOf(7744), now);
    Check(foresees(undead, &willed, Ask{BreakControl}, now + 1).chance == Chance::Spent &&
              foresees(undead, &willed, Ask{BreakControl}, now + 45 * MS).chance == Chance::Expected,
          "the expected medallion after the Will");

    NoteTool(record, ToolOf(5277), now);
    Forget(memory, Mind{0, KEEP_USE_MS, 0}, now + 1);
    Use const* const use = UseOf(&record, ToolOf(5277));
    Check(use && use->state == UseState::Forgotten && !BackOf(record, Defence, now + 1).known &&
              !OnCooldown(TOOLS[ToolOf(5277)], use, now + 1),
          "a forgotten use tells no clock, but stays seen");
}
}  // namespace

int main()
{
    CheckTables();
    CheckError();
    CheckMind();
    CheckTime();
    CheckForesight();
    CheckPress();
    CheckStates();
    std::cout << "enemy-foresight: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
