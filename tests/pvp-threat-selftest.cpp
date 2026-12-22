/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of who is a threat to a bot in the open world (src/Ai/World/Pvp/PvpThreatRules.h, WP66): every row
// of the rule, the sides around a far and a near foe, that nobody the bot would start on is a threat, the hold and each
// end, what is answered between two pictures, and the row's amount. Then how the rules of awareness and steering read a
// player's reach: not at all with the switch off, and with it on as a creature's but for the four differences (busy,
// height, never taken, it moves on). Build (module
// root):
//   clang++ -std=c++20 -Wall -Wextra -I src/Ai/World/Pvp -I src/Ai/Awareness -I src/Ai/Steering -I src/Ai/Base/Table
//       -I src/Ai/World/Rpg -I src/Bot -I src/Bot/Engine/Table -I src/Mgr/Travel tests/pvp-threat-selftest.cpp
#define AWARENESS_PLAYERS_REACH_TEST

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "AwarenessRules.h"
#include "PvpFlagRules.h"
#include "PvpThreatRules.h"
#include "SteeringRules.h"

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
    { return BalanceJoinShift(BalanceAgainst(players, foe, VALUES), VALUES); };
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
                                bot.balance = BalanceAgainst(players, 1, VALUES);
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
            notes.push_back(NoteThreat(memo, guid, what.first, what.second, 20.0f, nowMs));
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

    // Off: a picture with a reach answers as one without
    Rules::playersReach = false;
    Check(!Rules::HasReach(player) && Rules::HasReach(creature), "awareness off: only a creature has a reach");
    Check(!Rules::Covers(player, 0.0f, 0.0f, 0.0f) && !Rules::CountsForPoint(player),
          "awareness off: it covers nothing");
    for (float x : {0.0f, 25.0f, 60.0f})
        Check(Rules::JudgePoint(Of({player, creature}), x, 0.0f) == Rules::JudgePoint(Of({plain, creature}), x, 0.0f) &&
                  Rules::JudgePoint(Of({player}), x, 0.0f) == Rules::JudgePoint(Of({plain}), x, 0.0f),
              "awareness off: the point's answer is unchanged");
    Check(Rules::CountScene(Of({player}), 0).nearby == Rules::CountScene(Of({plain}), 0).nearby,
          "awareness off: the scene's count is unchanged");
    Check(Rules::ApproachClause(player, approach, true) == Rules::JoinClause::None, "awareness off: it joins nothing");

    Rules::playersReach = true;
    Check(Rules::Covers(player, 0.0f, 0.0f, 0.0f) && !Rules::Covers(plain, 0.0f, 0.0f, 0.0f),
          "awareness on: a threat covers, another player does not");
    Rules::PointAnswer const near = Rules::JudgePoint(Of({player}), 0.0f, 0.0f);
    Check(!near.clear && near.reaching == 1 && near.players == 1 && near.nearest == 2,
          "awareness on: a point in its reach is not clear");
    Check(Rules::JudgePoint(Of({player}), -20.0f, 0.0f).clear, "awareness on: a point outside it is");
    Rules::PointAnswer const both = Rules::JudgePoint(Of({player, creature}), 0.0f, 0.0f);
    Check(both.reaching == 2 && both.players == 1, "awareness on: a creature is no player");
    Check(Rules::CountScene(Of({player}), 0).nearby == 1, "awareness on: the scene counts it");

    // Busy: a player that fights something is as dangerous as before
    Rules::Seen fighting = player;
    fighting.busy = Rules::Busy::Fighting;
    fighting.fightsGuid = 99;
    Check(!Rules::JudgePoint(Of({fighting}), 0.0f, 0.0f).clear, "awareness on: a busy player counts");
    Rules::Seen dead = player;
    dead.busy = Rules::Busy::Dead;
    Check(Rules::JudgePoint(Of({dead}), 0.0f, 0.0f).clear, "awareness on: a dead one does not");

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
              "awareness on: a player's band");
        Check(!Rules::JudgePoint(Of({highCreature}), 0.0f, 0.0f).clear, "awareness on: a creature at any height");
    }

    // Never taken: the ghost does not rise beside it, however weak
    Rules::PointAnswer weak;
    weak.inView = true;
    weak.reaching = 1;
    Check(Rules::TakeableAtRise(weak, Rules::WORTH_START), "awareness on: a weak creature is taken at the rise");
    weak.players = 1;
    Check(!Rules::TakeableAtRise(weak, Rules::WORTH_START), "awareness on: a player never");

    // The join stays the creatures' own question
    Check(Rules::ApproachClause(player, approach, true) == Rules::JoinClause::None &&
              Rules::ApproachClause(creature, approach, true) != Rules::JoinClause::None,
          "awareness on: only a creature joins on the approach");
    Rules::playersReach = false;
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
    Check(!kept(unit), "steering: none without a reach, as every player has it today");

    Steer::Met met;
    met.judged = Steer::Judged::Take;
    Check(Steer::Takeable(met) && !Steer::Moves(met), "steering: a creature that stays put, and may be taken");
    met.unit.player = true;
    Check(!Steer::Takeable(met) && Steer::Moves(met), "steering: a player is never taken and moves on");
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
    TestBetweenPictures();
    TestAmount();
    TestAwareness();
    TestSteering();
    std::printf("pvp-threat: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
