/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// PvP round 2, VZ15 (SetupRules.h): first what must always hold, over random fights of two bots that see differently,
// each rule with a mutant that breaks it; then written fights. Exit code 1 on a failed check.
//   setup-rules-selftest --replay <file> [walk dealer yd] [walk healer yd] [forms 0|1] [long s]
// counts on recorded fights (hub, research/arena-teams/human-match-data/scripts/setup-facts.js writes the file) what
// the rule would say and how often the bots did it already.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <random>
#include <sstream>
#include <string>

#include "SetupRules.h"

using namespace SetupRules;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}

constexpr std::uint64_t DEALER = 11, HEALER = 12, FOE_DEALER = 21, FOE_HEALER = 22;
constexpr std::size_t D = 0, H = 1;

// Our dealer on the enemy dealer, who has 40 %; the dealer has a silence at hand, the healer a fear 10 yd away
Facts Fight()
{
    Facts facts;
    facts.ownCount = facts.enemyCount = PAIR;
    facts.contactAgeS = 20.0f;
    facts.own[D].member.unit = DEALER;
    facts.own[D].fights = FOE_DEALER;
    facts.own[D].yards = 25.0f;
    facts.own[D].Add(Control{1, 5.0f, 30.0f, 0.0f, 0.0f});
    facts.own[H].member.unit = HEALER;
    facts.own[H].member.healer = true;
    facts.own[H].yards = 18.0f;
    facts.own[H].Add(Control{2, 8.0f, 8.0f, 0.0f, 0.0f});
    facts.enemy[0].unit = FOE_DEALER;
    facts.enemy[0].health = 0.4f;
    facts.enemy[1].unit = FOE_HEALER;
    facts.enemy[1].healer = true;
    return facts;
}

using Rule = std::function<Call(Facts const&, std::size_t)>;
Call Real(Facts const& facts, std::size_t self) { return Evaluate(facts, self); }

bool Holds(Call const& call) { return call.moment == Moment::HoldNow || call.moment == Moment::HoldNext; }

struct Random
{
    std::mt19937 engine{15};
    float In(float low, float high) { return std::uniform_real_distribution<float>(low, high)(engine); }
    bool Chance(float share) { return In(0.0f, 1.0f) < share; }
};

Facts AnyFight(Random& random)
{
    Facts facts = Fight();
    facts.contactAgeS = random.In(-2.0f, 30.0f);
    for (std::size_t i = 0; i < PAIR; ++i)
    {
        Own& own = facts.own[i];
        own.member.health = random.In(0.05f, 1.0f);
        own.member.known = random.Chance(0.5f);
        own.member.liveS = random.In(0.0f, 20.0f);
        own.member.heldS = random.Chance(0.15f) ? random.In(0.1f, 8.0f) : 0.0f;
        own.member.alive = !random.Chance(0.05f);
        own.attacked = random.Chance(0.5f);
        own.sees = !random.Chance(0.3f);
        own.mana = random.In(0.0f, 1.0f);
        own.burstAgeS = random.Chance(0.3f) ? random.In(0.0f, 15.0f) : NEVER_S;
        own.yards = random.In(0.0f, 45.0f);
        own.fights = random.Chance(0.6f) ? FOE_DEALER : random.Chance(0.5f) ? FOE_HEALER : 0;
        own.count = 0;
        for (int n = static_cast<int>(random.In(0.0f, 3.99f)); n > 0; --n)
            own.Add(Control{static_cast<std::uint8_t>(n), random.In(1.0f, 10.0f), random.In(5.0f, 30.0f),
                            random.Chance(0.5f) ? 1.5f : 0.0f, random.Chance(0.5f) ? random.In(0.0f, 40.0f) : 0.0f});
    }
    for (Member& enemy : facts.enemy)
    {
        enemy.health = random.In(0.05f, 1.0f);
        enemy.alive = !random.Chance(0.05f);
        enemy.defended = random.Chance(0.1f);
    }
    facts.enemy[1].heldS = random.Chance(0.3f) ? random.In(0.1f, 8.0f) : 0.0f;
    return facts;
}

// (a) Two bots read in turns, each from its own late or wrong view; only the goals are common
int BothHold(Rule const& rule)
{
    Random random;
    int both = 0;
    for (int fight = 0; fight < 4000; ++fight)
    {
        std::array<bool, PAIR> goes{};
        for (int step = 0; step < 12; ++step)
        {
            std::size_t const self = random.Chance(0.5f) ? D : H;
            Facts view = AnyFight(random);
            view.own[D].goes = goes[D];
            view.own[H].goes = goes[H];
            goes[self] = Holds(rule(view, self));
            both += goes[D] && goes[H];
        }
    }
    return both;
}

// Fights in which `broken` finds a fault in an answer
int Faults(Rule const& rule, std::function<bool(Facts const&, std::size_t, Call const&)> const& broken)
{
    Random random;
    int faults = 0;
    for (int fight = 0; fight < 60000; ++fight)
    {
        Facts facts = AnyFight(random);
        facts.own[D].goes = random.Chance(0.2f);
        facts.own[H].goes = !facts.own[D].goes && random.Chance(0.2f);
        for (std::size_t self : {D, H})
            faults += broken(facts, self, rule(facts, self));
    }
    return faults;
}

template <typename Change>
Rule Blind(Change change)
{
    return [change](Facts const& facts, std::size_t self)
    {
        Facts other = facts;
        Numbers numbers;
        change(other, numbers, self);
        return Evaluate(other, self, numbers);
    };
}

// (d) An enemy has no place for what a player cannot see
template <typename Who>
concept TellsSecrets = requires(Who who) { who.controls; } || requires(Who who) { who.mana; };
static_assert(TellsSecrets<Own> && !TellsSecrets<decltype(Facts{}.enemy)::value_type>);

void Invariants()
{
    Check(BothHold(Real) == 0, "(a) never both hold at once, whatever each of them sees");
    Check(BothHold(Blind([](Facts& facts, Numbers&, std::size_t self) { facts.own[1 - self].goes = false; })) > 0,
          "mutant refused: (a) without the mate's goal");

    // (b) the other one has a victim, unless the healer is fought by nobody's choice
    auto const idle = [](Facts const& facts, std::size_t self, Call const& call)
    {
        Facts mine = facts;
        mine.own[D].goes = mine.own[H].goes = false;
        return Holds(Evaluate(mine, 1 - self)) && !Holds(Evaluate(mine, self)) && !facts.own[D].goes &&
               !facts.own[H].goes && call.victim == 0;
    };
    Check(Faults(Real, idle) == 0, "(b) who does not get the part has the victim");
    Check(Faults(
              [](Facts const& facts, std::size_t self)
              {
                  Call const call = Evaluate(facts, self);
                  return Holds(call) ? call : Call{};
              },
              idle) > 0,
          "mutant refused: (b) the loser is told nothing");

    // (c) it is over when one of the four is dead, an own one is in danger or nothing long is left
    auto const late = [](Facts const& facts, std::size_t, Call const& call)
    {
        bool over = !facts.enemy[0].alive || !facts.enemy[1].alive || facts.enemy[0].defended;
        for (Own const& own : facts.own)
            over = over || !own.member.alive || (own.attacked && own.member.health < 0.35f);
        bool const going = facts.own[D].goes || facts.own[H].goes;
        return over && call.moment != (going ? Moment::Over : Moment::None);
    };
    Check(Faults(Real, late) == 0, "(c) a death, a danger or a full defence ends it");
    Check(Faults(
              Blind([](Facts& facts, Numbers&, std::size_t) { facts.own[D].attacked = facts.own[H].attacked = false; }),
              late) > 0,
          "mutant refused: (c) the danger of the own two is not read");
    Check(Faults(Blind([](Facts& facts, Numbers&, std::size_t) { facts.enemy[0].alive = true; }), late) > 0,
          "mutant refused: (c) a dead victim");
    auto const empty = [](Facts const& facts, std::size_t self, Call const& call)
    {
        return call.moment == Moment::HoldNow &&
               (call.control >= facts.own[self].count || facts.own[self].controls[call.control].lengthS < 4.0f);
    };
    Check(Faults(Real, empty) == 0, "(c) a hold is a long one");
    Check(Faults(Blind([](Facts&, Numbers& numbers, std::size_t) { numbers.longS = 1.0f; }), empty) > 0,
          "mutant refused: (c) short holds count");

    // (e) the dealer always has a victim and never a long way
    auto const stops = [](Facts const&, std::size_t self, Call const& call)
    {
        bool const runs = call.moment != Moment::None && call.moment != Moment::Over;
        return self == D && runs && (call.victim != FOE_DEALER || call.walk > 10.0f);
    };
    Check(Faults(Real, stops) == 0, "(e) the dealer goes on to attack");
    Check(Faults(Blind([](Facts&, Numbers& numbers, std::size_t) { numbers.dealerWalk = 30.0f; }), stops) > 0,
          "mutant refused: (e) a long way for the dealer");

    // (f) with a control at hand at a good moment one of the two goes, whatever comes ready later
    auto const keeps = [](Rule const& rule)
    {
        Facts facts = Fight();
        facts.own[H].count = 0;
        facts.own[H].yards = 5.0f;
        facts.own[H].Add(Control{3, 10.0f, 8.0f, 0.0f, 3.0f});
        return rule(facts, D).moment != Moment::HoldNow;
    };
    Check(!keeps(Real), "(f) no control waits for a better one");
    Check(keeps(
              [](Facts const& facts, std::size_t self)
              {
                  Way const soon = WayOf(facts.own[1 - self], 4.0f, 5.0f, {});
                  Way const now = WayOf(facts.own[1 - self], 4.0f, 0.0f, {});
                  return soon.control != now.control ? Call{} : Evaluate(facts, self);
              }),
          "mutant refused: (f) a wait for the mate's longer one");

    // (g) the first contact is no moment
    auto const early = [](Facts const& facts, std::size_t, Call const& call)
    { return Holds(call) && facts.contactAgeS < 5.0f; };
    Check(Faults(Real, early) == 0, "(g) no hold at the first contact");
    Check(Faults(Blind([](Facts&, Numbers& numbers, std::size_t) { numbers.openingS = 0.0f; }), early) > 0,
          "mutant refused: (g) no opening");
}

Moment At(Facts const& facts, std::size_t self) { return Evaluate(facts, self).moment; }

void Fights()
{
    Check(LeavesForm(true, true, true, true), "a druid in the tree leaves it for the set-up's Cyclone");
    Check(!LeavesForm(true, false, true, true), "for no other control");
    Check(!LeavesForm(true, true, false, true), "not when the part is not his");
    Check(!LeavesForm(false, true, true, true), "nothing to leave out of the tree");
    Check(!LeavesForm(true, true, true, false), "with the key off never");

    Facts facts = Fight();
    Call const call = Evaluate(facts, D);
    Check(call.moment == Moment::HoldNow && call.control == 0 && call.walk == 0.0f && call.healer == FOE_HEALER &&
              call.victim == FOE_DEALER,
          "who has the healer in reach holds him");
    Check(At(facts, H) == Moment::Partner, "the other one has the partner");

    facts.own[D].count = 0;
    Check(At(facts, H) == Moment::HoldNow && Evaluate(facts, H).walk == 10.0f, "else the one who walks");
    facts.own[H].yards = 29.0f;
    Check(At(facts, H) == Moment::None && At(facts, D) == Moment::None, "nobody walks that far");
    facts.own[H].yards = 5.0f;
    facts.own[H].sees = false;
    Check(Evaluate(facts, H).walk == 5.0f, "round the corner is a way too");
    facts.own[H].mana = 0.1f;
    Check(At(facts, H) == Moment::None, "a healer without mana holds nobody");

    facts = Fight();
    facts.own[H].goes = true;
    Check(At(facts, D) == Moment::Partner && At(facts, H) == Moment::HoldNow, "the mate's goal outranks the order");
    facts.enemy[0].health = 0.65f;
    Check(At(facts, H) == Moment::HoldNow, "a set-up that runs bears a heal");
    facts.enemy[0].health = 0.9f;
    Check(At(facts, H) == Moment::Partner, "not a full one");
    facts.own[D].count = facts.own[H].count = 0;
    facts.own[D].attacked = true;
    facts.own[D].member.health = 0.3f;
    Check(At(facts, H) == Moment::Over, "a goal that is up hears that it is over");

    facts = Fight();
    facts.enemy[0].health = 0.9f;
    Check(At(facts, D) == Moment::Partner, "no good moment: only the partner");
    facts.own[D].burstAgeS = 2.0f;
    Check(At(facts, D) == Moment::HoldNow, "a big cooldown on the partner is one");
    facts.own[D].fights = FOE_HEALER;
    Check(At(facts, D) == Moment::Partner, "on the healer it is none");
    facts.enemy[0].health = 0.4f;
    Check(At(facts, D) == Moment::Partner, "who fights the healer turns first");

    facts = Fight();
    facts.contactAgeS = 2.0f;
    Check(At(facts, D) == Moment::Partner, "at the first contact the partner is known already");
    facts.contactAgeS = -1.0f;
    Check(At(facts, D) == Moment::None, "before it nothing is");
    facts = Fight();
    facts.own[D].controls[0].readyS = 4.0f;
    facts.own[H].count = 0;
    Check(At(facts, D) == Moment::Partner, "a control that comes soon");
    facts.own[D].controls[0].readyS = 9.0f;
    Check(At(facts, D) == Moment::None, "one that does not");

    facts = Fight();
    facts.enemy[1].heldS = 5.0f;
    Check(At(facts, D) == Moment::Strike && At(facts, H) == Moment::Strike, "he is held: both strike");
    facts.enemy[1].heldS = 0.6f;
    Check(At(facts, D) == Moment::HoldNext && At(facts, H) == Moment::Strike, "the next hold before he is free");
    facts.own[D].controls[0].lengthS = 2.5f;
    Check(At(facts, D) == Moment::HoldNext, "a shorter one will do for it");
    facts.own[D].controls[0].castS = 1.5f;
    facts.enemy[1].heldS = 2.0f;
    Check(At(facts, D) == Moment::HoldNext, "a cast begins earlier");

    // VZ17b: when the next one lands, and which
    facts = Fight();
    facts.own[D].count = 0;
    facts.own[D].Add(Control{1, 3.0f, 30.0f, 0.0f, 0.0f});
    for (float const heldS : {0.05f, 0.3f, 0.7f})
    {
        facts.enemy[1].heldS = heldS;
        Check(At(facts, D) == Moment::HoldNext, "a press comes a hand's time later: at most that much is left");
    }
    facts.enemy[1].heldS = 0.75f;
    Check(At(facts, D) == Moment::Strike, "an instant waits until the hold is nearly over");
    facts.own[D].Add(Control{3, 8.0f, 30.0f, 1.5f, 0.0f});
    facts.enemy[1].heldS = 2.2f;
    Check(At(facts, D) == Moment::HoldNext && Evaluate(facts, D).control == 1, "the longest, though it has a cast");
    facts.enemy[1].heldS = 2.25f;
    Check(At(facts, D) == Moment::Strike, "nor before its time");
    facts.own[D].controls[1].lengthS = 2.5f;
    facts.enemy[1].heldS = 0.5f;
    Check(Evaluate(facts, D).control == 0, "diminishing returns make it the shorter one");
    facts.own[D].controls[1].lengthS = 3.0f;
    Check(Evaluate(facts, D).control == 0, "of two equals the one that lands first");
    facts.own[D].controls[0].lengthS = facts.own[D].controls[1].lengthS = 1.5f;
    Check(At(facts, D) == Moment::Strike, "nothing worth it is left");

    Check(HoldLengthS(10.0f, false, true, 1) == 10.0f, "the first of its kind lasts in full");
    Check(HoldLengthS(10.0f, false, true, 2) == 5.0f && HoldLengthS(10.0f, false, true, 3) == 2.5f,
          "the second half, the third a quarter");
    Check(HoldLengthS(10.0f, false, true, 0) == 10.0f, "a count the bot missed");
    Check(HoldLengthS(5.0f, true, false, 1) == 5.0f && std::abs(HoldLengthS(5.0f, true, true, 1) - 3.5f) < 0.001f,
          "a silence is shorter on those whose talents say so");

    facts = Fight();
    facts.enemy[1].defended = true;
    Check(At(facts, D) == Moment::None, "an immune healer is not held");
    facts = Fight();
    facts.thought = false;
    Check(At(facts, D) == Moment::None, "who does not think of it does nothing");
    facts = Fight();
    facts.own[D].person = true;
    Check(At(facts, H) == Moment::HoldNow, "a person's part is not waited for");
    facts = Fight();
    facts.enemy[1].healer = false;
    Check(At(facts, D) == Moment::None, "no set-up without an enemy healer");
    facts = Fight();
    facts.ownCount = facts.enemyCount = 3;
    Check(At(facts, D) == Moment::None, "nor in larger teams");

    facts = Fight();
    facts.own[H].yards = 8.0f;
    facts.own[D].Add(Control{4, 8.0f, 30.0f, 0.0f, 0.0f});
    Check(Evaluate(facts, D).control == 1, "of two that land together the longer one");
    facts.own[D].member.unit = HEALER;
    facts.own[H].member.unit = DEALER;
    Check(At(facts, H) == Moment::HoldNow && At(facts, D) == Moment::Partner, "of two equals the lower id");
    Check(DrawKey(7, 12000) == DrawKey(7, 19999) && DrawKey(7, 12000) != DrawKey(7, 20000) &&
              DrawKey(7, 12000) != DrawKey(8, 12000),
          "one draw for a healer and a stretch of time");
}

// VZ17a: nobody walks. The hold is for who has the healer in reach and in sight
void Standing()
{
    auto const call = [](Facts const& facts, std::size_t self) { return Evaluate(facts, self, InReach()).moment; };
    Facts facts = Fight();
    Check(call(facts, D) == Moment::HoldNow && call(facts, H) == Moment::Partner, "the one in reach holds");
    facts.own[D].yards = 31.0f;
    Check(call(facts, D) == Moment::None && call(facts, H) == Moment::None, "one yard too far: nobody");
    facts.own[H].yards = 7.0f;
    Check(call(facts, H) == Moment::HoldNow, "then the healer who has him at hand");
    facts.own[H].sees = false;
    Check(call(facts, H) == Moment::None, "not out of sight");
}

// The replay. One line is one moment of one team; setup-facts.js says what its columns are
struct Row
{
    std::string match;
    std::string dealerSpec;
    std::string healerSpec;
    long ms = 0;
    int team = 0;
    Facts facts;
    std::array<std::map<int, std::string>, PAIR> names;
    std::array<std::map<int, bool>, PAIR> silence;
    std::array<std::map<int, bool>, PAIR> runes;  // the rune for it may be spent
    bool low = false;                             // the partner has just fallen under half under our dealer's attacks
    char first = '-';                             // the dealer's first attack: p the partner, h the healer
    std::array<float, PAIR> holdS{};              // until this one's next hold of 2 s and more on the healer, 99: none
    std::array<float, PAIR> onPartnerS{};         // the same on the partner
    float turnS = 99.0f;                          // until the dealer's next attack on the partner
    bool healerStrikes = false;
};

bool ReadRow(std::string const& line, Row& row, bool forms)
{
    std::istringstream in(line);
    auto const member = [&in](Member& m) { in >> m.unit >> m.alive >> m.health >> m.heldS >> m.defended; };
    in >> row.match >> row.ms >> row.team >> row.facts.contactAgeS >> row.low >> row.first;
    row.facts.ownCount = row.facts.enemyCount = PAIR;
    member(row.facts.enemy[0]);
    member(row.facts.enemy[1]);
    row.facts.enemy[1].healer = true;
    for (std::size_t i = 0; i < PAIR; ++i)
    {
        Own& own = row.facts.own[i];
        int count = 0;
        in >> (i == D ? row.dealerSpec : row.healerSpec);
        member(own.member);
        own.member.healer = i == H;
        in >> own.member.known >> own.member.liveS >> own.attacked >> own.mana >> own.burstAgeS >> own.yards >>
            own.sees >> own.fights >> count;
        for (int n = 0; n < count; ++n)
        {
            Control control;
            std::string name, flags;
            in >> name >> flags >> control.lengthS >> control.reach >> control.castS >> control.readyS;
            control.row = static_cast<std::uint8_t>(n);
            row.names[i][n] = name;
            row.silence[i][n] = flags.find('s') != std::string::npos;
            row.runes[i][n] = flags.find('r') != std::string::npos;
            if (forms || flags.find('f') == std::string::npos)
                own.Add(control);
        }
        in >> row.holdS[i] >> row.onPartnerS[i];
    }
    in >> row.turnS >> row.healerStrikes;
    return static_cast<bool>(in);
}

struct Tally
{
    int cases = 0, named = 0, either = 0, partner = 0, silence = 0, rune = 0;
};

void Print(std::map<std::string, Tally> const& tallies, int matches)
{
    for (auto const& [name, t] : tallies)
        std::printf("   %-44s %5d | %.2f a match | %.2f | %.2f | %.2f | %.2f | %.2f\n", name.c_str(), t.cases,
                    1.0 * t.cases / matches, 1.0 * t.named / t.cases, 1.0 * t.either / t.cases,
                    1.0 * t.partner / t.cases, 1.0 * t.silence / t.cases, 1.0 * t.rune / t.cases);
}

int Replay(std::string const& file, Numbers const& numbers, bool forms)
{
    constexpr long STEP_MS = 500, SAME_CASE_MS = 10000, GOAL_MS = 3000;
    constexpr float SOON_S = 6.0f;
    std::ifstream in(file);
    if (!in)
    {
        std::printf("no file %s\n", file.c_str());
        return 1;
    }
    std::map<std::string, Tally> now, next;
    std::map<std::string, int> lows, seconds;
    std::string line, team;
    int matches = 0, rows = 0, both = 0;
    std::string lastMatch;
    std::array<long, PAIR> goal{};
    long lastNow = 0, lastNext = 0, lastTurn = 0, lowMs = 0;
    bool wasHeld = false, lowOpen = false;
    std::string lowWhy;
    auto const endLow = [&]()
    {
        if (lowOpen)
            ++lows[lowWhy];
        lowOpen = false;
    };
    while (std::getline(in, line))
    {
        Row row;
        if (!ReadRow(line, row, forms))
        {
            std::printf("a broken line: %s\n", line.c_str());
            return 1;
        }
        ++rows;
        matches += row.match != lastMatch;
        lastMatch = row.match;
        if (std::string const key = row.match + "/" + std::to_string(row.team); key != team)
        {
            endLow();
            team = key;
            goal = {};
            lastNow = lastNext = lastTurn = -SAME_CASE_MS;
            wasHeld = false;
        }
        Member const& healer = row.facts.enemy[1];
        bool const held = healer.heldS > 0.0f;
        if (held && !wasHeld)
            goal = {};
        wasHeld = held;
        std::array<Call, PAIR> calls;
        for (std::size_t i = 0; i < PAIR; ++i)
        {
            for (std::size_t j = 0; j < PAIR; ++j)
                row.facts.own[j].goes = goal[j] > row.ms;
            calls[i] = Evaluate(row.facts, i, numbers);
            goal[i] = Holds(calls[i]) ? row.ms + GOAL_MS : 0;
        }
        both += Holds(calls[D]) && Holds(calls[H]);

        for (std::size_t i = 0; i < PAIR; ++i)
        {
            if (!Holds(calls[i]))
                continue;
            bool const isNext = calls[i].moment == Moment::HoldNext;
            long& last = isNext ? lastNext : lastNow;
            bool const fresh = row.ms - last >= (isNext ? 4000 : SAME_CASE_MS);
            last = row.ms;
            if (!fresh)
                continue;
            int const control = row.facts.own[i].controls[calls[i].control].row;
            std::string const spec = i == D ? row.dealerSpec : row.healerSpec;
            float const walk = calls[i].walk;
            std::string const who = i == D ? "dealer" : "healer";
            std::string const way = walk <= 0    ? "in reach"
                                    : walk <= 5  ? "to 5 yd"
                                    : walk <= 10 ? "to 10 yd"
                                                 : "to 20 yd";
            bool const named = row.holdS[i] <= SOON_S;
            bool const either = named || row.holdS[1 - i] <= SOON_S;
            std::string const why = row.facts.enemy[0].health < numbers.lowIn ? "low" : "burst";
            for (std::string const& key :
                 {std::string(" all"), " moment: " + why, " part: " + who, " way: " + who + " " + way,
                  who + " " + spec.substr(0, spec.find(':')) + " " + row.names[i][control]})
            {
                Tally& tally = (isNext ? next : now)[key];
                ++tally.cases;
                tally.named += named;
                tally.either += either;
                tally.partner += row.onPartnerS[i] <= SOON_S;
                tally.silence += row.silence[i][control];
                tally.rune += row.runes[i][control];
            }
        }

        if (lowOpen && (row.ms - lowMs > 1000))
            endLow();
        if (row.low)
        {
            endLow();
            lowOpen = true;
            lowMs = row.ms;
            ++lows["0 cases"];
            Facts calm = row.facts;
            calm.own[D].attacked = calm.own[H].attacked = false;
            Facts late = row.facts;
            late.contactAgeS = 100.0f;
            Facts turned = row.facts;
            turned.own[D].fights = turned.own[H].fights = row.facts.enemy[0].unit;
            auto const would = [&numbers](Facts const& facts)
            { return Holds(Evaluate(facts, D, numbers)) || Holds(Evaluate(facts, H, numbers)); };
            lowWhy = held                          ? "1 he is held already"
                     : would(late)                 ? "3 first contact"
                     : would(calm)                 ? "4 an own one is in danger"
                     : would(turned)               ? "5 one of us strikes the healer"
                     : row.facts.enemy[0].defended ? "6 the partner has a full defence"
                                                   : "7 nobody has a long control at hand";
        }
        if (lowOpen && !held && (calls[D].moment == Moment::HoldNow || calls[H].moment == Moment::HoldNow))
        {
            lowWhy = calls[D].moment == Moment::HoldNow ? "2 hold now: dealer" : "2 hold now: healer";
            if (row.holdS[D] <= SOON_S || row.holdS[H] <= SOON_S)
                ++lows["2 of them done already"];
        }

        Own const& dealer = row.facts.own[D];
        bool const onHealer = dealer.fights == healer.unit;
        bool const known = calls[D].moment == Moment::Partner;
        seconds["a all"] += 1;
        seconds["b partner"] += known;
        seconds["c partner, dealer on the healer"] += known && onHealer;
        if (row.first != '-')
        {
            ++seconds["n first attacks"];
            seconds["n first attacks: on the healer"] += row.first == 'h';
            seconds["n first attacks: on the healer, partner known"] += row.first == 'h' && known;
        }
        if (known && onHealer && row.facts.contactAgeS >= numbers.openingS &&
            IsGood(row.facts, row.facts.enemy[1], false, numbers))
        {
            if (row.ms - lastTurn >= SAME_CASE_MS)
            {
                ++seconds["n turn in mid-fight"];
                seconds["n turn in mid-fight: done within 6 s"] += row.turnS <= SOON_S;
            }
            lastTurn = row.ms;
        }
        if (calls[H].moment == Moment::Strike && row.facts.own[H].member.heldS <= 0.0f)
        {
            bool const well = std::min(dealer.member.health, row.facts.own[H].member.health) >= 0.7f;
            seconds["d strike, healer free"] += 1;
            seconds["d strike, healer free: strikes"] += row.healerStrikes;
            seconds["e strike, team over 70 %"] += well;
            seconds["e strike, team over 70 %: strikes"] += well && row.healerStrikes;
        }
    }
    endLow();
    std::printf("== %s: %d matches, %d moments; both hold at once %d; walks %.0f / %.0f yd, forms %d, long %.1f s\n",
                file.c_str(), matches, rows, both, numbers.dealerWalk, numbers.healerWalk, forms, numbers.longS);
    std::printf(
        " hold now: cases | a match | the named one holds him 2 s+ within 6 s today | either does | the named one "
        "holds the partner instead | a silence | its rune may be spent\n");
    Print(now, matches);
    std::printf(" hold next (the same columns)\n");
    Print(next, matches);
    std::printf(" the partner falls under half under our dealer\n");
    for (auto const& [name, n] : lows)
        std::printf("   %-44s %5d | %.2f\n", name.c_str(), n, 1.0 * n / lows["0 cases"]);
    std::printf(" seconds (n: cases)\n");
    for (auto const& [name, n] : seconds)
        std::printf("   %-52s %8.0f | %.2f a match\n", name.c_str(), name[0] == 'n' ? n : n * STEP_MS / 1000.0,
                    (name[0] == 'n' ? n : n * STEP_MS / 1000.0) / matches);
    return 0;
}
}  // namespace

int main(int argc, char** argv)
{
    if (argc > 2 && std::string(argv[1]) == "--replay")
    {
        Numbers numbers;
        if (argc > 4)
        {
            numbers.dealerWalk = std::strtof(argv[3], nullptr);
            numbers.healerWalk = std::strtof(argv[4], nullptr);
        }
        if (argc > 6)
            numbers.longS = std::strtof(argv[6], nullptr);
        return Replay(argv[2], numbers, argc > 5 && argv[5][0] == '1');
    }
    Invariants();
    Fights();
    Standing();
    std::cout << "setup-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
