/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Class matchups VM1: src/Ai/Awareness/EnemyPictureRules.h. The tool table against Spell.dbc (argument 1: the dbc
// folder): each spell exists, its longest clock is its cooldown, a trained tool's level is the spell's; the auras that
// forbid a tool, the clocks tools share, the clocks that start at an effect's end and what arenas refuse. By random
// histories of an enemy that has any legal talents: a kind is never ready and spent at once; it is never spent while a
// tool of it, whose casts the bot saw, is ready; a chosen tool counts only once seen; equal public events with other
// hidden facts give equal answers; the clock's wrap changes nothing. A wrong rule, the longest clock for a danger, must
// be caught. Exit code 1 on a failed check.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "EnemyPictureRules.h"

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

constexpr std::uint32_t MEDALLION = 42292;  // its cooldown is the item's, not in Spell.dbc

struct SpellRow
{
    std::uint32_t cooldownMs = 0;
    std::uint32_t level = 0;
    std::uint32_t category = 0;
    std::uint32_t categoryMs = 0;
    std::uint32_t attributes = 0;
    std::uint32_t attributes4 = 0;
    std::uint32_t forbidding = 0;  // the aura on the caster that forbids it
    std::string name;
};

// The few columns of Spell.dbc this test asks for
std::map<std::uint32_t, SpellRow> ReadSpells(std::string const& folder)
{
    constexpr std::size_t HEADER = 20;
    constexpr std::size_t CATEGORY = 1;
    constexpr std::size_t ATTRIBUTES = 4;
    constexpr std::size_t FORBIDDING = 26;
    constexpr std::size_t RECOVERY = 29;
    constexpr std::size_t CATEGORY_RECOVERY = 30;
    constexpr std::size_t SPELL_LEVEL = 39;
    constexpr std::size_t NAME = 136;
    std::ifstream file(folder + "/Spell.dbc", std::ios::binary);
    std::vector<char> const data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::map<std::uint32_t, SpellRow> spells;
    if (data.size() < HEADER || std::memcmp(data.data(), "WDBC", 4) != 0)
        return spells;
    auto const word = [&data](std::size_t at)
    {
        std::uint32_t value = 0;
        std::memcpy(&value, data.data() + at, sizeof(value));
        return value;
    };
    std::size_t const rows = word(4);
    std::size_t const rowSize = word(12);
    std::size_t const strings = HEADER + rows * rowSize;
    for (std::size_t i = 0; i < rows; ++i)
    {
        std::size_t const at = HEADER + i * rowSize;
        spells[word(at)] = {std::max(word(at + RECOVERY * 4), word(at + CATEGORY_RECOVERY * 4)),
                            word(at + SPELL_LEVEL * 4),
                            word(at + CATEGORY * 4),
                            word(at + CATEGORY_RECOVERY * 4),
                            word(at + ATTRIBUTES * 4),
                            word(at + (ATTRIBUTES + 4) * 4),
                            word(at + FORBIDDING * 4),
                            data.data() + strings + word(at + NAME * 4)};
    }
    return spells;
}

// The level a talent's spell opens at, by its row
std::map<std::uint32_t, std::uint32_t> ReadTalents(std::string const& folder)
{
    constexpr std::size_t HEADER = 20;
    constexpr std::uint32_t FIRST_LEVEL = 10;
    constexpr std::uint32_t LEVELS_PER_ROW = 5;
    std::ifstream file(folder + "/Talent.dbc", std::ios::binary);
    std::vector<char> const data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::map<std::uint32_t, std::uint32_t> levels;
    if (data.size() < HEADER || std::memcmp(data.data(), "WDBC", 4) != 0)
        return levels;
    auto const word = [&data](std::size_t at)
    {
        std::uint32_t value = 0;
        std::memcpy(&value, data.data() + at, sizeof(value));
        return value;
    };
    for (std::size_t i = 0; i < word(4); ++i)
    {
        std::size_t const at = HEADER + i * word(12);
        levels[word(at + 4 * 4)] = FIRST_LEVEL + LEVELS_PER_ROW * word(at + 2 * 4);  // its first rank, its row
    }
    return levels;
}

void Table(std::string const& folder)
{
    std::map<std::uint32_t, std::uint32_t> const talents = ReadTalents(folder);
    Check(talents.size() > 800, "table: Talent.dbc read");
    std::map<std::uint32_t, SpellRow> const spells = ReadSpells(folder);
    Check(spells.size() > 40000, "table: Spell.dbc read");
    for (std::size_t i = 0; i < TOOLS.size(); ++i)
    {
        ToolRow const& row = TOOLS[i];
        auto const found = spells.find(row.spell);
        if (found == spells.end())
        {
            Check(false, "table: spell " + std::to_string(row.spell) + " exists");
            continue;
        }
        SpellRow const& spell = found->second;
        std::string const name = spell.name + " (" + std::to_string(row.spell) + ")";
        // the glyph of Psychic Scream alone makes a clock longer
        std::uint32_t const longerMs = row.spell == 8122 ? 8 * MS : 0;
        Check(row.spell == MEDALLION || spell.cooldownMs + longerMs == row.longestS * MS,
              "table: " + name + " longest clock, the game has " + std::to_string(spell.cooldownMs));
        Check(row.shortestS <= row.longestS && (row.shortestS > 0) == (row.longestS > 0),
              "table: " + name + " shortest");
        Check(row.has == Has::Chosen || row.race != AnyRace || spell.level == row.level,
              "table: " + name + " level, the game has " + std::to_string(spell.level));
        auto const talent = talents.find(row.spell);
        Check(talent == talents.end() ||
                  (row.has == Has::Chosen && (row.playerClass == DeathKnight || talent->second == row.level)),
              "table: " + name + " is a talent of its level");
        Check(row.kinds != 0 && row.kinds < (1u << TOOL_KINDS), "table: " + name + " kinds");
        Check(ToolOf(row.spell) == i, "table: " + name + " stands once");

        Check(StartsAtEnd(row.spell) == ((spell.attributes & 0x02000000) != 0), "table: " + name + " clock's start");
        // Spell::CheckCast: what takes ten minutes, unless it says that it may, and what says that it may not
        bool const refused =
            (spell.cooldownMs >= 600 * MS && !(spell.attributes4 & 0x00020000)) || (spell.attributes4 & 0x00010000);
        Enemy owner{1, row.playerClass, row.race, 80};
        Check(row.playerClass == AnyClass || row.race != AnyRace || Fits(row, owner), "table: " + name + " fits");
        owner.arena = true;
        Check(row.playerClass == AnyClass || row.race != AnyRace || Fits(row, owner) != refused,
              "table: " + name + " in an arena");
        // the mark 61988 stands only beside Forbearance or the other mark
        std::uint32_t const forbidding = spell.forbidding == 61988 ? WRATH_MARK : spell.forbidding;
        Check(ShutterOf(forbidding) == SHUTTERS.size() || Shuts(forbidding, row.spell),
              "table: " + name + " is forbidden by " + std::to_string(spell.forbidding));
        SharedClock const* const shared = SharedOf(row.spell);
        Check(!shared || shared->group == 1 || shared->longestS * MS == spell.categoryMs,
              "table: " + name + " shared clock, the game has " + std::to_string(spell.categoryMs));
        for (ToolRow const& other : TOOLS)
        {
            if (row.spell == 33395 || other.spell == 33395)
                continue;  // the elemental's Freeze: another caster's clock
            auto const second = spells.find(other.spell);
            if (other.spell == row.spell || other.playerClass != row.playerClass || other.playerClass == AnyClass ||
                second == spells.end())
                continue;
            SharedClock const* const its = SharedOf(other.spell);
            Check((shared && its && shared->group == its->group) ==
                      (spell.category && spell.categoryMs && second->second.category == spell.category),
                  "table: " + name + " shares a clock with " + second->second.name);
        }
    }
    Check(ToolOf(133) == NO_TOOL && ToolOf(0) == NO_TOOL, "table: any other spell is no tool");
}

constexpr std::array<std::uint8_t, 10> CLASSES = {Warrior,     Paladin, Hunter, Rogue,   Priest,
                                                  DeathKnight, Shaman,  Mage,   Warlock, Druid};
constexpr std::array<std::uint8_t, 8> RACES = {Human, Orc, NightElf, Undead, Tauren, Gnome, Troll, BloodElf};

// A real enemy: its hidden facts are which chosen tools it has and how short its clocks are
struct Real
{
    Enemy enemy;
    std::vector<bool> has;
    std::vector<std::uint32_t> clockMs;
    std::vector<std::uint32_t> backMs;  // when each is ready, on the test's own clock

    Real(std::mt19937& random, std::uint64_t guid)
    {
        auto const draw = [&random](std::uint32_t below) { return static_cast<std::uint32_t>(random() % below); };
        enemy.guid = guid;
        enemy.playerClass = CLASSES[draw(CLASSES.size())];
        enemy.race = RACES[draw(RACES.size())];
        enemy.level = static_cast<std::uint8_t>(10 + draw(71));
        for (ToolRow const& row : TOOLS)
        {
            bool const chosen = draw(2) != 0;
            std::uint32_t const spread = static_cast<std::uint32_t>(row.longestS - row.shortestS) + 1;
            has.push_back(Fits(row, enemy) && (row.has == Has::Trained || chosen));
            clockMs.push_back((row.shortestS + draw(spread)) * MS);
            backMs.push_back(0);
        }
    }

    bool Ready(std::size_t tool, std::uint32_t atMs) const { return has[tool] && atMs >= backMs[tool]; }

    void Press(std::size_t tool, std::uint32_t atMs)
    {
        backMs[tool] = atMs + clockMs[tool];
        // a talent that shortens a tool's clock shortens the one it shares
        if (SharedClock const* const shared = SharedOf(TOOLS[tool].spell))
            for (std::size_t i = 0; i < TOOLS.size(); ++i)
                if (SharedClock const* const other = SharedOf(TOOLS[i].spell);
                    i != tool && other && other->group == shared->group)
                    backMs[i] = std::max(
                        backMs[i],
                        atMs + (shared->longestS == TOOLS[tool].longestS ? clockMs[tool] : shared->longestS * MS));
        for (std::size_t i = 0; i < TOOLS.size(); ++i)
            if (Clears(TOOLS[tool], TOOLS[i]))
                backMs[i] = 0;
    }
};

struct Counts
{
    std::uint64_t bothHold = 0;
    std::uint64_t spentButReady = 0;
    std::uint64_t unseenChosen = 0;
    std::uint64_t spent = 0;
    std::uint64_t ready = 0;
    std::uint64_t wrongClock = 0;  // what the wrong rule would have called spent though it was ready
    std::uint64_t wrap = 0;
};

// The wrong rule: spent by the longest clock
std::uint32_t WrongSpent(Enemy const& enemy, Record const& record, std::uint32_t nowMs)
{
    std::uint32_t used = 0;
    std::uint32_t ready = 0;
    for (std::size_t i = 0; i < TOOLS.size(); ++i)
    {
        if (!Fits(TOOLS[i], enemy) || (TOOLS[i].has == Has::Chosen && !record.known.test(i)))
            continue;
        Use const* const use = UseOf(&record, static_cast<std::uint8_t>(i));
        (use && Since(use->atMs, nowMs) < TOOLS[i].longestS * MS ? used : ready) |= TOOLS[i].kinds;
    }
    return used & ~ready;
}

void Histories()
{
    constexpr std::uint32_t HISTORIES = 100000;
    constexpr std::uint32_t STEPS = 24;
    std::mt19937 random(20261223);
    Counts counts;
    for (std::uint32_t history = 0; history < HISTORIES; ++history)
    {
        Real real(random, history + 1);
        // One history on a clock that wraps in its middle, the same one far from the wrap
        std::uint32_t const wrapStart = 0u - 150 * MS;
        std::uint32_t const plainStart = 5000 * MS;
        Memory wrapped;
        Memory plain;
        std::uint32_t atMs = 0;
        for (std::uint32_t step = 0; step < STEPS; ++step)
        {
            atMs += static_cast<std::uint32_t>(random() % (20 * MS));
            std::size_t const tool = random() % TOOLS.size();
            std::size_t press = TOOLS.size();
            for (std::size_t i = 0; i < TOOLS.size() && press == TOOLS.size(); ++i)
                if (real.Ready((tool + i) % TOOLS.size(), atMs))
                    press = (tool + i) % TOOLS.size();
            if (press < TOOLS.size())
            {
                real.Press(press, atMs);
                NoteTool(Touch(wrapped, real.enemy, wrapStart + atMs), static_cast<std::uint8_t>(press),
                         wrapStart + atMs);
                NoteTool(Touch(plain, real.enemy, plainStart + atMs), static_cast<std::uint8_t>(press),
                         plainStart + atMs);
            }
            atMs += static_cast<std::uint32_t>(random() % (20 * MS));
            Record const* const record = Find(plain, real.enemy.guid, plainStart + atMs);
            Kinds const kinds = KindsOf(real.enemy, record, plainStart + atMs);
            Kinds const other = KindsOf(real.enemy, Find(wrapped, real.enemy.guid, wrapStart + atMs), wrapStart + atMs);
            counts.wrap += kinds.ready != other.ready || kinds.spent != other.spent || kinds.may != other.may;
            counts.bothHold += (kinds.ready & kinds.spent) != 0;
            counts.spent += kinds.spent != 0;
            counts.ready += kinds.ready != 0;
            std::uint32_t reallyReady = 0;
            std::uint32_t allowed = 0;
            for (std::size_t i = 0; i < TOOLS.size(); ++i)
            {
                bool const seen = record && record->known.test(i);
                if (real.Ready(i, atMs) && (TOOLS[i].has == Has::Trained || seen))
                    reallyReady |= TOOLS[i].kinds;
                if (Fits(TOOLS[i], real.enemy) && (TOOLS[i].has == Has::Trained || seen))
                    allowed |= TOOLS[i].kinds;
            }
            counts.spentButReady += (kinds.spent & reallyReady) != 0;
            counts.unseenChosen += (kinds.may & ~allowed) != 0;
            if (record)
                counts.wrongClock += (WrongSpent(real.enemy, *record, plainStart + atMs) & reallyReady) != 0;
        }
    }
    Check(counts.spent > HISTORIES && counts.ready > HISTORIES, "histories: both answers come up often");
    Check(counts.bothHold == 0, "histories: a kind is never ready and spent at once");
    Check(counts.spentButReady == 0, "histories: spent never holds while a seen tool of the kind is ready, broken " +
                                         std::to_string(counts.spentButReady));
    Check(counts.unseenChosen == 0, "histories: a chosen tool counts only once seen");
    Check(counts.wrap == 0, "histories: the clock's wrap changes nothing");
    Check(counts.wrongClock > 0, "mutant: the longest clock is caught");
}

// Two enemies alike in all that shows: the same answers until one shows a tool the other does not
void SamePicture()
{
    std::mt19937 random(7);
    std::uint32_t differs = 0;
    std::uint32_t tells = 0;
    for (std::uint32_t pair = 0; pair < 20000; ++pair)
    {
        Real first(random, 1);
        Real second(random, 1);
        second.enemy = first.enemy;
        Memory ofFirst;
        Memory ofSecond;
        std::uint32_t nowMs = 1000 * MS;
        for (std::uint32_t step = 0; step < 6; ++step)
        {
            nowMs += 7 * MS;
            std::uint8_t const tool = static_cast<std::uint8_t>(random() % TOOLS.size());
            if (Fits(TOOLS[tool], first.enemy))
            {
                NoteTool(Touch(ofFirst, first.enemy, nowMs), tool, nowMs);
                NoteTool(Touch(ofSecond, second.enemy, nowMs), tool, nowMs);
            }
            Kinds const a = KindsOf(first.enemy, Find(ofFirst, 1, nowMs), nowMs);
            Kinds const b = KindsOf(second.enemy, Find(ofSecond, 1, nowMs), nowMs);
            differs += a.may != b.may || a.ready != b.ready || a.spent != b.spent;
        }
        for (std::size_t i = 0; i < TOOLS.size(); ++i)
            if (Fits(TOOLS[i], first.enemy) && TOOLS[i].has == Has::Chosen)
            {
                std::uint32_t const before = KindsOf(first.enemy, Find(ofFirst, 1, nowMs), nowMs).may;
                NoteTool(Touch(ofFirst, first.enemy, nowMs), static_cast<std::uint8_t>(i), nowMs);
                tells += KindsOf(first.enemy, Find(ofFirst, 1, nowMs), nowMs).may != before;
            }
    }
    Check(differs == 0, "same picture: other talents, the same answers");
    Check(tells > 0, "same picture: a tell changes them");
}

// pvp-2 VZ10: the burst an enemy shows is the latest use of a tool tagged Burst within the window
void ShownBurst()
{
    Memory memory;
    Enemy enemy;
    enemy.guid = 7;
    std::uint32_t const start = 100000;
    Record& record = Touch(memory, enemy, start);
    Check(!BurstWithin(nullptr, start, 6000) && !BurstWithin(&record, start, 6000), "nothing seen shows no burst");
    NoteTool(record, ToolOf(1766), start);
    Check(!BurstWithin(&record, start, 6000), "a kick is no burst");
    NoteTool(record, ToolOf(1719), start);
    Check(BurstWithin(&record, start + 6000, 6000), "Recklessness shows for the window");
    Check(!BurstWithin(&record, start + 6001, 6000), "and no longer");
    NoteTool(record, ToolOf(12292), start + 2000);
    Use const* const latest = BurstWithin(&record, start + 3000, 6000);
    Check(latest && latest->atMs == start + 2000, "the latest burst is the one shown");
}

void Examples()
{
    std::uint32_t const start = 1000 * MS;
    Memory memory;
    Enemy const mage{5, Mage, Undead, 40};
    Kinds kinds = KindsOf(mage, nullptr, start);
    Check((kinds.ready & Escape) && (kinds.ready & Immunity) && !(kinds.may & Burst), "mage 40: by class and level");
    NoteTool(Touch(memory, mage, start), ToolOf(1953), start);
    kinds = KindsOf(mage, Find(memory, 5, start + 14 * MS), start + 14 * MS);
    Check((kinds.spent & Escape) && !(kinds.ready & Escape), "mage 40: Blink seen, no escape for 15 s");
    kinds = KindsOf(mage, Find(memory, 5, start + 15 * MS), start + 15 * MS);
    Check((kinds.ready & Escape) && !(kinds.spent & Escape), "mage 40: and back then");
    Check(!(KindsOf({6, Mage, Gnome, 40}, nullptr, start).spent), "nobody seen, nothing spent");
    Check(!(KindsOf({6, Mage, Troll, 19}, nullptr, start).may & (Escape | Interrupt)), "mage 19: neither yet");

    Enemy const rogue{9, Rogue, Orc, 80};
    Record& record = Touch(memory, rogue, start);
    NoteTool(record, ToolOf(1856), start);
    NoteTool(record, ToolOf(2983), start);
    Check(KindsOf(rogue, &record, start + MS).spent & Escape, "rogue: Vanish and Sprint seen, no escape");
    NoteTool(record, ToolOf(14185), start + 2 * MS);
    Check(KindsOf(rogue, &record, start + 3 * MS).ready & Escape, "rogue: Preparation gives them back");
    Check(!(KindsOf(rogue, &record, start + 3 * MS).spent & Escape), "rogue: and nothing is spent");

    NoteTool(record, ToolOf(1766), start + 10 * MS);
    Back const back = BackOf(record, Interrupt, start + 14 * MS);
    Check(back.known && back.earliestMs == 6 * MS && back.latestMs == 6 * MS, "Kick: back in 6 s");
    Check(!BackOf(record, Disarm, start).known, "a kind not seen is not known");
    Check(!Find(memory, 5, start + FORGET_MS + 16 * MS + MS), "an enemy not seen for ten minutes is forgotten");

    for (std::uint64_t guid = 100; guid < 100 + RECORDS_MAX; ++guid)
        Touch(memory, Enemy{guid, Priest, Troll, 80}, start + 20 * MS);
    Check(!Find(memory, 9, start + 20 * MS) && Find(memory, 100, start + 20 * MS), "the oldest give way");

    // What else keeps a tool back
    Enemy const paladin{20, Paladin, Human, 80};
    Record& holy = Touch(memory, paladin, start);
    std::uint8_t const shield = ToolOf(642);
    std::uint8_t const hands = ToolOf(633);
    NoteShut(holy, FORBEARANCE, 120 * MS, start);
    Check(LeftOf(&holy, shield, true, start + 20 * MS).earliestMs == 100 * MS, "Forbearance: no Divine Shield");
    Check(LeftOf(&holy, hands, false, start).earliestMs && !LeftOf(&holy, hands, true, start).earliestMs,
          "Forbearance: Lay on Hands on a mate alone");
    Check(!LeftOf(&holy, ToolOf(31884), false, start).latestMs, "Forbearance alone leaves Avenging Wrath");
    Check(!LeftOf(&holy, shield, false, start + 120 * MS).latestMs, "Forbearance runs out");
    NoteShut(holy, WRATH_MARK, 30 * MS, start + 200 * MS);
    Check(LeftOf(&holy, shield, false, start + 201 * MS).latestMs == 29 * MS &&
              LeftOf(&holy, ToolOf(31884), false, start + 201 * MS).latestMs == 29 * MS,
          "Avenging Wrath's mark forbids the immunities and itself");
    NoteShut(holy, WRATH_MARK, 0, start + 201 * MS);
    NoteTool(holy, shield, start);
    Check(LeftOf(&holy, shield, false, start + MS).earliestMs == 239 * MS, "and shortens no running clock");
    NoteShut(holy, FORBEARANCE, 0, start + 2 * MS);
    Check(!LeftOf(&holy, hands, false, start + 2 * MS).latestMs, "one that left forbids nothing");

    Record& cold = Touch(memory, Enemy{21, Mage, Undead, 80}, start);
    NoteTool(cold, ToolOf(45438), start);
    NoteShut(cold, HYPOTHERMIA, 30 * MS, start);
    NoteTool(cold, ToolOf(11958), start + 10 * MS);
    Check(LeftOf(&cold, ToolOf(45438), true, start + 10 * MS).latestMs == 20 * MS &&
              !LeftOf(&cold, ToolOf(45438), true, start + 30 * MS).latestMs,
          "Cold Snap gives no Ice Block under Hypothermia");
    NoteTool(cold, ToolOf(42292), start);
    Check(LeftOf(&cold, ToolOf(7744), true, start + 5 * MS).earliestMs == 40 * MS, "the medallion holds the Will back");
    NoteTool(cold, ToolOf(7744), start + 100 * MS);
    Check(LeftOf(&cold, ToolOf(42292), true, start + 110 * MS).earliestMs == 35 * MS, "and the Will the medallion");
    NoteTool(cold, ToolOf(11129), start);
    NoteEnd(cold, ToolOf(11129), start + 9 * MS);
    Check(LeftOf(&cold, ToolOf(11129), true, start + 9 * MS).latestMs == 120 * MS,
          "Combustion's clock starts at its end");

    Record& thief = Touch(memory, Enemy{22, Rogue, Orc, 80}, start);
    NoteTool(thief, ToolOf(1766), start);
    NoteTool(thief, ToolOf(14185), start + MS);
    Left const kick = LeftOf(&thief, ToolOf(1766), true, start + 2 * MS);
    Check(!kick.earliestMs && kick.latestMs == 8 * MS, "Preparation may give Kick back");
    for (Use& use : thief.uses)
        use.state = use.tool == ToolOf(1766) ? UseState::Forgotten : use.state;
    NoteTool(thief, ToolOf(14185), start + 3 * MS);
    Check(!LeftOf(&thief, ToolOf(1766), true, start + 4 * MS).latestMs, "and recalls no forgotten one");

    NoteLock(record, 32, 4 * MS, start);
    Check(LockedSchools(record, start + 3 * MS) == 32 && LockedSchools(record, start + 4 * MS) == 0, "a lock ends");
    NoteLock(record, 8, 5 * MS, start + 10 * MS);
    NoteLock(record, 64, 5 * MS, start + 12 * MS);
    Check(LockedSchools(record, start + 13 * MS) == (8 | 64) && LockedSchools(record, start + 15 * MS) == 64 &&
              LockedSchools(record, start + 17 * MS) == 0,
          "two locks of two schools run side by side, each to its own end");

    // The bot's own locks: nature (8), 2 s later arcane (64)
    Locks locks;
    locks.Note(8, 5 * MS, start);
    Check(locks.LeftOfAll(8, start + MS) == 4 * MS && locks.LeftOfAll(8 | 64, start + MS) == 0,
          "with one of two schools locked the other is free");
    locks.Note(64, 5 * MS, start + 2 * MS);
    Check(locks.LeftOfAll(8 | 64, start + 3 * MS) == 2 * MS, "with both locked the first to end counts");
    locks.Note(8, 5 * MS, start + 3 * MS);
    Check(locks.LeftOfAll(8, start + 4 * MS) == MS, "a school that is locked keeps its clock");
    Check(locks.LeftOfAll(8 | 64, start + 5 * MS) == 0 && locks.LeftOfAll(64, start + 5 * MS) == 2 * MS,
          "a lock of one school ends alone");
    Check(locks.LeftOfAll(0, start + 3 * MS) == 0, "no school, no lock");
}

// A kick seen used takes its kicker out for the window, whichever tool rows are interrupts too
void Kicks()
{
    constexpr std::uint32_t WINDOW_MS = 8 * MS;
    std::uint32_t const start = 1000 * MS;
    std::size_t kicks = 0;
    for (std::size_t tool = 0; tool < TOOLS.size(); ++tool)
    {
        ToolRow const& row = TOOLS[tool];
        kicks += IsKick(row.spell);
        Check(!IsKick(row.spell) || ((row.kinds & Interrupt) && !(row.kinds & (Stun | Closer))),
              "kick " + std::to_string(row.spell) + ": an interrupt that neither stuns nor charges");
        Record record;
        NoteTool(record, static_cast<std::uint8_t>(tool), start);
        Check(KickedWithin(&record, start + 100, WINDOW_MS) == IsKick(row.spell),
              "tool " + std::to_string(row.spell) + ": counts as a kick seen used or not");
    }
    Check(kicks == 9, "kicks: all nine are tools of the table");

    Memory memory;
    Record& rogue = Touch(memory, Enemy{30, Rogue, Orc, 80}, start);
    Touch(memory, Enemy{31, Rogue, Orc, 80}, start);
    NoteTool(rogue, ToolOf(1766), start);
    auto const kicked = [&](std::uint64_t guid, std::uint32_t nowMs)
    { return KickedWithin(Find(memory, guid, nowMs), nowMs, WINDOW_MS); };
    Check(kicked(30, start + WINDOW_MS) && !kicked(30, start + WINDOW_MS + 1), "kicks: out of mind after the window");
    Check(!kicked(31, start + 100) && !kicked(32, start + 100), "kicks: another enemy's kick is not this one's");
    NoteTool(rogue, ToolOf(14185), start + MS);
    Check(kicked(30, start + 2 * MS), "kicks: Preparation gives Kick back by a glyph alone");
    auto const isKick = [](Use const& use) { return use.tool == ToolOf(1766); };
    Use& kick = *std::find_if(rogue.uses.begin(), rogue.uses.end(), isKick);
    kick.state = UseState::Vague;
    Check(kicked(30, start + 2 * MS), "kicks: one whose clock is vague was still seen");
    kick.state = UseState::Forgotten;
    Check(!kicked(30, start + 2 * MS), "kicks: a forgotten one counts no more");
    NoteTool(rogue, ToolOf(1766), 0xFFFFFFFF - MS);
    Check(KickedWithin(&rogue, MS, WINDOW_MS), "kicks: the clock's wrap changes nothing");
}

void Styles()
{
    Record record;
    Enemy const paladin{1, Paladin, Human, 60};
    Enemy const shaman{1, Shaman, Orc, 60};
    Enemy const priest{1, Priest, Undead, 60};
    Enemy const druid{1, Druid, Tauren, 60};
    record.enemy = paladin;
    Check(StyleOf({1, Rogue, Orc, 60}, {}, nullptr) == Style::Melee &&
              StyleOf({1, Mage, Orc, 60}, {}, nullptr) == Style::Ranged,
          "style: by class");
    Check(StyleOf(paladin, {Form::None, Weapon::Shield}, nullptr) == Style::Unknown,
          "style: a shield says nothing yet");
    Check(StyleOf(paladin, {Form::None, Weapon::TwoHand}, nullptr) == Style::Melee, "style: a two-hander is a fighter");
    Check(!DeepMana(5000, 0) && !DeepMana(349, 100) && DeepMana(350, 100), "style: a caster's mana bar");
    Check(StyleOf(paladin, {Form::None, Weapon::Shield, true}, nullptr) == Style::Healer &&
              StyleOf(paladin, {Form::None, Weapon::TwoHand, true}, nullptr) == Style::Melee,
          "style: a caster's mana behind a shield is a healer's");
    NoteHeal(record, 2, 1, 5);
    Check(StyleOf(paladin, {Form::None, Weapon::Shield}, &record) == Style::Unknown,
          "style: a heal on itself is no tell");
    NoteHeal(record, 2, 77, 6);
    Check(StyleOf(paladin, {Form::None, Weapon::Shield}, &record) == Style::Healer && record.healReceiver == 77,
          "style: a heal on a friend is one");
    for (int i = 0; i < 5; ++i)
        NoteDamage(record, 2);
    Check(StyleOf(paladin, {Form::None, Weapon::TwoHand}, &record) == Style::Melee,
          "style: much more damage outweighs it");
    Record caster;
    NoteDamage(caster, 8);
    Check(StyleOf(shaman, {Form::None, Weapon::Staff}, &caster) == Style::Ranged,
          "style: a shaman that throws lightning");
    Check(StyleOf(shaman, {Form::None, Weapon::TwoWeapons}, &caster) == Style::Melee, "style: two weapons go before");
    Check(StyleOf(priest, {}, nullptr) == Style::Unknown &&
              StyleOf(priest, {Form::Shadow, Weapon::Staff}, nullptr) == Style::Ranged,
          "style: a priest by its form");
    Check(StyleOf(druid, {Form::Animal, Weapon::Staff}, &caster) == Style::Melee &&
              StyleOf(druid, {Form::Tree, Weapon::Staff}, nullptr) == Style::Healer &&
              StyleOf(druid, {Form::Travel, Weapon::Staff}, nullptr) == Style::Unknown,
          "style: a druid by its form");
    Check(StyleOf(druid, {Form::None, Weapon::TwoHand}, &caster) == Style::Unknown &&
              StyleOf(druid, {Form::None, Weapon::Staff}, &caster) == Style::Ranged,
          "style: a druid out of form with a cat's two-hander stays open");
    Check(StyleOf(priest, {Form::None, Weapon::Staff, true}, nullptr) == Style::Healer &&
              StyleOf(priest, {Form::Shadow, Weapon::Staff, true}, nullptr) == Style::Ranged &&
              StyleOf(priest, {Form::None, Weapon::Staff, true}, &caster) == Style::Ranged &&
              StyleOf(druid, {Form::None, Weapon::Staff, true}, nullptr) == Style::Healer &&
              StyleOf(druid, {Form::Moonkin, Weapon::Staff, true}, nullptr) == Style::Ranged &&
              StyleOf(shaman, {Form::None, Weapon::Shield, true}, nullptr) == Style::Unknown,
          "style: before the first cast by form and mana bar, a shaman's tells nothing");
    Check(HurtsOf(shaman, {Form::None, Weapon::TwoWeapons}, nullptr) == (PHYSICAL | MAGIC) &&
              HurtsOf(druid, {Form::Animal, Weapon::Staff}, nullptr) == PHYSICAL &&
              HurtsOf({1, Warlock, Orc, 60}, {}, nullptr) == MAGIC,
          "hurts: by class and form");
    Record many;
    for (int i = 0; i < 5000; ++i)
        NoteDamage(many, 16 | 4);
    Check(many.damageCasts[2] == many.damageCasts[4] && many.damageCasts[2] < SCHOOL_COUNT_MAX,
          "schools: the counts stay in range");
}

void Shields()
{
    Shot const bolt{true, false, false};
    Shot const nova{true, true, false};
    Shot const arrow{false, false, false};
    Check(!TurnsAway(0, bolt) && !TurnsAway(0, arrow), "shields: none stops nothing");
    Check(TurnsAway(Reflects, bolt) && !TurnsAway(Reflects, nova) && !TurnsAway(Reflects, arrow),
          "shields: a reflection takes a spell at one target");
    Check(TurnsAway(Deflects, bolt) && TurnsAway(Deflects, arrow), "shields: a deflection takes shots too");
    Check(!TurnsAway(Deflects, {true, false, true}) && !TurnsAway(Deflects, {false, false, true}),
          "shields: a deflection only from the front");
    Check(TurnsAway(Repels, {true, true, true}) && !TurnsAway(Repels, arrow), "shields: a cloak takes every spell");
    Check(TurnsAway(Soaks, bolt) && !TurnsAway(Soaks, arrow), "shields: an absorbing shell takes spells");
    Shot const sure{true, false, false, true, false};
    Shot const purge{true, false, false, false, true};
    Check(!TurnsAway(Repels | Deflects, sure) && TurnsAway(Soaks, sure), "shields: what cannot miss");
    Check(!TurnsAway(Soaks, purge) && TurnsAway(Repels, purge), "shields: a dispel goes through a shell");
}
}  // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::cout << "usage: enemy-picture-selftest <dbc folder>\n";
        return 1;
    }
    Table(argv[1]);
    Histories();
    SamePicture();
    ShownBurst();
    Examples();
    Kicks();
    Styles();
    Shields();
    std::cout << "enemy-picture: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
