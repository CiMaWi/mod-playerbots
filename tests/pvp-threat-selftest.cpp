/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of who is a threat to a bot in the open world (src/Ai/World/Pvp/PvpThreatRules.h, WP66): every row
// of the rule, the sides around a far and a near foe, that nobody the bot would start on is a threat nor one whose
// fight it would join, the hold and each end, what is answered between two pictures, and the row's amount. Then how the
// rules of awareness and steering read a player's reach: as a creature's but for the differences (busy, height, never
// taken, it moves on, seen from afar, remembered longer). Build (module root):
//   clang++ -std=c++20 -Wall -Wextra -I src/Ai/World/Pvp -I src/Ai/Awareness -I src/Ai/Steering -I src/Ai/Base/Table
//       -I src/Ai/World/Rpg -I src/Bot -I src/Bot/Engine/Table -I src/Mgr/Travel tests/pvp-threat-selftest.cpp
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "AwarenessRules.h"
#include "PvpFlagRules.h"
#include "PvpThreatRules.h"
#include "SteeringRules.h"
#include "ThreatWalkRules.h"

using namespace WorldPvp;

namespace
{
constexpr uint32_t SECOND = 1000;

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

EnthusiasmValues const VALUES = FromConfig(WorldPvpConfig());

BotEnthusiasm Bot(double value, float aggression = 0.0f, float caution = 0.0f)
{
    BotEnthusiasm bot;
    NewTraits(bot, aggression, caution, 0.0f, 0.0f, 0, VALUES);
    bot.state.value = value;
    bot.state.atMs = 0;
    return bot;
}

ThreatWish Wish(double value)
{
    ThreatWish wish;
    wish.value = value;
    wish.line = 60.0f;
    wish.threshold = 60.0f;
    return wish;
}

ThreatFacts Even()
{
    ThreatFacts facts;
    facts.flagged = true;
    return facts;
}

ThreatWhy Why(ThreatFacts const& facts, double value, float shift = 0.0f)
{
    return WhyThreat(facts, Wish(value), [shift]() { return shift; });
}

void TestRule()
{
    Check(Why(Even(), 80.0) == ThreatWhy::None, "rule: a willing bot, an even player: none");
    Check(Why(Even(), 59.0) == ThreatWhy::Unwilling, "rule: below the line: a threat");
    Check(Why(Even(), 60.0) == ThreatWhy::Unwilling, "rule: exactly on the line a start is refused: a threat");
    Check(Why(Even(), 60.1) == ThreatWhy::None, "rule: above the line: none");
    Check(Why(Even(), 80.0, 40.0f) == ThreatWhy::Outnumbered, "rule: outnumbered: a threat");
    Check(Why(Even(), 80.0, 20.0f) == ThreatWhy::Outnumbered, "rule: exactly on the shifted threshold: a threat");
    Check(Why(Even(), 80.0, 19.0f) == ThreatWhy::None, "rule: above the shifted threshold: none");
    Check(Why(Even(), 50.0, -40.0f) == ThreatWhy::Unwilling, "rule: good sides do not lift a bot over its line");

    for (double value : {0.0, 80.0, 100.0})
    {
        std::string const at = " at " + std::to_string(static_cast<int>(value));
        ThreatFacts facts = Even();
        facts.colour = Colour::Red;
        Check(Why(facts, value) == ThreatWhy::Red, "rule: red whatever the value" + at);
        facts.flagged = false;
        Check(Why(facts, value) == ThreatWhy::None, "rule: no flag, no threat" + at);
        facts = Even();
        facts.colour = Colour::Grey;
        Check(Why(facts, value, 40.0f) == ThreatWhy::None, "rule: grey is never a threat" + at);
        facts = Even();
        facts.colour = Colour::Red;
        facts.fought = true;
        Check(Why(facts, value) == ThreatWhy::None, "rule: whom the bot fights is no threat" + at);
        for (float sign : {-1.0f, 1.0f})
        {
            facts = Even();
            facts.colour = Colour::Red;
            facts.heightYards = sign * 30.0f;
            Check(Why(facts, value) == ThreatWhy::Red, "rule: 30 yd of height still reach" + at);
            facts.heightYards = sign * 30.1f;
            Check(Why(facts, value) == ThreatWhy::None, "rule: more height does not" + at);
        }
    }
    for (Colour colour : {Colour::Green, Colour::Yellow, Colour::Orange})
    {
        ThreatFacts facts = Even();
        facts.colour = colour;
        Check(Why(facts, 80.0) == ThreatWhy::None && Why(facts, 0.0) == ThreatWhy::Unwilling,
              "rule: any other colour is the value's question");
    }
    // WP62: whom the bot would start on for its grudge is no threat, and a bot below its line still keeps away
    BotEnthusiasm grudging = Bot(80.0);
    NoteKiller(grudging, 7, 1000, VALUES);
    auto const against = [&](uint32_t guid, uint32_t nowSeconds, double value)
    { return Why(Even(), value, 30.0f - GrudgePoints(grudging, guid, nowSeconds, VALUES)); };
    Check(against(8, 1001, 80.0) == ThreatWhy::Outnumbered && against(7, 1001, 80.0) == ThreatWhy::None,
          "grudge: outnumbered, a stranger is a threat and the killer none");
    Check(against(7, 1000 + PvpKeep::KILLER_SECONDS, 80.0) == ThreatWhy::Outnumbered, "grudge: ends with the memory");
    Check(against(7, 1001, 59.0) == ThreatWhy::Unwilling, "grudge: below its line the bot keeps away from the killer");
    bool asked = false;
    WhyThreat(Even(), Wish(0.0),
              [&asked]()
              {
                  asked = true;
                  return 0.0f;
              });
    Check(!asked, "rule: the sides are not counted for an answer they cannot change");
}

void TestGate()
{
    for (int mask = 0; mask < 8; ++mask)
    {
        ThreatGate const gate{(mask & 1) != 0, (mask & 2) != 0, (mask & 4) != 0};
        Check(ThreatsApply(gate) == (mask == 1),
              "gate: only on, alone and outside a prohibited zone, case " + std::to_string(mask));
    }
    Check(!ThreatsApply({}), "gate: closed by default");
}

void TestWish()
{
    ThreatWish const plain = WishOf(Bot(70.0), 0, VALUES);
    Check(plain.value == 70.0 && plain.threshold == 60.0f && plain.line == 60.0f, "wish: a neutral bot's line is 60");
    BotEnthusiasm const cautious = Bot(70.0, 1.0f, 1.0f);
    ThreatWish const floor = WishOf(cautious, 0, VALUES);
    Check(floor.line == cautious.line && floor.threshold == JoinBaseThreshold(1.0f, false, VALUES),
          "wish: the line is the fight line, with the flee threshold's floor");

    BotEnthusiasm holder = Bot(50.0);
    Check(WhyThreat(Even(), WishOf(holder, 0, VALUES), []() { return 0.0f; }) == ThreatWhy::Unwilling,
          "wish: 50 does not fight at 60");
    holder.atObjective = true;
    Check(WishOf(holder, 0, VALUES).line == 40.0f &&
              WhyThreat(Even(), WishOf(holder, 0, VALUES), []() { return 0.0f; }) == ThreatWhy::None,
          "wish: at an objective it wants to hold, it does");
    ThreatFacts red = Even();
    red.colour = Colour::Red;
    Check(WhyThreat(red, WishOf(holder, 0, VALUES), []() { return 0.0f; }) == ThreatWhy::Red,
          "wish: red stays a threat at an objective");

    // Aggression -1: the line is the scale's top, where its value rests
    BotEnthusiasm peaceable = Bot(100.0, -1.0f);
    for (bool objective : {false, true})
    {
        peaceable.atObjective = objective;
        Check(WhyThreat(Even(), WishOf(peaceable, 0, VALUES), []() { return -40.0f; }) == ThreatWhy::Unwilling,
              "wish: a bot that never starts a fight sees a threat at any value");
    }
}

void TestSides()
{
    using Players = std::vector<SidePlayer>;
    auto const shift = [](Players const& players, std::size_t foe)
    { return BalanceJoinShift(BalanceAgainst(players, foe, 40, VALUES), VALUES); };
    SidePlayer const bot{0.0f, 0.0f, true, Colour::Yellow, 1.0f};
    auto const foe = [](float x, float y = 0.0f) { return SidePlayer{x, y, false, Colour::Yellow, 1.0f}; };
    auto const ally = [](float x) { return SidePlayer{x, 0.0f, true, Colour::Yellow, 1.0f}; };

    Check(shift({bot, foe(30.0f)}, 1) == 0.0f, "sides: one against one is even");
    Check(shift({bot, foe(60.0f)}, 1) == 0.0f, "sides: also from far");
    float const near = shift({bot, foe(30.0f), foe(35.0f), foe(38.0f)}, 1);
    float const far = shift({bot, foe(60.0f), foe(65.0f), foe(68.0f)}, 1);
    Check(near > 0.0f && far == near, "sides: three together count before the bot is among them");
    Check(shift({bot, foe(60.0f), foe(-60.0f)}, 1) == 0.0f, "sides: one far from the foe is not at its side");
    Check(shift({bot, foe(30.0f), foe(60.0f)}, 1) == 0.0f, "sides: around a near foe the bot's own circle counts");
    Check(shift({bot, ally(10.0f), foe(60.0f), foe(65.0f)}, 2) == 0.0f, "sides: two against two");
    Check(shift({bot, ally(70.0f), foe(60.0f), foe(65.0f)}, 2) > 0.0f, "sides: an ally away from the bot is none");
    Players hurt = {bot, foe(30.0f)};
    hurt[0].healthShare = 0.4f;
    Check(shift(hurt, 1) > 0.0f, "sides: a hurt bot is behind");
    // More than a picture holds is no overrun
    Players crowd(THREATS_MAX + 8, foe(10.0f));
    crowd[0] = bot;
    Check(shift(crowd, 1) > 0.0f, "sides: a crowd past the array");
}

// The entering check (Judge) and this rule on the same sides: whom a bot would start on is never a threat to it, over
// the traits, the value, the group's hold, the colour, the graveyard, the objective and the enemies' number and health
void TestAgreement()
{
    int starts = 0;
    int threats = 0;
    int calm = 0;
    std::string problem;
    for (float aggression : {-1.0f, -0.5f, 0.0f, 0.5f, 1.0f})
        for (float caution : {-1.0f, 0.0f, 1.0f})
            for (int step = 0; step < 50; ++step)
                for (int mask = 0; mask < 8; ++mask)
                    for (Colour colour : {Colour::Green, Colour::Yellow, Colour::Orange})
                        for (float health : {0.1f, 0.6f, 1.0f})
                            for (std::size_t enemies : {1, 2})
                            {
                                // Off every threshold: on one, a value refuses the start and is a threat (TestRule)
                                BotEnthusiasm bot = Bot(2.0 * step + 0.77, aggression, caution);
                                bot.atObjective = (mask & 1) != 0;
                                bot.groupEngaged = (mask & 2) != 0;
                                SetFlee(bot, VALUES);
                                NewView(bot, false, 0, VALUES);
                                std::vector<SidePlayer> players = {{0.0f, 0.0f, true, Colour::Yellow, 1.0f},
                                                                   {30.0f, 0.0f, false, colour, health}};
                                if (enemies == 2)
                                    players.push_back({35.0f, 0.0f, false, Colour::Yellow, 1.0f});
                                bot.balance = BalanceAgainst(players, 1, 40, VALUES);
                                bot.nearGraveyard = (mask & 4) != 0;

                                Entering entering;
                                entering.facts = FactsFor(bot, colour, false, false);
                                Judge(entering, bot, 0, true, VALUES);
                                DropFacts drop;
                                drop.value = ValueAt(bot, 0, VALUES);
                                drop.line = bot.line;
                                ThreatFacts facts = Even();
                                facts.colour = colour;
                                bool const entersNow = entering.enters && !DropsWilling(drop);
                                bool const threat =
                                    WhyThreat(facts, WishOf(bot, 0, VALUES), [&]()
                                              { return BalanceJoinShift(bot.balance, VALUES); }) != ThreatWhy::None;
                                starts += entersNow ? 1 : 0;
                                threats += threat ? 1 : 0;
                                calm += !entersNow && !threat ? 1 : 0;
                                if (entersNow && threat && problem.empty())
                                    problem = ": aggression " + std::to_string(aggression) + " caution " +
                                              std::to_string(caution) + " value " + std::to_string(drop.value) +
                                              " case " + std::to_string(mask);
                            }
    Check(problem.empty(), "agreement: a bot starts on a player it keeps away from" + problem);
    Check(starts > 1000 && threats > 1000 && calm > 1000, "agreement: starts, threats and neither all occur");
}

struct Ended
{
    uint64_t guid;
    ThreatEnd end;
};

// One look at these players; returns the ends it told
struct Look
{
    ThreatMemo memo;
    bool joins = false;  // of all its players
    std::vector<Ended> ends;
    std::vector<ThreatNote> notes;

    void At(uint32_t nowMs, std::vector<std::pair<uint64_t, std::pair<ThreatFacts, ThreatWhy>>> const& players,
            bool holdsEveryone = true)
    {
        ends.clear();
        notes.clear();
        auto const told = [this](HeldThreat const& threat, ThreatEnd end) { ends.push_back({threat.guid, end}); };
        BeginLook(memo, nowMs, told);
        for (auto const& [guid, what] : players)
        {
            notes.push_back(NoteThreat(memo, guid, what.first, ThreatAnswer{what.second, joins}, 20.0f, nowMs));
            if (notes.back().end != ThreatEnd::None)
                ends.push_back({guid, notes.back().end});
        }
        EndLook(memo, holdsEveryone, nowMs, told);
    }

    bool OneEnd(uint64_t guid, ThreatEnd end) const
    {
        return ends.size() == 1 && ends[0].guid == guid && ends[0].end == end;
    }
};

void TestHold()
{
    auto const held = std::pair{Even(), ThreatWhy::Unwilling};
    auto const calm = std::pair{Even(), ThreatWhy::None};
    uint32_t const start = 5 * SECOND;

    Look look;
    look.At(start, {{7, calm}});
    Check(!look.memo.count && !look.notes[0].holds, "hold: no threat is not kept");
    look.At(start, {{7, held}});
    Check(look.notes[0].began && look.notes[0].holds && look.memo.count == 1, "hold: it begins once");
    look.At(start + SECOND, {{7, held}});
    Check(!look.notes[0].began && look.notes[0].holds, "hold: and goes on");
    look.At(start + 10 * SECOND, {{7, calm}});
    Check(look.notes[0].holds && look.ends.empty(), "hold: 9 s after the rule last held it lasts");
    look.At(start + 11 * SECOND - 1, {{7, calm}});
    Check(look.notes[0].holds, "hold: 1 ms before the end");
    Look again = look;
    look.At(start + 11 * SECOND, {{7, calm}});
    Check(!look.notes[0].holds && look.OneEnd(7, ThreatEnd::Lapsed) && !look.memo.count, "hold: 10 s end it");
    again.At(start + 11 * SECOND, {{7, held}});
    again.At(start + 20 * SECOND, {{7, calm}});
    Check(again.notes[0].holds && again.memo.Find(7)->sinceMs == start, "hold: the rule holding again renews it");

    // At once
    ThreatFacts unflagged;
    ThreatFacts fought = Even();
    fought.fought = true;
    Look one;
    one.At(start, {{7, held}});
    Look two = one;
    Look three = one;
    Look four = one;
    one.At(start + SECOND, {{7, {unflagged, ThreatWhy::None}}});
    Check(one.OneEnd(7, ThreatEnd::Unflagged), "hold: its flag down ends it at once");
    two.At(start + SECOND, {{7, {fought, ThreatWhy::None}}});
    Check(two.OneEnd(7, ThreatEnd::Fought), "hold: a fight with it ends it at once");
    three.At(start + SECOND, {});
    Check(three.OneEnd(7, ThreatEnd::Gone) && !three.memo.count, "hold: out of the picture ends it at once");
    Look full = four;
    four.At(start + 9 * SECOND, {}, false);
    Check(four.ends.empty() && four.memo.count == 1, "hold: a picture that left units out cannot say it is gone");
    four.At(start + 10 * SECOND, {}, false);
    Check(four.OneEnd(7, ThreatEnd::Gone), "hold: but only for the hold");

    // Several, and more than fit
    full.At(start + SECOND, {{7, held}, {8, held}, {9, held}});
    full.At(start + 2 * SECOND, {{9, held}});
    Check(full.ends.size() == 2 && full.memo.count == 1 && full.memo.Find(9), "hold: each ends for itself");
    std::vector<std::pair<uint64_t, std::pair<ThreatFacts, ThreatWhy>>> many;
    for (uint64_t guid = 100; guid < 100 + THREATS_MAX + 3; ++guid)
        many.push_back({guid, held});
    Look crowd;
    crowd.At(start, many);
    Check(crowd.memo.count == THREATS_MAX && !crowd.notes.back().holds, "hold: no more than fit");
    std::size_t closed = 0;
    EndThreats(crowd.memo, ThreatEnd::Closed,
               [&closed](HeldThreat const&, ThreatEnd end) { closed += end == ThreatEnd::Closed ? 1 : 0; });
    Check(closed == THREATS_MAX && !crowd.memo.count, "hold: a closed gate ends them all");

    // No picture for as long as the hold: the same player met again is a new stay
    Look gap;
    gap.At(start, {{7, held}});
    gap.At(start + 10 * SECOND - 1, {{7, held}});
    Check(gap.ends.empty() && gap.memo.Find(7)->sinceMs == start, "hold: a gap within the hold is one stay");
    gap.At(start + 20 * SECOND - 1, {{7, held}});
    Check(gap.OneEnd(7, ThreatEnd::Lapsed) && gap.notes[0].began && gap.memo.count == 1 &&
              gap.memo.Find(7)->sinceMs == start + 20 * SECOND - 1,
          "hold: a longer one ends it, and it begins again");

    // The clock's wrap
    Look wrap;
    wrap.At(UINT32_MAX - SECOND, {{7, held}});
    wrap.At(3 * SECOND, {{7, calm}});
    Check(wrap.notes[0].holds, "hold: over the clock's wrap");
}

// The look takes a threat from 70 yd on and lets it go at 90, so none comes and goes at the edge
void TestNearBy()
{
    HeldThreat threat;
    Check(!NearBy(threat, 71.0f) && NearBy(threat, 70.0f), "near: from the look's reach on");
    Check(NearBy(threat, 90.0f) && NearBy(threat, 71.0f), "near: ... and kept a little farther out");
    Check(!NearBy(threat, 91.0f) && !NearBy(threat, 80.0f), "near: ... until it is out of that too");
}

// The enemy whose fight the bot would join is no threat: the bot goes there itself
void TestJoins()
{
    int asked = 0;
    auto const judge = [&asked](ThreatFacts const& facts, double value, bool held, bool joins)
    {
        asked = 0;
        return JudgeThreat(
            facts, Wish(value), held, []() { return 0.0f; },
            [&asked, joins]()
            {
                ++asked;
                return joins;
            });
    };
    ThreatAnswer answer = judge(Even(), 50.0, false, true);
    Check(answer.why == ThreatWhy::None && answer.joins && asked == 1, "joins: one the bot would join against is none");
    answer = judge(Even(), 50.0, false, false);
    Check(answer.why == ThreatWhy::Unwilling && !answer.joins, "joins: ... it is one when the join check fails");
    answer = judge(Even(), 80.0, false, true);
    Check(answer.why == ThreatWhy::None && !asked, "joins: not asked where nobody is a threat");
    Check(judge(Even(), 80.0, true, true).joins, "joins: asked of one that is held");
    ThreatFacts facts;
    Check(!judge(facts, 50.0, true, true).joins && !asked, "joins: not asked of one with its flag down");
    facts = Even();
    facts.fought = true;
    Check(!judge(facts, 50.0, true, true).joins && !asked, "joins: nor of one the bot fights");

    Look look;
    look.joins = true;
    look.At(5 * SECOND, {{7, {Even(), ThreatWhy::None}}});
    Check(look.ends.empty() && !look.memo.count, "joins: nothing begins");
    look.joins = false;
    look.At(6 * SECOND, {{7, {Even(), ThreatWhy::Unwilling}}});
    look.joins = true;
    look.At(7 * SECOND, {{7, {Even(), ThreatWhy::None}}});
    Check(look.OneEnd(7, ThreatEnd::Joins) && !look.notes[0].holds && !look.memo.count,
          "joins: a held one ends at once, without the hold");
}

void TestBetweenPictures()
{
    Look look;
    look.At(5 * SECOND, {{7, {Even(), ThreatWhy::Red}}});
    Check(ThreatFrom(look.memo, 7, false, 6 * SECOND) == Threat::Near, "answer: near with the own flag down");
    Check(ThreatFrom(look.memo, 7, true, 6 * SECOND) == Threat::Attackable, "answer: attackable with it up");
    Check(ThreatFrom(look.memo, 8, true, 6 * SECOND) == Threat::None, "answer: none for another player");
    Check(ThreatFrom(look.memo, 7, true, 15 * SECOND) == Threat::None, "answer: an old picture says nothing");
    Check(ThreatFrom(ThreatMemo{}, 7, true, 0) == Threat::None, "answer: none before the first picture");
    Check(ThreatReachYards(Threat::None) == 0.0f && ThreatReachYards(Threat::Near) == 25.0f &&
              ThreatReachYards(Threat::Attackable) == 40.0f,
          "answer: the reaches");
    Check(ThreatReachYards(Threat::Attackable) <= VALUES.balanceYards,
          "answer: the reach lies within the circle a start counts the sides in");
}

void TestAmount()
{
    HeldThreat threat;
    threat.sinceMs = 5 * SECOND;
    threat.yards = 33.4f;
    threat.why = ThreatWhy::Outnumbered;
    int64_t const begin = ThreatAmount(threat, true, ThreatEnd::None, 5 * SECOND);
    Check((begin & 1023) == 33 && ((begin >> 10) & 7) == 3 && ((begin >> 13) & 1) == 1 && (begin >> 14) == 0,
          "row: begin");
    int64_t const end = ThreatAmount(threat, false, ThreatEnd::Lapsed, 125 * SECOND);
    Check((end & 1023) == 33 && ((end >> 10) & 7) == 3 && ((end >> 13) & 1) == 0 && ((end >> 14) & 7) == 4 &&
              (end >> 17) == 120,
          "row: end");
    threat.yards = 5000.0f;
    Check((ThreatAmount(threat, false, ThreatEnd::None, 5 * SECOND) & 1023) == 1023, "row: the distance's limit");
}

// --- How the shared rules read a player's reach ---

namespace Rules = AwarenessRules;

Rules::Seen Enemy(uint64_t guid, float x, float reach, Rules::UnitType type)
{
    Rules::Seen seen;
    seen.guid = guid;
    seen.type = type;
    seen.side = Rules::Side::Enemy;
    seen.x = seen.homeX = x;
    seen.reachYards = reach;
    seen.inSight = true;
    if (type == Rules::UnitType::Player)
        seen.bandYards = REACH_HEIGHT_YARDS;
    return seen;
}

Rules::Picture Of(std::vector<Rules::Seen> const& units)
{
    Rules::Picture picture;
    picture.self.guid = 1;
    picture.self.level = 40;
    for (Rules::Seen const& unit : units)
        picture.units[picture.count++] = unit;
    return picture;
}

void TestAwareness()
{
    using Rules::UnitType;
    Rules::Seen const player = Enemy(2, 30.0f, 40.0f, UnitType::Player);
    Rules::Seen const creature = Enemy(3, 30.0f, 40.0f, UnitType::Creature);
    Rules::Seen plain = player;
    plain.reachYards = 0.0f;
    Rules::Approach approach;
    approach.toX = 30.0f;

    // One that is no threat has no reach (MarkThreats): it is in nobody's way
    Check(!Rules::HasReach(plain) && !Rules::CountsForPoint(plain) &&
              Rules::JudgePoint(Of({plain}), 0.0f, 0.0f).clear && !Rules::CountScene(Of({plain}), 0).nearby,
          "awareness: a player with no reach counts nowhere");
    Check(Rules::HasReach(player) && Rules::HasReach(creature), "awareness: a threat has a reach as a creature has");
    Check(Rules::Covers(player, 0.0f, 0.0f, 0.0f) && !Rules::Covers(plain, 0.0f, 0.0f, 0.0f),
          "awareness: a threat covers, another player does not");
    Rules::PointAnswer const near = Rules::JudgePoint(Of({player}), 0.0f, 0.0f);
    Check(!near.clear && near.reaching == 1 && near.players == 1 && near.nearest == 2,
          "awareness: a point in its reach is not clear");
    Check(Rules::JudgePoint(Of({player}), -20.0f, 0.0f).clear, "awareness: a point outside it is");
    Rules::PointAnswer const both = Rules::JudgePoint(Of({player, creature}), 0.0f, 0.0f);
    Check(both.reaching == 2 && both.players == 1, "awareness: a creature is no player");
    Check(Rules::CountScene(Of({player}), 0).nearby == 1, "awareness: the scene counts it");

    // Busy: a player that fights something is as dangerous as before
    Rules::Seen fighting = player;
    fighting.busy = Rules::Busy::Fighting;
    fighting.fightsGuid = 99;
    Check(!Rules::JudgePoint(Of({fighting}), 0.0f, 0.0f).clear, "awareness: a busy player counts");
    Rules::Seen dead = player;
    dead.busy = Rules::Busy::Dead;
    Check(Rules::JudgePoint(Of({dead}), 0.0f, 0.0f).clear, "awareness: a dead one does not");

    // Height: planar for a creature, within the band for a player
    for (float height : {30.0f, 31.0f})
    {
        Rules::Seen high = player;
        high.z = height;
        Rules::Seen highCreature = creature;
        highCreature.z = height;
        bool const reaches = height <= REACH_HEIGHT_YARDS;
        Check(Rules::JudgePoint(Of({high}), 0.0f, 0.0f).clear != reaches &&
                  Rules::CountScene(Of({high}), 0).nearby == (reaches ? 1 : 0),
              "awareness: a player's band");
        Check(!Rules::JudgePoint(Of({highCreature}), 0.0f, 0.0f).clear, "awareness: a creature at any height");
    }

    // Never taken: the ghost does not rise beside it, however weak
    Rules::PointAnswer weak;
    weak.inView = true;
    weak.reaching = 1;
    Check(Rules::TakeableAtRise(weak, Rules::WORTH_START), "awareness: a weak creature is taken at the rise");
    weak.players = 1;
    Check(!Rules::TakeableAtRise(weak, Rules::WORTH_START), "awareness: a player never");

    // The join stays the creatures' own question
    Check(Rules::ApproachClause(player, approach, true) == Rules::JoinClause::None &&
              Rules::ApproachClause(creature, approach, true) != Rules::JoinClause::None,
          "awareness: only a creature joins on the approach");
}

void TestSteering()
{
    namespace Steer = SteeringRules;
    Steer::Unit unit;
    unit.id = 5;
    unit.x = 20.0f;
    unit.aggroReach = 25.0f;
    unit.bandYards = REACH_HEIGHT_YARDS;
    unit.inSight = true;
    std::array<Steer::Entry, 4> out;
    auto const kept = [&out](Steer::Unit const& of)
    { return Steer::AddDefaults(&of, 1, nullptr, 0, 1, 0.0f, false, out.data(), out.size()); };

    for (Steer::UnitState state : {Steer::UnitState::Free, Steer::UnitState::FightsOther, Steer::UnitState::RunsHome})
    {
        unit.state = state;
        bool const free = state == Steer::UnitState::Free;
        unit.player = false;
        Check(kept(unit) == (free ? 1u : 0u) && Steer::Busy(unit) == !free,
              "steering: a busy creature has no keep-out");
        unit.player = true;
        Check(kept(unit) == 1 && !Steer::Busy(unit), "steering: a player with a reach has one, busy or not");
    }
    unit.state = Steer::UnitState::Free;
    unit.heightToBot = REACH_HEIGHT_YARDS + 1.0f;
    Check(!kept(unit), "steering: none outside its band");
    unit.heightToBot = 0.0f;
    unit.aggroReach = 0.0f;
    Check(!kept(unit) && !Steer::IsThreat(unit),
          "steering: none without a reach, as every player has who is no threat");

    // Seen from afar, and remembered behind a tree for longer than a creature
    Steer::Watcher const bot;
    unit.x = 65.0f;
    unit.aggroReach = 25.0f;
    Check(Steer::IsThreat(unit) && Steer::HasAttention(bot, unit), "steering: a threat has the attention from afar");
    unit.inSight = false;
    unit.unseenSeconds = 5.0f;
    Check(kept(unit) == 1 && Steer::HasAttention(bot, unit), "steering: also out of sight for a while");
    unit.unseenSeconds = Steer::THREAT_LAPSE_SECONDS;
    Check(!kept(unit) && !Steer::HasAttention(bot, unit), "steering: ... not for ever");
    unit.unseenSeconds = 5.0f;
    unit.player = false;
    Check(!kept(unit) && !Steer::IsThreat(unit), "steering: a creature is forgotten sooner");
    unit.inSight = true;
    Check(!Steer::HasAttention(bot, unit), "steering: ... and has it from near only");

    Steer::Met met;
    met.judged = Steer::Judged::Take;
    Check(Steer::Takeable(met) && !Steer::Moves(met), "steering: a creature that stays put, and may be taken");
    met.unit.player = true;
    Check(!Steer::Takeable(met) && Steer::Moves(met), "steering: a player is never taken and moves on");
}
// --- WP68: giving the place up ---

void TestPlaceWhy()
{
    PlaceFacts none;
    Check(WhyGivesUp(none) == PlaceWhy::None, "place: no reason, it stays");
    for (bool const shortened : {false, true})
    {
        std::string const way = shortened ? " (shortened)" : "";
        uint32_t const by = shortened ? PLACE_SHORT : 1;
        PlaceFacts facts;
        facts.shortened = shortened;
        facts.threatMs = PLACE_DRIVEN_MS / by;
        Check(WhyGivesUp(facts) == PlaceWhy::None, "place: a threat near drives no bot with its flag down off" + way);
        facts.flagged = true;
        Check(WhyGivesUp(facts) == PlaceWhy::Driven, "place: ... but one with its flag up" + way);
        --facts.threatMs;
        Check(WhyGivesUp(facts) == PlaceWhy::None, "place: ... and not before the time" + way);
        for (bool const flagged : {false, true})
        {
            PlaceFacts work;
            work.shortened = shortened;
            work.flagged = flagged;
            work.coveredMs = PLACE_COVERED_MS / by;
            Check(WhyGivesUp(work) == PlaceWhy::Covered, "place: covered work, whatever the flag" + way);
            work.passes = true;
            Check(WhyGivesUp(work) == PlaceWhy::None, "place: one that goes past the threats works on" + way);
            work.passes = false;
            --work.coveredMs;
            Check(WhyGivesUp(work) == PlaceWhy::None, "place: covered, but not long enough" + way);
        }
        Check(PLACE_COVERED_MS / by + 2 * PLACE_LOOK_MS < SteeringRules::THREAT_PATIENCE_MS / by,
              "place: judged two looks before the bot would go past" + way);
    }
    PlaceFacts left;
    left.left = true;
    left.passes = true;
    Check(WhyGivesUp(left) == PlaceWhy::Left, "place: a fight it left");
    Check(std::string_view(Word(PlaceWhy::Rose)) == "rose" && std::string_view(Word(PlaceWhy::Covered)) == "covered",
          "place: the words of the rows");
    Check(StaysHere(false, false) && !StaysHere(false, true) && !StaysHere(true, false) && !StaysHere(true, true),
          "place: only a bot with its flag down and nothing elsewhere stays");
}

void TestPlaceBound()
{
    for (uint32_t const start : {0u, 5000u, 0xFFFFFFFFu - 20 * SECOND})
    {
        std::string const at = " from " + std::to_string(start);
        PlaceMemo memo;
        Check(MayGiveUp(memo, start) && !LeftFight(memo, start), "place: free at first" + at);
        memo.leftMs = CoverStamp(start);
        Check(LeftFight(memo, start + PLACE_LEFT_MS - 1) && !LeftFight(memo, start + PLACE_LEFT_MS + 1),
              "place: a fight it left counts for its time" + at);
        memo.stayMs = CoverStamp(start);
        Check(!MayGiveUp(memo, start + PLACE_STAY_MS - 1) && MayGiveUp(memo, start + PLACE_STAY_MS + 1),
              "place: after an answer that it stays it is not asked at once" + at);
        memo.gaveUpMs = CoverStamp(start);
        Check(!MayGiveUp(memo, start + PLACE_BOUND_MS - 1) && MayGiveUp(memo, start + PLACE_BOUND_MS + 1),
              "place: one in the bound" + at);
        PlaceMemo quiet;
        Check(PlaceLookDue(quiet, start, true) && !PlaceLookDue(quiet, start + PLACE_QUIET_LOOK_MS - 1, true) &&
                  PlaceLookDue(quiet, start + PLACE_LOOK_MS + 1) &&
                  PlaceLookDue(quiet, start + PLACE_LOOK_MS + PLACE_QUIET_LOOK_MS + 2, true),
              "place: a look less often while no threat is known" + at);
        Check(WatchesPlace(false, false, true) && WatchesPlace(false, true, false) &&
                  WatchesPlace(true, false, false) && !WatchesPlace(false, false, false),
              "place: a flagged bot that stands looks round for itself" + at);
        Check(PlaceLookDue(memo, start) && !PlaceLookDue(memo, start + PLACE_LOOK_MS - 1) &&
                  PlaceLookDue(memo, start + PLACE_LOOK_MS + 1),
              "place: a look at its cadence" + at);
    }
}

void TestStay()
{
    ThreatMemo memo;
    auto const none = [](HeldThreat const&, ThreatEnd) {};
    ThreatFacts facts;
    facts.flagged = true;
    ThreatAnswer const holds{ThreatWhy::Unwilling, false};
    for (uint32_t s = 0; s <= 60; s += 3)
    {
        BeginLook(memo, s * SECOND, none);
        NoteThreat(memo, 7, facts, holds, 50.0f, s * SECOND);
        if (s >= 30)
            NoteThreat(memo, 8, facts, holds, 50.0f, s * SECOND);
        EndLook(memo, true, s * SECOND, none);
    }
    Check(LongestStayMs(memo, 60 * SECOND) == 60 * SECOND, "stay: the longest of two, one unbroken stay");
    Check(ThreatInPicture(memo, 60 * SECOND), "stay: in the picture");
    Check(!LongestStayMs(memo, 60 * SECOND + THREAT_HOLD_MS) && !ThreatInPicture(memo, 60 * SECOND + THREAT_HOLD_MS),
          "stay: an old picture says nothing");
    BeginLook(memo, 63 * SECOND, none);
    EndLook(memo, true, 63 * SECOND, none);
    Check(!LongestStayMs(memo, 63 * SECOND) && !ThreatInPicture(memo, 63 * SECOND), "stay: gone");
}

void TestRetreat()
{
    constexpr float SIGHT = 100.0f;
    CoverPoint const bot{0, 0, 0};
    Cover one;
    one.count = 1;
    one.reachYards = 40.0f;
    one.each[0] = {60, 0, 0};
    Check(JudgeRetreat(Cover(), bot, {200, 0, 0}, SIGHT) == Retreat::Far, "retreat: no threat, any place");
    Check(JudgeRetreat(one, bot, {60, 39, 0}, SIGHT) == Retreat::None, "retreat: no place in the reach");
    Check(JudgeRetreat(one, bot, {220, 0, 0}, SIGHT) == Retreat::Past, "retreat: behind the threat");
    Check(JudgeRetreat(one, bot, {-30, 0, 0}, SIGHT) == Retreat::Near, "retreat: away, but still seen");
    Check(JudgeRetreat(one, bot, {-160, 0, 0}, SIGHT) == Retreat::Far, "retreat: away");
    Check(JudgeRetreat(one, bot, {0, 160, 0}, SIGHT) == Retreat::Far, "retreat: to the side");
    one.each[0] = {20, 0, 0};
    Check(JudgeRetreat(one, bot, {-160, 0, 0}, SIGHT) == Retreat::Far, "retreat: out of a reach it stands in");
    Check(JudgeRetreat(one, bot, {160, 0, 0}, SIGHT) == Retreat::Past, "retreat: not deeper into it");
    one.count = 2;
    one.each[1] = {-80, 0, 0};
    Check(JudgeRetreat(one, bot, {-160, 0, 0}, SIGHT) == Retreat::Past, "retreat: another one stands there");
    Check(JudgeRetreat(one, bot, {0, 160, 0}, SIGHT) == Retreat::Far, "retreat: out between two");
    Check(Retreat::None < Retreat::Past && Retreat::Past < Retreat::Near && Retreat::Near < Retreat::Far,
          "retreat: the better, the higher");
}
}  // namespace

int main()
{
    TestRule();
    TestGate();
    TestWish();
    TestSides();
    TestAgreement();
    TestHold();
    TestNearBy();
    TestJoins();
    TestBetweenPictures();
    TestAmount();
    TestAwareness();
    TestSteering();
    TestPlaceWhy();
    TestPlaceBound();
    TestStay();
    TestRetreat();
    std::printf("pvp-threat: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
