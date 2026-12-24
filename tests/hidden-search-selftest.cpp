/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The search for a hidden enemy and the guard after it (positioning VP22a, VP23, src/Ai/Awareness/HiddenSearchRules.h):
//   g++ -std=c++20 -O2 -Isrc/Ai/Awareness tests/hidden-search-selftest.cpp && ./a.out <module root>
// Each rule has a wrong twin (HiddenSearch::Mutant) that must fail the check named beside it

#define HIDDEN_RULES_MUTANTS
#define HIDDEN_SEARCH_MUTANTS

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <numbers>
#include <regex>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "HiddenSearchRules.h"

namespace HR = HiddenRules;
namespace HS = HiddenSearch;

namespace
{
constexpr float PI = std::numbers::pi_v<float>;
constexpr std::uint32_t BOT = 7;
constexpr std::uint32_t LOST = 10000;
constexpr int CHECKS = 18;

struct Tally
{
    long passed = 0;
    long failed = 0;
    bool quiet = false;
    std::array<long, CHECKS + 1> failedBy{};
};
Tally tally;

bool Check(int rule, bool ok, char const* what)
{
    if (ok)
    {
        ++tally.passed;
        return true;
    }
    ++tally.failed;
    if (!tally.failedBy[rule]++ && !tally.quiet)
        std::printf("FAILED (rule %d): %s\n", rule, what);
    return false;
}

struct Dice
{
    std::uint32_t state;
    explicit Dice(std::uint32_t seed) : state(HR::Seed(seed, HR::EnemyKey::Of(seed * 7919ULL + 1), seed)) {}
    float Share() { return HR::RollShare(state); }
    float Between(float a, float b) { return a + (b - a) * Share(); }
    int Below(int n) { return static_cast<int>(Share() * static_cast<float>(n)); }
    bool Chance(float share) { return Share() < share; }
};

// A mage's two areas (Spell.dbc 3.3.5a): 10 yd round itself at once; 8 yd at a spot, the first hit after 1 s
HS::Area Burst() { return {1449, 10.0f, 0.0f, true, true, 0, 0.0f}; }
HS::Area Storm() { return {10, 8.0f, 30.0f, false, true, 1000, 0.0f}; }
bool Anywhere(HS::Area const&, float, float) { return true; }

HR::Look Seen(std::uint64_t guid, std::uint8_t playerClass, float x, float y, std::uint32_t ms)
{
    HR::Look look;
    look.key = HR::EnemyKey::Of(guid);
    look.perceived = look.rayed = look.inSight = look.framed = look.front = look.fights = true;
    look.playerClass = playerClass;
    look.level = 80;
    look.yards = std::hypot(x, y);
    look.at = {x, y, 0.0f, 0.0f, true, 80.0f, ms};
    return look;
}

// What a wrong writer would hand in of an enemy that is not perceived: its true place
HR::Look Unseen(std::uint64_t guid, float trueX, float trueY, std::uint32_t ms, bool dead = false)
{
    HR::Look look;
    look.key = HR::EnemyKey::Of(guid);
    look.framed = true;
    look.dead = dead;
    look.at = {trueX, trueY, 0.0f, 1.0f, true, 11.0f, ms};
    return look;
}

void Take(HR::Memory& memory, HR::Look const& look, std::uint32_t nowMs)
{
    HR::SeeAll(memory, std::span(&look, 1), BOT, nowMs, [](HR::Look const&, HR::Change const&) {});
}

// Seen at (x, y) gapMs before the loss, at LOST
HR::Memory Lost(float x, float y, std::uint32_t gapMs = 0, std::uint8_t playerClass = HR::ROGUE)
{
    HR::Memory memory;
    Take(memory, Seen(5, playerClass, x, y, LOST - gapMs), LOST - gapMs);
    Take(memory, Unseen(5, 50.0f, 50.0f, LOST), LOST);
    return memory;
}

HR::Memory Told(float x, float y, std::uint32_t seenMs)
{
    HR::Memory memory;
    HR::Told(memory, {HR::EnemyKey::Of(9), HR::ROGUE, 80, x, y, 0.0f, seenMs}, BOT, seenMs + HR::CALL_MS);
    return memory;
}

void Pass(HR::Memory& memory, HR::Around const& around, std::uint32_t nowMs)
{
    std::array<HR::Change, HR::CHANGES_MAX> ends{};
    HR::Advance(memory, around, nowMs, ends);
}

HS::Facts With(std::span<HS::Area const> areas, std::span<HS::Clear const> clear = {}, bool busy = false)
{
    return {{0.0f, 0.0f}, busy, areas, clear};
}

void AtOnce()
{
    HS::Skill const full = HS::SkillOf(0, 0);
    std::array const both{Burst(), Storm()};
    std::array const storm{Storm()};
    HR::Memory const near = Lost(5.0f, 0.0f);
    HR::Record const& record = *HR::Latest(near);
    HS::Order order = HS::Choose(record, full, With(both), LOST + 300, Anywhere);
    Check(1, order.answer == HS::Answer::Cast && order.atOnce && order.area == 0 && order.x == 0.0f,
          "at once: the cheap area round the bot holds the last seen place");
    order = HS::Choose(record, full, With(storm), LOST + 400, Anywhere);
    Check(1, order.atOnce && order.x == 5.0f && order.y == 0.0f, "at once: the last seen place, 1.4 s after the loss");
    Check(1, !HS::Choose(record, full, With(storm), LOST + 500, Anywhere).atOnce, "1.5 s: it may have left 8 yd");
    Check(1, !HS::Choose(record, full, With(both), LOST + 1000, Anywhere).atOnce,
          "it may have left the area round the bot");
    HR::Memory const mage = Lost(5.0f, 0.0f, 0, HR::MAGE);
    Check(1,
          HS::Choose(*HR::Latest(mage), full, With(storm), LOST + 100, Anywhere).atOnce &&
              !HS::Choose(*HR::Latest(mage), full, With(storm), LOST + 200, Anywhere).atOnce,
          "an invisible enemy runs");
    std::array<HS::Area, 1> slow{Storm()};
    slow[0].speed = 5.0f;
    HR::Memory const far = Lost(20.0f, 0.0f);
    Check(1, !HS::Choose(*HR::Latest(far), full, With(slow), LOST, Anywhere).atOnce, "a slow flight comes too late");

    HR::Memory const cornered = Lost(5.0f, 0.0f, 1000);
    Check(2, !HS::Choose(*HR::Latest(cornered), full, With(storm), LOST + 100, Anywhere).atOnce,
          "it ran 1 s behind a wall before it hid: the last seen place is old");
    HR::Memory const told = Told(5.0f, 0.0f, LOST);
    std::array<HS::Area, 1> wide{Burst()};
    wide[0].radius = 40.0f;
    Check(3, !HS::Choose(*HR::Latest(told), full, With(wide), LOST + HR::CALL_MS, Anywhere).atOnce,
          "a teammate's word is no place seen");
}

void Guesses()
{
    HS::Skill const full = HS::SkillOf(0, 0);
    for (std::uint32_t seed = 1; seed <= 600; ++seed)
    {
        Dice dice(seed);
        HR::Memory memory = Lost(dice.Between(-25.0f, 25.0f), dice.Between(-25.0f, 25.0f));
        std::uint32_t const nowMs = LOST + static_cast<std::uint32_t>(dice.Below(14)) * 500;
        Pass(memory, {{0.0f, 0.0f}, true, {0.0f, 15.0f}}, nowMs);
        std::array const areas{Burst(), Storm()};
        std::vector<HS::Clear> clear;
        for (int i = dice.Below(6); i > 0; --i)
            clear.push_back({dice.Between(-30.0f, 30.0f), dice.Between(-30.0f, 30.0f), dice.Between(0.4f, 3.0f)});
        float const wall = dice.Between(-20.0f, 20.0f);
        auto const reach = [wall](HS::Area const&, float x, float) { return x < wall; };
        HS::Facts const facts = With(areas, clear);
        HR::Record const& record = *HR::Latest(memory);
        HS::Order const order = HS::Choose(record, full, facts, nowMs, reach);
        if (order.answer != HS::Answer::Cast)
            continue;
        HS::Area const& area = areas[order.area];
        bool spares = true;
        for (HS::Clear const& unit : clear)
            spares &= std::hypot(unit.x - order.x, unit.y - order.y) >= area.radius + unit.reach + HS::CLEAR_YARDS;
        Check(4, spares, "a cast lies over a unit it must not touch, or beside it");
        Check(5, area.self ? order.x == 0.0f && order.y == 0.0f : std::hypot(order.x, order.y) <= area.range,
              "a cast out of range");
        Check(6, area.self || order.x < wall, "a cast at a spot without a line");
        Check(8, order.atOnce || order.share >= HS::SHARE_LEAST, "a guess that holds next to nothing");

        HS::Skill const low = HS::SkillOf(10, 0);
        std::array const storm{Storm()};
        HS::Order const plain = HS::Choose(record, low, With(storm), nowMs, Anywhere);
        if (plain.answer == HS::Answer::Cast && !plain.atOnce)
            Check(9, std::fabs(plain.share - HR::ShareAt(record, {plain.x, plain.y}, 8.0f, 1)) < 0.001f,
                  "a bot of little skill weighs more than one aim");
    }
    std::array<HS::Area, 1> flare{Storm()};
    flare[0].harms = false;
    HR::Memory const memory = Lost(10.0f, 0.0f);
    std::array const beside{HS::Clear{10.0f, 0.0f, 1.0f}};
    Check(4, HS::Choose(*HR::Latest(memory), full, With(flare, beside), LOST, Anywhere).atOnce,
          "an area that harms nobody spares nobody");

    HR::Memory old = Lost(10.0f, 0.0f);
    Pass(old, {}, LOST + 3000);
    std::array const both{Burst(), Storm()};
    HS::Facts const busy = With(both, {}, true);
    Check(7,
          HS::Choose(*HR::Latest(old), full, busy, LOST + 3000, Anywhere).answer == HS::Answer::Wait &&
              !HS::Wanted(*HR::Latest(old), busy, LOST + 3000) &&
              HS::Choose(*HR::Latest(memory), full, With(both, {}, true), LOST, Anywhere).atOnce &&
              HS::Wanted(*HR::Latest(memory), busy, LOST),
          "a bot that fights an enemy it sees guesses late, or does not cast at once");
    HR::Memory fresh = Lost(10.0f, 0.0f);
    Pass(fresh, {}, LOST + 2500);
    std::array<HS::Area, 1> narrow{Storm()};
    narrow[0].radius = 3.0f;
    HS::Order const good = HS::Choose(*HR::Latest(fresh), full, busy, LOST + 2500, Anywhere);
    Check(7,
          good.answer == HS::Answer::Cast && !good.atOnce && good.share >= HS::SHARE_BUSY &&
              HS::Wanted(*HR::Latest(fresh), busy, LOST + 2500),
          "beside an enemy it sees the bot leaves out a good guess at a fresh loss");
    HS::Order const poor = HS::Choose(*HR::Latest(fresh), full, With(narrow, {}, true), LOST + 2500, Anywhere);
    HS::Order const calm = HS::Choose(*HR::Latest(fresh), full, With(narrow), LOST + 2500, Anywhere);
    Check(13, calm.share < HS::SHARE_BUSY && calm.answer != HS::Answer::Wait && poor.answer == HS::Answer::Wait,
          "a poor guess beside an enemy it sees");
    std::array const twins{Burst(), Burst()};
    Check(10, HS::Choose(*HR::Latest(old), full, With(twins), LOST + 3000, Anywhere).area == 0,
          "of equal spots the cheaper area");
    std::array<HS::Area, 1> dot{Storm()};
    dot[0].radius = 0.2f;
    Check(8, HS::Choose(*HR::Latest(old), full, With(dot), LOST + 3000, Anywhere).answer == HS::Answer::Over,
          "a spot without a share is still cast at");
    // The bot has kited it off: an area round itself holds no place yet, and those that come back do later
    std::array const burst{Burst()};
    HR::Memory kited = Lost(24.0f, 0.0f);
    Pass(kited, {}, LOST + 1500);
    HR::Record const& off = *HR::Latest(kited);
    Check(8,
          HR::ShareAt(off, {0.0f, 0.0f}, 10.0f, 4) < HS::SHARE_LEAST &&
              HS::Choose(off, full, With(burst), LOST + 1500, Anywhere).answer == HS::Answer::Wait,
          "the search ends though the enemy may yet come near");
    bool comes = false;
    for (std::uint32_t ms = LOST + 2000; ms < LOST + HS::SEARCH_MS; ms += 500)
    {
        Pass(kited, {}, ms);
        comes |= HS::Choose(off, full, With(burst), ms, Anywhere).answer == HS::Answer::Cast;
    }
    Check(8, comes, "the wait for a kited enemy ends without a cast");
    HR::Memory distant = Lost(55.0f, 0.0f);
    Pass(distant, {}, LOST + 1500);
    HR::Memory melded = Lost(24.0f, 0.0f);
    melded.records[0].hide = HR::Hide::Meld;
    Check(8,
          HS::Choose(*HR::Latest(distant), full, With(burst), LOST + 1500, Anywhere).answer == HS::Answer::Over &&
              HS::Choose(melded.records[0], full, With(burst), LOST + 1500, Anywhere).answer == HS::Answer::Over,
          "a wait for one that cannot come in time, or stands still");
    Check(8,
          HS::Choose(*HR::Latest(old), full, With({}), LOST + 3000, Anywhere).answer == HS::Answer::Wait &&
              !HS::Wanted(*HR::Latest(old), With({}), LOST + 3000),
          "no spell ready is no reason to end");
}

// A side of three: the bot, a healer and another, with their places
struct Side
{
    std::vector<HR::Mate> mates{{0.0f, 0.0f, 100.0f, false}, {0.0f, 15.0f, 90.0f, true}, {12.0f, 0.0f, 60.0f, false}};
    std::vector<HS::Ally> allies{{BOT, 0.0f}, {71, 1.0f}, {72, 2.0f}};

    HS::GuardFacts Facts(float facing = 0.0f) const
    {
        HS::GuardFacts facts;
        facts.bot = {mates[0].x, mates[0].y};
        facts.facing = facing;
        facts.still = facts.mayWalk = true;
        facts.mates = mates;
        facts.allies = allies;
        return facts;
    }
};

bool Nobody() { return false; }
bool Somebody() { return true; }

// VP22b: what the classes' spells do to a hiding, and to who stands by
void Spells()
{
    std::set<std::string_view> names;
    std::array<int, 12> rows{};
    for (HS::Reveal const& reveal : HS::REVEALS)
    {
        bool const known = reveal.playerClass > 0 && reveal.playerClass < rows.size() && reveal.playerClass != 10;
        Check(0, known && names.insert(reveal.spell).second, "a row without a class, or a spell twice");
        rows[known ? reveal.playerClass : 0] += 1;
    }
    for (std::size_t each = 1; each < rows.size(); ++each)
        Check(0, each == 10 || (rows[each] > 0 && rows[each] <= static_cast<int>(HS::AREAS_MAX)),
              "a class without a row, or with more than the search takes");

    HS::Skill const full = HS::SkillOf(0, 0);
    std::array<HS::Area, 1> ticking{Storm()};
    ticking[0].ticks = true;
    HR::Memory vanished = Lost(5.0f, 0.0f);
    HR::Memory prowls = Lost(5.0f, 0.0f, 0, HR::DRUID);
    Check(14,
          HS::Choose(*HR::Latest(vanished), full, With(ticking), LOST, Anywhere).answer == HS::Answer::Wait &&
              HS::Choose(*HR::Latest(prowls), full, With(ticking), LOST, Anywhere).atOnce,
          "ticks end a prowl, and no vanish in its 10 s");
    Pass(vanished, {}, LOST + 9500);
    Check(14, HS::Choose(*HR::Latest(vanished), full, With(ticking), LOST + 9500, Anywhere).answer != HS::Answer::Wait,
          "10 s after the loss a tick ends a vanish too");
    std::array<HS::Area, 2> const both{ticking[0], Burst()};
    HR::Memory const near = Lost(5.0f, 0.0f);
    Check(14, HS::Choose(*HR::Latest(near), full, With(both), LOST, Anywhere).area == 1,
          "the spell whose own hit ends a vanish goes before the ticks");

    // Beside the area by 5 yd: a cast that is over spares it, ground that stays does not
    std::array<HS::Area, 1> ground{Burst()};
    std::array const beside{HS::Clear{15.0f + 1.0f, 0.0f, 1.0f}};
    Check(4, HS::Choose(*HR::Latest(prowls), full, With(ground, beside), LOST, Anywhere).atOnce,
          "a single hit keeps off farther than it has to");
    ground[0].lasts = true;
    Check(4, HS::Choose(*HR::Latest(prowls), full, With(ground, beside), LOST, Anywhere).answer != HS::Answer::Cast,
          "ground that stays lies where somebody uninvolved walks");
}

struct Run
{
    std::vector<HS::Order> orders;
    std::vector<std::uint32_t> pressedMs;
    std::vector<std::uint32_t> notedMs;
    std::uint32_t endMs = 0;
    int ends = 0;
    int foundBy = 0;              // the cast that found it, 0 = none
    std::vector<HS::Post> posts;  // the guard's
    int spent = 0;                // casts pressed on guard
};

struct Truth
{
    float x = 0.0f;
    float y = 0.0f;
    float heading = 0.0f;
    HR::Intent intent = HR::Intent::Leave;
    std::uint32_t backMs = 0;
};

// One enemy lost at LOST. blind: the writer's looks carry its true place all along, and no cast ever finds it
Run Play(std::uint32_t seed, HS::Skill const& skill, std::span<HS::Area const> areas, bool blind, bool refuse = false)
{
    Dice dice(seed);
    HR::Memory memory = Lost(4.0f, 0.0f);
    HR::Around const around{{0.0f, 0.0f}, true, {0.0f, 15.0f}};
    float const roll = dice.Share();
    Truth truth{4.0f, 0.0f, dice.Between(-PI, PI),
                roll < 0.35f   ? HR::Intent::Leave
                : roll < 0.65f ? HR::Intent::Back
                : roll < 0.85f ? HR::Intent::Mate
                               : HR::Intent::Wait,
                1500 + static_cast<std::uint32_t>(dice.Below(4500))};
    HS::Search search;
    Run run;
    HS::Step(search, memory, skill, LOST, true);
    bool hit = false;
    bool falling = false;
    HS::Guard guard;
    Side const side;
    for (std::uint32_t ms = LOST + 100; ms < LOST + 16000; ms += 100)
    {
        float yards = 0.49f;
        truth.heading += (dice.Share() + dice.Share() + dice.Share() - 1.5f) * 0.24f;
        float heading = truth.heading;
        if (truth.intent == HR::Intent::Wait)
            yards *= 0.25f;
        else if (truth.intent == HR::Intent::Mate || (truth.intent == HR::Intent::Back && ms - LOST > truth.backMs))
        {
            float const toX = 0.0f;
            float const toY = truth.intent == HR::Intent::Mate ? 15.0f : 0.0f;
            heading = std::atan2(toY - truth.y, toX - truth.x);
            yards = std::clamp(std::hypot(toX - truth.x, toY - truth.y) - 2.5f, 0.0f, yards);
        }
        truth.x += std::cos(heading) * yards;
        truth.y += std::sin(heading) * yards;
        bool const lands = falling && ms >= search.landsMs;
        falling &= !lands;
        if (lands)
            hit |= !blind && std::hypot(truth.x - search.at.x, truth.y - search.at.y) < search.radius;
        if ((ms - LOST) % 200 == 0)
        {
            Take(memory, hit ? Seen(5, HR::ROGUE, truth.x, truth.y, ms) : Unseen(5, truth.x, truth.y, ms, blind), ms);
            if (hit && !run.foundBy)
                run.foundBy = search.made;
            Pass(memory, around, ms);
            HR::Point const at = search.at;
            float const radius = search.radius;
            if (HS::Landed(search, ms))
            {
                run.notedMs.push_back(ms);
                HR::AreaEmpty(memory, at.x, at.y, radius);
            }
            if (HS::Step(search, memory, skill, ms, true))
            {
                ++run.ends;
                run.endMs = ms;
            }
            HS::Cause const cause = HS::CauseOf(search, memory, true, Nobody);
            if (cause != HS::Cause::None)
            {
                run.posts.push_back(HS::Watch(guard, cause, memory, true, side.Facts(guard.goal), ms));
                if (run.posts.back().names)
                    HS::Named(guard, run.posts.back(), side.mates[run.posts.back().anchor], ms);
                guard.turning = false;
            }
            else
                HS::StandDown(guard);
        }
        if (!HS::Due(search, ms))
            continue;
        HR::Record const* const record = HR::Latest(memory);
        if (!record)
            break;
        HS::Order const order = refuse ? HS::Order{} : HS::Choose(*record, skill, With(areas), ms, Anywhere);
        if (order.answer != HS::Answer::Cast)
        {
            HS::Refused(search, order.answer, ms);
            continue;
        }
        HS::Pressed(search, order, areas[order.area], false, {}, ms);
        search.nextMs = std::max(search.nextMs, ms + 1500);  // the global cooldown
        falling = true;
        run.spent += guard.live;
        run.orders.push_back(order);
        run.pressedMs.push_back(ms);
    }
    return run;
}

void Machine()
{
    std::array const areas{Burst(), Storm()};
    for (std::uint32_t seed = 1; seed <= 60; ++seed)
        for (std::uint8_t pvp : {10, 50, 90})
        {
            std::uint32_t const notice = seed % 2 ? 700 : 2000;
            HS::Skill const skill = HS::SkillOf(pvp, notice);
            Run const run = Play(seed, skill, areas, true);
            Check(11, run.orders.size() <= skill.casts, "more casts than the skill has");
            Check(11, run.ends == 1 && run.endMs <= LOST + HS::SEARCH_MS + 1500,
                  "the search does not end, or not once");
            Check(15, !run.posts.empty() && run.posts[0].begins && !run.spent,
                  "no guard after the search, or it casts");
            Check(12, !run.pressedMs.empty() && run.pressedMs[0] >= LOST + notice, "a cast before the bot has noticed");
            for (std::size_t i = 0; i < run.notedMs.size(); ++i)
                Check(12, run.notedMs[i] >= run.pressedMs[i] + areas[run.orders[i].area].hitMs + HS::NOTE_MS,
                      "an area is noted as empty before a hit could be seen");
        }
    Run const refused = Play(3, HS::SkillOf(0, 0), areas, true, true);
    Check(11, refused.ends == 1 && refused.orders.empty() && refused.endMs <= LOST + HS::SEARCH_MS,
          "a search without a cast does not end in time");

    HS::Skill const skill = HS::SkillOf(0, 0);
    HS::Search search;
    HR::Memory memory;
    Check(11, !HS::Step(search, memory, skill, LOST, true) && !search.any && !HS::Due(search, LOST),
          "a search for nobody");
    memory = Lost(4.0f, 0.0f);
    HS::Step(search, memory, skill, LOST, true);
    Take(memory, Seen(5, HR::ROGUE, 3.0f, 0.0f, LOST + 400), LOST + 400);
    Check(11, HS::Step(search, memory, skill, LOST + 400, true) && !HS::Due(search, LOST + 1000),
          "found: the search goes on");
    Take(memory, Unseen(5, 9.0f, 9.0f, LOST + 1000), LOST + 1000);
    HS::Step(search, memory, skill, LOST + 1000, true);
    Check(11, search.live && search.lostMs == LOST + 1000, "a new loss begins no search");

    HS::Search calls;
    HR::Memory first = Told(5.0f, 0.0f, LOST);
    HS::Step(calls, first, skill, LOST + 2000, true);
    Check(11, calls.live, "a teammate's word begins no search");
    calls.live = false;
    HR::Memory const again = Told(6.0f, 0.0f, LOST + 8000);
    HS::Step(calls, again, skill, LOST + 10000, true);
    Check(11, !calls.live, "each call begins a search");
    HR::Memory const later = Told(6.0f, 0.0f, LOST + 30000);
    HS::Step(calls, later, skill, LOST + 32000, true);
    Check(11, calls.live, "a late call begins none");

    HS::Search under;
    HR::Memory moved = Lost(4.0f, 0.0f);
    HS::Step(under, moved, skill, LOST, true);
    under.made = 1;
    HR::Told(moved, {HR::EnemyKey::Of(5), HR::ROGUE, 80, 12.0f, 0.0f, 0.0f, LOST + 1000}, BOT, LOST + 3000);
    Check(11,
          HR::Latest(moved)->source == HR::Source::Told && !HS::Step(under, moved, skill, LOST + 3000, true) &&
              under.live && under.made == 1,
          "a teammate's newer sight ends the search under way");

    // Its cast is still under way when the enemy is found: it must not land in a later search
    HS::Search flying;
    HR::Memory soon = Lost(4.0f, 0.0f);
    HS::Step(flying, soon, skill, LOST, true);
    HS::Pressed(flying, {HS::Answer::Cast, 0, true, 4.0f, 0.0f, 1.0f}, Storm(), true, {}, LOST + 100);
    Take(soon, Seen(5, HR::ROGUE, 3.0f, 0.0f, LOST + 400), LOST + 400);
    Check(11, HS::Step(flying, soon, skill, LOST + 400, true) && !HS::Landed(flying, LOST + 9000),
          "a cast of a search that is over lands later");

    HR::Memory stranger;
    HR::Look calm = Seen(5, HR::ROGUE, 4.0f, 0.0f, LOST);
    calm.fights = false;
    Take(stranger, calm, LOST);
    Take(stranger, Unseen(5, 9.0f, 9.0f, LOST + 200), LOST + 200);
    HS::Search opens;
    HS::Search fair;
    HS::Search free;
    HR::Memory const foe = Lost(4.0f, 0.0f);
    HS::Step(opens, stranger, skill, LOST + 200, false);
    HS::Step(fair, foe, skill, LOST, false);
    HS::Step(free, stranger, skill, LOST + 200, true);
    Check(11, HR::Latest(stranger) && !opens.live && fair.live && free.live,
          "a bot that may open no fight searches for an enemy it has not fought, or for none");
}

float Apart(float a, float b) { return std::fabs(std::remainder(a - b, 2.0f * PI)); }

void Guards()
{
    using HS::Cause;
    HS::Search over;
    HR::Memory memory = Lost(20.0f, 0.0f);
    Check(15, HS::CauseOf(over, memory, false, Nobody) == Cause::Record, "no guard against a lost enemy");
    Check(15, HS::CauseOf(over, memory, false, Somebody) == Cause::None, "a guard beside an enemy the bot sees");
    HS::Search live;
    live.live = true;
    Check(15, HS::CauseOf(live, memory, false, Nobody) == Cause::None, "a guard while the search runs");
    HR::Memory stranger;
    HR::Look calm = Seen(5, HR::ROGUE, 4.0f, 0.0f, LOST);
    calm.fights = false;
    Take(stranger, calm, LOST);
    Take(stranger, Unseen(5, 9.0f, 9.0f, LOST + 200), LOST + 200);
    Check(15,
          HS::CauseOf(over, stranger, false, Nobody) == Cause::None &&
              HS::CauseOf(over, stranger, true, Nobody) == Cause::Record,
          "a bot that opens no fight guards against a passer-by");
    HR::Memory aged = Lost(20.0f, 0.0f);
    Pass(aged, {}, LOST + HR::PLACED_MS + 500);
    Check(15, !HR::Latest(aged) && HS::CauseOf(over, aged, false, Nobody) == Cause::Record,
          "the guard ends with the last place");
    Pass(aged, {}, LOST + HR::ABOUT_MS);
    Check(15, HS::CauseOf(over, aged, false, Nobody) == Cause::None, "the guard goes on after 30 s");

    // A sapped teammate, and nobody was seen
    HR::Memory sapped;
    HR::NoteEvidence(sapped, 72, LOST);
    Side side;
    HS::Guard guard;
    Check(15, HS::CauseOf(over, sapped, false, Nobody) == Cause::Evidence, "a sapped teammate starts no guard");
    HS::Post post = HS::Watch(guard, Cause::Evidence, sapped, false, side.Facts(), LOST);
    Check(16, post.begins && post.names && post.anchor == 2 && !post.hasWatch, "the sapped teammate is the anchor");
    Check(17, post.faces && Apart(post.facing, 2.0f + PI) < 0.01f && post.turns, "without a place: to its back");
    Pass(sapped, {}, LOST + HR::EVIDENCE_MS);
    Check(15, HS::CauseOf(over, sapped, false, Nobody) == Cause::None, "the evidence outlasts its 15 s");

    // The most exposed is kept while its health and the others' change
    guard = {};
    post = HS::Watch(guard, Cause::Record, memory, false, side.Facts(), LOST);
    Check(16, post.anchor == 1 && post.names && post.hasWatch && post.watch.x == HR::Latest(memory)->disc.x,
          "a healer is the most exposed, and the disc the way in");
    side.mates[1].healer = false;
    side.mates[1].healthPct = 95.0f;
    Check(16, HS::Watch(guard, Cause::Record, memory, false, side.Facts(), LOST + 200).anchor == 1,
          "the bot runs from one to the other with their health");
    Side alone;
    alone.mates[0].healer = true;
    alone.mates[1].healer = false;
    HS::Guard own;
    post = HS::Watch(own, Cause::Record, memory, false, alone.Facts(), LOST);
    Check(16, post.anchor == 0 && !post.names && !post.leaves && post.faces, "itself the most exposed it stays");
    HS::GuardFacts led = Side{}.Facts();
    led.mayWalk = false;
    HS::Guard follower;
    post = HS::Watch(follower, Cause::Record, memory, false, led, LOST);
    Check(16, !post.names && post.faces, "one that another leads is named no place, but looks");

    // The likeliest side is where the places went, not where the enemy was seen last
    HR::Memory drifted = Lost(8.0f, 0.0f);
    Pass(drifted, {{0.0f, 0.0f}, true, {0.0f, 15.0f}}, LOST + 4000);
    HR::TakePlaces(drifted.records[0], [](float, float y) { return y < 3.0f; });
    HS::Guard looker;
    Side watcher;
    post = HS::Watch(looker, Cause::Record, drifted, false, watcher.Facts(), LOST + 4000);
    Check(17,
          post.faces && post.facing == HR::LikelyAngle(drifted.records[0], 0.0f, 0.0f) && post.turns &&
              std::sin(post.facing) > 0.0f,
          "the bot looks to the last seen place, though it has seen that place empty");
    // The door has said yes: it stands, then the side drifts a little, then far
    looker.turning = false;
    float const at = post.facing;
    Check(17, !HS::Watch(looker, Cause::Record, drifted, false, watcher.Facts(at + 0.3f), LOST + 9000).turns,
          "a turn at each small change");
    Check(17, HS::Watch(looker, Cause::Record, drifted, false, watcher.Facts(at + 1.5f), LOST + 9200).turns,
          "a side far off is not turned to");
    looker.turning = false;
    Check(17, !HS::Watch(looker, Cause::Record, drifted, false, watcher.Facts(at + 1.5f), LOST + 9400).turns,
          "two turns within a second");
    HS::GuardFacts casts = watcher.Facts(at + 1.5f);
    casts.still = false;
    looker.turning = true;
    Check(17, !HS::Watch(looker, Cause::Record, drifted, false, casts, LOST + 12000).turns && !looker.turning,
          "a turn in a cast or a walk");

    // The anchor walks: each new place is the old one moved, and it is never far behind
    HS::Guard escort;
    Side walks;
    bool slides = true;
    bool close = true;
    for (std::uint32_t ms = LOST; ms < LOST + 1800; ms += 200)
    {
        post = HS::Watch(escort, Cause::Record, memory, false, walks.Facts(), ms);
        HR::Mate const& mate = walks.mates[1];
        if (post.names)
        {
            slides &= !escort.named || std::hypot(mate.x - escort.at.x, mate.y - escort.at.y) <= 3.0f;
            HS::Named(escort, post, mate, ms);
        }
        close &= std::hypot(mate.x - escort.at.x, mate.y - escort.at.y) < HS::MOVED_YARDS;
        walks.mates[1].x += 1.4f;
    }
    Check(18, slides && close && escort.named, "the place does not go with the anchor, or jumps");
    walks.mates[1].x += 14.0f;
    post = HS::Watch(escort, Cause::Record, memory, false, walks.Facts(), LOST + 2000);
    Check(18, post.leaves && !escort.named, "the bot goes after one that has somewhere to go");
    walks.mates[1].x -= 14.0f;
    Check(18, !HS::Watch(escort, Cause::Record, memory, false, walks.Facts(), LOST + 2200).names,
          "to and fro between the anchor and what took the bot away");
    HS::Guard ends;
    HS::Named(ends, {}, {}, LOST);
    ends.live = true;
    Check(18, HS::StandDown(ends) && !ends.live && !ends.named && !HS::StandDown(ends), "a place outlives its guard");
}

// The same looks, another true path, an enemy alive or dead: the same casts, bit for bit
long Blind(int pairs)
{
    std::array const areas{Burst(), Storm()};
    long casts = 0;
    for (int pair = 1; pair <= pairs; ++pair)
    {
        std::uint32_t const seed = static_cast<std::uint32_t>(pair) * 2;
        Run const a = Play(seed, HS::SkillOf(0, pair % 2 ? 300 : 2000), areas, true);
        Run const b = Play(seed + 1, HS::SkillOf(0, pair % 2 ? 300 : 2000), areas, true);
        bool same = a.orders.size() == b.orders.size() && a.pressedMs == b.pressedMs && a.endMs == b.endMs;
        for (std::size_t i = 0; same && i < a.orders.size(); ++i)
            same = a.orders[i].x == b.orders[i].x && a.orders[i].y == b.orders[i].y &&
                   a.orders[i].share == b.orders[i].share && a.orders[i].area == b.orders[i].area;
        same = same && a.posts.size() == b.posts.size() && !a.posts.empty();
        for (std::size_t i = 0; same && i < a.posts.size(); ++i)
            same = a.posts[i].anchor == b.posts[i].anchor && a.posts[i].facing == b.posts[i].facing &&
                   a.posts[i].names == b.posts[i].names && a.posts[i].turns == b.posts[i].turns &&
                   a.posts[i].watch.x == b.posts[i].watch.x && a.posts[i].watch.y == b.posts[i].watch.y;
        Check(13, same && !a.orders.empty(), "two true paths behind the same looks give two searches or two guards");
        casts += static_cast<long>(a.orders.size());
    }
    return casts;
}

void Found()
{
    // The research's model: 8 yd, a cast each 1.5 s, the enemy hit at the press
    std::array<HS::Area, 1> plain{Storm()};
    plain[0].hitMs = 0;
    std::array const mage{Burst(), Storm()};
    auto const shares = [](std::span<HS::Area const> areas, HS::Skill const& skill)
    {
        constexpr int RUNS = 2000;
        int one = 0;
        int all = 0;
        long casts = 0;
        for (std::uint32_t seed = 1; seed <= RUNS; ++seed)
        {
            Run const run = Play(seed, skill, areas, false);
            one += run.foundBy == 1;
            all += run.foundBy > 0;
            casts += static_cast<long>(run.orders.size());
        }
        return std::array{100.0f * one / RUNS, 100.0f * all / RUNS, static_cast<float>(casts) / RUNS};
    };
    auto const two = shares(plain, HS::SkillOf(0, 2000));
    auto const four = shares(plain, HS::SkillOf(0, 4000));
    std::printf("found after cast 1 / all, one area of 8 yd: from 2 s %.0f / %.0f %%, from 4 s %.0f / %.0f %%\n",
                two[0], two[1], four[0], four[1]);
    Check(0, std::fabs(two[0] - 43.0f) <= 5.0f && std::fabs(two[1] - 68.0f) <= 5.0f, "found shares from 2 s");
    // The research finds 62 with a fourth cast, which SEARCH_MS leaves no time for; with 12 s it is 61 here
    Check(0, std::fabs(four[0] - 29.0f) <= 5.0f && std::fabs(four[1] - 55.0f) <= 5.0f, "found shares from 4 s");
    for (std::uint8_t pvp : {10, 50, 90})
    {
        std::uint32_t const notice = pvp == 10 ? 1500 : pvp == 50 ? 900 : 500;
        auto const real = shares(mage, HS::SkillOf(pvp, notice));
        std::printf("a mage of skill %u, first cast after %u ms: %.0f / %.0f %%, %.1f casts\n", pvp, notice, real[0],
                    real[1], real[2]);
    }
}

std::string Read(std::filesystem::path const& path)
{
    std::ifstream in(path, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    return std::regex_replace(text, std::regex("//[^\n]*"), "");
}

// From every place where the code gets a unit to its question nothing is read of it
bool AsksFirst(std::string const& code, std::string const& gets)
{
    std::size_t from = code.find(gets);
    if (from == std::string::npos)
        return false;
    for (; from != std::string::npos; from = code.find(gets, from + gets.size()))
    {
        std::size_t const asks = code.find("HiddenMemory::Perceives(bot, unit)", from);
        if (asks == std::string::npos ||
            code.substr(from + gets.size(), asks - from - gets.size()).find("unit->") != std::string::npos)
            return false;
    }
    return true;
}

bool LooksUp(std::string const& code)
{
    static std::regex const WAYS(
        "ObjectAccessor|ObjectGuid|GetUnit\\s*\\(|GetPlayer\\s*\\(|GetSelectedUnit|getAttackers|GetVictim|GetTarget\\b|"
        "CombatRefs|\"attackers\"|\"fight enemies\"|FindRecord|RawForWriter|EnemyKey");
    return std::regex_search(code, WAYS);
}

void Source(std::string const& root)
{
    std::filesystem::path const src = std::filesystem::path(root) / "src/Ai";
    std::string const search = Read(src / "Base/Strategy/SearchTacticStrategy.cpp");
    std::string const areas = Read(src / "Base/Value/AoeValues.cpp");
    std::string const keeps =
        "bool KeepClear(PlayerbotAI* botAI, Player* bot, std::span<Player* const> side, Unit* unit)";
    std::string const held = "Unit* const unit = object->ToUnit();";
    Check(0, !search.empty() && !LooksUp(search), "source: the search looks a unit up");
    Check(0, LooksUp("Unit* u = botAI->GetUnit(guid);") && LooksUp("bot->GetTarget()"), "source: a lookup passes");
    Check(0, AsksFirst(search, keeps), "source: the search reads a unit before it asks");
    Check(0, AsksFirst(areas, held), "source: the area question reads a unit before it asks");
    Check(0,
          !AsksFirst(held + " if (unit->IsAlive() && HiddenMemory::Perceives(bot, unit))", held) &&
              !AsksFirst(held + " if (unit->IsAlive())", held),
          "source: a read before the question passes");
    // The guard takes each enemy it looks up straight to the question
    std::string const memory = Read(src / "Awareness/HiddenMemory.cpp");
    auto const asks = [](std::string const& code)
    {
        std::size_t const from = code.find("bool SeesEnemy(");
        std::size_t const to = code.find("\n}\n", from);
        if (from == std::string::npos || to == std::string::npos)
            return false;
        std::string const body = code.substr(from, to - from);
        static std::regex const GETS("GetUnit\\(|target->");
        static std::regex const ASKED("Shown\\(botAI, botAI->GetUnit\\(|Shown\\(botAI, target\\) && target->");
        auto const count = [&body](std::regex const& what)
        { return std::distance(std::sregex_iterator(body.begin(), body.end(), what), std::sregex_iterator()); };
        return count(ASKED) == 2 && count(GETS) == count(ASKED);
    };
    Check(0, asks(memory), "source: the guard reads an enemy before it asks");
    Check(0, !asks(std::regex_replace(memory, std::regex("Shown\\(botAI, target\\) && target->"), "target->")),
          "source: a guard that reads its target unasked passes");
    // The one unit it takes from the engine
    std::regex const target("AI_VALUE\\(Unit\\*[^)]*\\)");
    std::regex const shown("HiddenMemory::Shown\\(botAI, AI_VALUE\\(Unit\\*, \"current target\"\\)\\)");
    Check(0,
          std::distance(std::sregex_iterator(search.begin(), search.end(), target), std::sregex_iterator()) == 1 &&
              std::regex_search(search, shown),
          "source: the search reads its target unasked");
}

struct MutantRow
{
    HS::Mutant mutant;
    char const* name;
    int rule;
};

constexpr std::array<MutantRow, 36> MUTANTS{{
    {HS::Mutant::LateIsAtOnce, "LateIsAtOnce", 1},
    {HS::Mutant::GapForgotten, "GapForgotten", 2},
    {HS::Mutant::ToldIsSeen, "ToldIsSeen", 3},
    {HS::Mutant::ClearIgnored, "ClearIgnored", 4},
    {HS::Mutant::ClearByCentre, "ClearByCentre", 4},
    {HS::Mutant::RangeIgnored, "RangeIgnored", 5},
    {HS::Mutant::ReachIgnored, "ReachIgnored", 6},
    {HS::Mutant::BusyGuesses, "BusyGuesses", 7},
    {HS::Mutant::ThinGoesOn, "ThinGoesOn", 8},
    {HS::Mutant::GivesUpEarly, "GivesUpEarly", 8},
    {HS::Mutant::WaitsForFar, "WaitsForFar", 8},
    {HS::Mutant::AllIntents, "AllIntents", 9},
    {HS::Mutant::LastAreaFirst, "LastAreaFirst", 10},
    {HS::Mutant::NoTimeLimit, "NoTimeLimit", 11},
    {HS::Mutant::NoCastLimit, "NoCastLimit", 11},
    {HS::Mutant::SearchesAgain, "SearchesAgain", 11},
    {HS::Mutant::CallsStartAnew, "CallsStartAnew", 11},
    {HS::Mutant::CallsEndIt, "CallsEndIt", 11},
    {HS::Mutant::OpensFights, "OpensFights", 11},
    {HS::Mutant::LandsLater, "LandsLater", 11},
    {HS::Mutant::KeepsGone, "KeepsGone", 11},
    {HS::Mutant::NoNotice, "NoNotice", 12},
    {HS::Mutant::NotesEarly, "NotesEarly", 12},
    {HS::Mutant::BusyThin, "BusyThin", 13},
    {HS::Mutant::TicksOnVanish, "TicksOnVanish", 14},
    {HS::Mutant::LastingAsShort, "LastingAsShort", 4},
    {HS::Mutant::GuardsBusy, "GuardsBusy", 15},
    {HS::Mutant::GuardsWhileSearching, "GuardsWhileSearching", 15},
    {HS::Mutant::GuardsStrangers, "GuardsStrangers", 15},
    {HS::Mutant::EvidenceIgnored, "EvidenceIgnored", 15},
    {HS::Mutant::AnchorFlips, "AnchorFlips", 16},
    {HS::Mutant::FacesLastSeen, "FacesLastSeen", 17},
    {HS::Mutant::TurnsEachStep, "TurnsEachStep", 17},
    {HS::Mutant::NeverStrays, "NeverStrays", 18},
    {HS::Mutant::NamesOnce, "NamesOnce", 18},
    {HS::Mutant::PlaceOutlives, "PlaceOutlives", 18},
}};

template <class Run>
void Caught(char const* name, int rule, Run const& run)
{
    Tally const kept = tally;
    tally = Tally{};
    tally.quiet = true;
    run();
    long const failing = tally.failedBy[rule];
    tally = kept;
    std::printf("mutant %s: %s by rule %d (%ld)\n", name, failing ? "caught" : "NOT caught", rule, failing);
    Check(0, failing > 0, "a wrong rule went uncaught");
}

void Mutants()
{
    for (MutantRow const& row : MUTANTS)
    {
        HS::mutant = row.mutant;
        Caught(row.name, row.rule,
               []
               {
                   AtOnce();
                   Guesses();
                   Spells();
                   Machine();
                   Guards();
               });
        HS::mutant = HS::Mutant::None;
    }
    // The memory's own wrong writers: the proof sees a true place that gets in
    for (HR::Mutant const which : {HR::Mutant::SamplesHidden, HR::Mutant::DeathLeaks})
    {
        HR::mutant = which;
        Caught(which == HR::Mutant::DeathLeaks ? "(memory) DeathLeaks" : "(memory) SamplesHidden", 13,
               [] { Blind(40); });
        HR::mutant = HR::Mutant::None;
    }
}

void Timing()
{
    HR::Memory const none;
    HS::Search search;
    HS::Skill const skill = HS::SkillOf(0, 0);
    std::uint32_t volatile clock = 0;
    auto const a = std::chrono::steady_clock::now();
    bool any = false;
    for (std::uint32_t i = 0; i < 10000000; ++i)
        any |= HS::Due(search, clock) || HS::Step(search, none, skill, clock, true);
    auto const b = std::chrono::steady_clock::now();
    HR::Memory memory = Lost(4.0f, 0.0f);
    Pass(memory, {}, LOST + 3000);
    std::array const areas{Burst(), Storm()};
    std::vector<HS::Clear> const clear(20, HS::Clear{200.0f, 200.0f, 1.0f});
    float sink = 0.0f;
    for (int i = 0; i < 2000; ++i)
        sink += HS::Choose(*HR::Latest(memory), skill, With(areas, clear), LOST + 3000, Anywhere).x;
    auto const c = std::chrono::steady_clock::now();
    std::printf("time: nobody remembered %.1f ns a step, one choice %.1f us%s\n",
                std::chrono::duration<double, std::nano>(b - a).count() / 1e7,
                std::chrono::duration<double, std::micro>(c - b).count() / 2000.0, any || std::isnan(sink) ? "." : "");
}
}  // namespace

int main(int argc, char** argv)
{
    AtOnce();
    Guesses();
    Spells();
    Machine();
    Guards();
    std::printf("blind: 500 pairs, %ld casts each world\n", Blind(500));
    Found();
    Source(argc > 1 ? argv[1] : ".");
    Mutants();
    Timing();
    std::printf("hidden-search: %ld passed, %ld failed\n", tally.passed, tally.failed);
    return tally.failed ? 1 : 0;
}
