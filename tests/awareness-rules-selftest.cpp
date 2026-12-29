/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the bot's picture of the units around it (src/Ai/Awareness/AwarenessRules.h, awareness AW2): its
// types for both sides, the distance against the disc of a unit's estimate, the age rule and why an enemy is in a
// fight. Generated cases use a fixed seed, printed with every failure.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/Awareness /I src/Ai/World/Rpg /I src/Bot /I src/Mgr/Travel
//   tests/awareness-rules-selftest.cpp

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <queue>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

// The flight's wrong rules (PLAN AS11a), switched on by TestAs11aMutants
#define AWARENESS_FLIGHT_MUTANTS
#include "AwarenessRules.h"
#include "CooldownRules.h"
#include "DangerFold.h"
#include "DangerRules.h"
#include "DeathEdgeRules.h"
#include "DeathRowRules.h"
#include "FightLinkRules.h"
#include "FlightGateRules.h"
#include "GearLevelRules.h"
#include "HoldRules.h"
#include "RouteRules.h"
#include "SpecTable.h"
#include "UpkeepRules.h"

namespace
{
using namespace AwarenessRules;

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

constexpr std::uint32_t SEED = 20261124;

// A small fixed-seed generator (xorshift32): the same cases on every run and every compiler
struct Generator
{
    std::uint32_t state = SEED;

    std::uint32_t Next()
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    }

    float Range(float low, float high) { return low + (high - low) * static_cast<float>(Next() % 10001) / 10000.0f; }
};

// Every value of an enum below its Count has a word of its own, so a new value without a word fails
template <typename Enum>
bool AllWordsDistinct()
{
    constexpr int count = static_cast<int>(Enum::Count);
    for (int i = 0; i < count; ++i)
    {
        char const* word = Word(static_cast<Enum>(i));
        if (!word || !std::strcmp(word, "?"))
            return false;
        for (int j = 0; j < i; ++j)
            if (!std::strcmp(word, Word(static_cast<Enum>(j))))
                return false;
    }
    return !std::strcmp(Word(Enum::Count), "?");
}

template <typename Enum, typename Field>
bool AllStored(Field Seen::* field)
{
    for (int i = 0; i < static_cast<int>(Enum::Count); ++i)
    {
        Seen unit;
        unit.*field = static_cast<Enum>(i);
        if (unit.*field != static_cast<Enum>(i))
            return false;
    }
    return true;
}

Seen At(float x, float y, float radius = 0.0f, float reach = 0.0f)
{
    Seen unit;
    unit.x = x;
    unit.y = y;
    unit.estimateRadius = radius;
    unit.reachYards = reach;
    return unit;
}

// Case 1 and 2: every side, kind, rank, unit type, busy state and way of being known is stored and has its word
void TestValues()
{
    Check(AllWordsDistinct<Side>() && AllStored<Side>(&Seen::side), "values: every side stored, its own word");
    Check(AllWordsDistinct<Kind>() && AllStored<Kind>(&Seen::kind), "values: every kind stored, its own word");
    Check(AllWordsDistinct<Rank>() && AllStored<Rank>(&Seen::rank), "values: every rank stored, its own word");
    Check(AllWordsDistinct<UnitType>() && AllStored<UnitType>(&Seen::type), "values: every unit type stored");
    Check(AllWordsDistinct<Busy>() && AllStored<Busy>(&Seen::busy), "values: every busy state stored, its word");
    Check(AllWordsDistinct<Known>() && AllStored<Known>(&Seen::known), "values: every way of knowing stored");
    Check(AllWordsDistinct<Motion>() && AllStored<Motion>(&Seen::motion), "values: every kind of movement stored");
    Check(AllWordsDistinct<Role>(), "values: every role has its own word");
    Check(AllWordsDistinct<Reason>(), "values: every reason has its own word");

    // This plan's fill: seen now, 0 s ago, at an exact place (AW.4); a fresh entry starts so
    Seen unit;
    Check(unit.known == Known::Seen && unit.ageSeconds == 0.0f && unit.estimateRadius == 0.0f,
          "values: an entry starts seen, 0 s, radius 0");
    Check(unit.fightsGuid == 0 && unit.fightsIndex == NOT_IN_PICTURE && !Fights(unit),
          "values: an entry starts fighting nobody");

    // Only a fighting unit carries a link: a link on any other busy state is not a fight
    for (int i = 0; i < static_cast<int>(Busy::Count); ++i)
    {
        unit.busy = static_cast<Busy>(i);
        unit.fightsGuid = 7;
        unit.fightsIndex = 0;
        Check(Fights(unit) == (unit.busy == Busy::Fighting), "values: only Fighting carries a link");
    }
    unit.busy = Busy::Fighting;
    unit.fightsGuid = 0;
    unit.fightsIndex = NOT_IN_PICTURE;
    Check(!Fights(unit), "values: a fighting unit without a link fights nobody we know");
}

// Case 7: the distance is measured against the disc of the estimate
void TestDisc()
{
    Seen point = At(0.0f, 0.0f);
    Seen disc = At(0.0f, 0.0f, 4.0f);
    Check(DistanceToDisc(point, 10.0f, 0.0f) == 10.0f, "disc: radius 0 is the point distance");
    Check(DistanceToDisc(disc, 10.0f, 0.0f) == 6.0f, "disc: distance minus the radius");
    Check(DistanceToDisc(disc, 3.0f, 0.0f) == 0.0f, "disc: 0 inside the disc");
    Check(DistanceToDisc(disc, 0.0f, 0.0f) == 0.0f, "disc: 0 at the centre, never negative");

    // Reach 10, margin 2: covered at exactly 12 from the disc, not just beyond
    Seen creature = At(0.0f, 0.0f, 0.0f, 10.0f);
    Check(Covers(creature, 12.0f, 0.0f, 2.0f), "disc: covered at reach + margin exactly");
    Check(!Covers(creature, 12.01f, 0.0f, 2.0f), "disc: not covered just beyond reach + margin");
    creature.estimateRadius = 5.0f;
    Check(Covers(creature, 17.0f, 0.0f, 2.0f) && !Covers(creature, 17.01f, 0.0f, 2.0f),
          "disc: a remembered creature (radius 5) covers 5 yd farther");
    Seen player = At(0.0f, 0.0f);
    Check(!Covers(player, 0.0f, 0.0f, 2.0f), "disc: a unit without reach (a player) covers nothing");

    Seen a = At(0.0f, 0.0f, 2.0f);
    Seen b = At(10.0f, 0.0f, 3.0f);
    Check(Within(a, b, 5.0f) && !Within(a, b, 4.99f), "disc: within measures between the two discs");
    Check(Within(a, a, 0.0f), "disc: a unit stands within 0 of itself");

    // Nearer measures against the disc too: a wide estimate centred farther off is the nearer unit
    Seen const wide = At(20.0f, 0.0f, 15.0f);
    Seen const exact = At(10.0f, 0.0f);
    Check(Nearer(wide, exact, 0.0f, 0.0f) && !Nearer(exact, wide, 0.0f, 0.0f),
          "disc: nearer is the smaller distance to the disc (5 yd of a wide estimate before 10 yd exact)");

    // Generated (10f and the §3.4 invariant): a larger radius never turns covers or within from true to false, and
    // the distance only shrinks
    Generator generator;
    int broken = 0;
    for (int i = 0; i < 2000; ++i)
    {
        Seen unit = At(generator.Range(-60.0f, 60.0f), generator.Range(-60.0f, 60.0f), generator.Range(0.0f, 20.0f),
                       generator.Range(0.0f, 30.0f));
        Seen other = At(generator.Range(-60.0f, 60.0f), generator.Range(-60.0f, 60.0f), generator.Range(0.0f, 20.0f));
        float px = generator.Range(-60.0f, 60.0f);
        float py = generator.Range(-60.0f, 60.0f);
        float margin = generator.Range(0.0f, 5.0f);
        float radius = generator.Range(0.0f, 30.0f);
        Seen wider = unit;
        wider.estimateRadius += generator.Range(0.0f, 20.0f);
        float distance = DistanceToDisc(unit, px, py);
        bool ok = distance >= 0.0f && DistanceToDisc(wider, px, py) <= distance;
        ok = ok && (!Covers(unit, px, py, margin) || Covers(wider, px, py, margin));
        ok = ok && (!Within(unit, other, radius) || Within(wider, other, radius));
        ok = ok && Within(unit, other, radius) == Within(other, unit, radius);
        if (!ok)
            ++broken;
    }
    if (broken)
        std::printf("disc: %d broken cases (seed %u)\n", broken, SEED);
    Check(!broken, "disc: 2000 generated cases, a wider estimate never moves a unit away");
}

// Case 8: the age rule on both sides of each limit
void TestAge()
{
    Check(IsFresh(FRESH_IN_FIGHT_MS - 1, true) && IsFresh(FRESH_IN_FIGHT_MS, true) &&
              !IsFresh(FRESH_IN_FIGHT_MS + 1, true),
          "age: in a fight fresh up to its limit, stale beyond");
    Check(IsFresh(FRESH_OUTSIDE_MS - 1, false) && IsFresh(FRESH_OUTSIDE_MS, false) &&
              !IsFresh(FRESH_OUTSIDE_MS + 1, false),
          "age: outside a fight fresh up to its limit, stale beyond");
    Check(!IsFresh(1500, true) && IsFresh(1500, false), "age: 1.5 s is stale in a fight and fresh outside");
    Check(IsFresh(0, true) && IsFresh(0, false), "age: a picture just built is fresh");
    // ReasonOf's bound on the stored picture
    Check(PictureTellsEntry(true, FRESH_OUTSIDE_MS) && !PictureTellsEntry(true, FRESH_OUTSIDE_MS + 1),
          "age: the stored picture explains an entry up to the bound outside a fight");
    Check(!PictureTellsEntry(false, 0), "age: a picture never built explains no entry");
    // OnDeath's bound on the last fight's enemies, from the fight's close
    Check(DeathReadsFight(true, DEATH_FIGHT_MS * 10), "age: an open fight's enemies count at a death");
    Check(DeathReadsFight(false, 0) && DeathReadsFight(false, DEATH_FIGHT_MS),
          "age: a fight just closed counts at a death, up to the bound");
    Check(!DeathReadsFight(false, DEATH_FIGHT_MS + 1), "age: a fight closed longer ago does not count at a death");
}

EntryFacts InLast(Busy busy)
{
    EntryFacts facts;
    facts.inLastPicture = true;
    facts.lastBusy = busy;
    return facts;
}

// Case 9: every reason an enemy is in a fight, and the precedence between them
void TestReasons()
{
    EntryFacts facts = InLast(Busy::Idle);
    Check(WhyInFight(facts) == Reason::Other, "reason: in the last picture, idle, nothing known: other");

    facts.chosen = true;
    Check(WhyInFight(facts) == Reason::Target, "reason: the bot chose it: target");
    facts = InLast(Busy::Idle);
    facts.struckFirst = true;
    Check(WhyInFight(facts) == Reason::Attacker, "reason: it struck first: attacker");
    facts = InLast(Busy::Idle);
    facts.called = true;
    Check(WhyInFight(facts) == Reason::Call, "reason: a fleeing enemy called it: call");
    facts = InLast(Busy::Idle);
    facts.assisted = true;
    Check(WhyInFight(facts) == Reason::Assist, "reason: it stood by an enemy that entered: assist");
    facts = InLast(Busy::Idle);
    facts.reached = true;
    Check(WhyInFight(facts) == Reason::Reach, "reason: the fight came into its reach: reach");
    facts = InLast(Busy::OnPath);
    Check(WhyInFight(facts) == Reason::Path, "reason: it was moving on a path: path");
    facts = EntryFacts();
    Check(WhyInFight(facts) == Reason::New, "reason: not in the last picture: new");

    // Precedence: target > attacker > call > assist > reach > path > new > other
    facts = InLast(Busy::Idle);
    facts.chosen = true;
    facts.struckFirst = true;
    Check(WhyInFight(facts) == Reason::Target, "reason: target before attacker");
    facts = InLast(Busy::Idle);
    facts.struckFirst = true;
    facts.called = true;
    Check(WhyInFight(facts) == Reason::Attacker, "reason: attacker before call");
    facts = InLast(Busy::Idle);
    facts.called = true;
    facts.assisted = true;
    Check(WhyInFight(facts) == Reason::Call, "reason: call before assist");
    facts = InLast(Busy::Idle);
    facts.assisted = true;
    facts.reached = true;
    Check(WhyInFight(facts) == Reason::Assist, "reason: assist before reach");
    facts = InLast(Busy::OnPath);
    facts.reached = true;
    Check(WhyInFight(facts) == Reason::Reach, "reason: reach before path");
    facts = EntryFacts();
    facts.reached = true;
    Check(WhyInFight(facts) == Reason::Reach, "reason: reach before new");
    facts = EntryFacts();
    facts.lastBusy = Busy::OnPath;
    Check(WhyInFight(facts) == Reason::New, "reason: a path needs the last picture, else new");

    // Generated: every combination of the facts gives the first reason of the precedence that holds
    int broken = 0;
    for (int mask = 0; mask < 128; ++mask)
    {
        facts = EntryFacts();
        facts.chosen = mask & 1;
        facts.struckFirst = mask & 2;
        facts.called = mask & 4;
        facts.assisted = mask & 8;
        facts.reached = mask & 16;
        facts.inLastPicture = mask & 32;
        facts.lastBusy = (mask & 64) ? Busy::OnPath : Busy::Idle;
        Reason expected = facts.chosen                     ? Reason::Target
                          : facts.struckFirst              ? Reason::Attacker
                          : facts.called                   ? Reason::Call
                          : facts.assisted                 ? Reason::Assist
                          : facts.reached                  ? Reason::Reach
                          : !facts.inLastPicture           ? Reason::New
                          : facts.lastBusy == Busy::OnPath ? Reason::Path
                                                           : Reason::Other;
        if (WhyInFight(facts) != expected)
            ++broken;
    }
    Check(!broken, "reason: all 128 combinations follow the precedence");
    Check(!std::strcmp(Word(Reason::Target), "target") && !std::strcmp(Word(Reason::New), "new") &&
              !std::strcmp(Word(Reason::Other), "other"),
          "reason: the row words are the plan's");
}

// The bot of the pictures below
constexpr std::uint64_t BOT = 1;

// A unit of this guid and side, fighting the unit of the guid `fights`, or idle for 0
Seen Unit(std::uint64_t guid, Side side, std::uint64_t fights = 0)
{
    Seen unit;
    unit.guid = guid;
    unit.side = side;
    unit.kind = side == Side::Ally ? Kind::Player : Kind::None;
    unit.busy = fights ? Busy::Fighting : Busy::Idle;
    unit.fightsGuid = fights;
    return unit;
}

Seen WithBusy(Seen unit, Busy busy)
{
    unit.busy = busy;
    return unit;
}

// The fill as AW3 runs it: every unit offered, then the links set once
Picture Rebuild(Self const& self, std::vector<Seen> const& units)
{
    Picture picture;
    picture.self = self;
    for (Seen const& unit : units)
        Admit(picture, unit);
    LinkUp(picture);
    return picture;
}

Picture Build(std::vector<Seen> const& units, std::uint64_t botFights = 0)
{
    Self self;
    self.guid = BOT;
    self.fightsGuid = botFights;
    return Rebuild(self, units);
}

std::vector<Seen> UnitsOf(Picture const& picture)
{
    return std::vector<Seen>(picture.units.begin(), picture.units.begin() + picture.count);
}

// A list as a sorted set of guids; 0 for an entry that names no unit
std::vector<std::uint64_t> Guids(Picture const& picture, UnitList const& list)
{
    std::vector<std::uint64_t> guids;
    for (int i = 0; i < list.size; ++i)
    {
        int const ref = list.refs[i];
        if (ref == THE_BOT)
            guids.push_back(picture.self.guid);
        else
            guids.push_back(ref >= 0 && ref < picture.count ? picture.units[ref].guid : 0);
    }
    std::sort(guids.begin(), guids.end());
    return guids;
}

// The lists around the unit of this guid are exactly these guids
bool SidesAre(Picture const& picture, std::uint64_t centre, std::vector<std::uint64_t> beside,
              std::vector<std::uint64_t> against)
{
    std::sort(beside.begin(), beside.end());
    std::sort(against.begin(), against.end());
    Sides sides = SidesAround(picture, SlotOf(picture, centre));
    return Guids(picture, sides.beside) == beside && Guids(picture, sides.against) == against;
}

// No unit's lists name the unit of this guid
bool InNoList(Picture const& picture, std::uint64_t guid)
{
    for (int ref = THE_BOT; ref < picture.count; ++ref)
    {
        if (ref == NOT_IN_PICTURE)
            continue;
        Sides sides = SidesAround(picture, static_cast<std::int16_t>(ref));
        std::vector<std::uint64_t> listed = Guids(picture, sides.beside);
        std::vector<std::uint64_t> against = Guids(picture, sides.against);
        listed.insert(listed.end(), against.begin(), against.end());
        if (std::find(listed.begin(), listed.end(), guid) != listed.end())
            return false;
    }
    return true;
}

// The unit of this guid reads the same lists, as guids, in both pictures
bool SameSides(Picture const& a, Picture const& b, std::uint64_t guid)
{
    Sides sa = SidesAround(a, SlotOf(a, guid));
    Sides sb = SidesAround(b, SlotOf(b, guid));
    return Guids(a, sa.beside) == Guids(b, sb.beside) && Guids(a, sa.against) == Guids(b, sb.against);
}

template <typename Item>
void Shuffle(std::vector<Item>& items, Generator& generator)
{
    for (std::size_t i = items.size(); i > 1; --i)
        std::swap(items[i - 1], items[generator.Next() % i]);
}

// VW1: whom a unit fights. The old rule was the victim alone
void TestFightLink()
{
    using FightLinkRules::FightsWhom;
    using FightLinkRules::LinkFacts;
    constexpr std::uint64_t FOE = 31;
    constexpr std::uint64_t OTHER = 32;
    // A player in combat; every case changes what it is about
    auto const player = [](std::uint64_t victim, std::uint64_t castsAt, std::uint64_t selected, bool reference)
    { return LinkFacts{true, true, victim, castsAt, selected, true, reference}; };

    Check(FightsWhom(player(0, 0, FOE, true)) == FOE,
          "link: a caster between two casts, in PvP combat with its target");
    LinkFacts first = player(0, FOE, 0, false);
    first.inCombat = false;
    Check(FightsWhom(first) == FOE, "link: a caster in its first cast, not in combat yet and nobody selected");
    Check(FightsWhom(player(OTHER, FOE, 0, false)) == FOE, "link: the cast goes before a stale victim");
    Check(FightsWhom(player(OTHER, 0, FOE, true)) == FOE, "link: the selection goes before a stale victim");
    Check(FightsWhom(player(0, FOE, OTHER, true)) == FOE, "link: the cast goes before the selection");
    Check(FightsWhom(player(0, 0, FOE, false)) == 0, "link: a bystander who only selects");
    // An enemy who swings or casts at a creature with the bot selected: the cast at a creature is no castsAt
    Check(FightsWhom(player(OTHER, 0, FOE, false)) == OTHER, "link: busy with a creature, the bot selected");
    LinkFacts calm = player(0, 0, FOE, true);
    calm.inCombat = false;
    Check(FightsWhom(calm) == 0, "link: out of combat a selection is none");
    LinkFacts healer = player(OTHER, 0, FOE, true);
    healer.selectedIsFoe = false;
    Check(FightsWhom(healer) == OTHER, "link: a friend selected leaves the victim");
    healer.victim = 0;
    Check(FightsWhom(healer) == 0, "link: a healer who only heals is not linked");

    // A pet and a creature go by their victim on every input
    bool same = true;
    for (std::uint32_t bits = 0; bits < 64; ++bits)
    {
        LinkFacts const facts{false,
                              (bits & 1) != 0,
                              (bits & 2) ? OTHER : 0,
                              (bits & 4) ? FOE : 0,
                              (bits & 8) ? FOE : 0,
                              (bits & 16) != 0,
                              (bits & 32) != 0};
        same = same && FightsWhom(facts) == facts.victim;
    }
    Check(same, "link: a creature and a pet as before");

    // World PvP's question keeps its meaning: the victim or the selection, whichever
    using FightLinkRules::Threatens;
    Check(Threatens(true, OTHER, BOT, 0), "threatens: swings at the bot while selecting another");
    Check(Threatens(false, BOT, BOT, 0) && Threatens(false, 77, BOT, 77), "threatens: the bot or its pet selected");
    bool meaning = true;
    for (bool const strikes : {false, true})
        for (std::uint64_t const selected : {std::uint64_t{0}, std::uint64_t{BOT}, std::uint64_t{77}, OTHER})
            for (std::uint64_t const pet : {std::uint64_t{0}, std::uint64_t{77}})
                meaning = meaning && Threatens(strikes, selected, BOT, pet) ==
                                         (strikes || selected == BOT || (pet == 77 && selected == 77));
    Check(meaning, "threatens: the old rule on every input");
    Check(!Threatens(false, OTHER, BOT, 77) && !Threatens(false, 0, BOT, 0),
          "threatens: no pet is not selected by none");

    // Two casters without a victim close one fight for whoever of the two is asked, and a third beside them joins it
    std::uint64_t const mage = FightsWhom(player(0, 0, BOT, true));
    std::uint64_t const own = FightsWhom(player(0, 0, 21, true));
    Picture picture = Build({Unit(21, Side::Enemy, mage), Unit(11, Side::Ally, FightsWhom(player(0, 21, 0, false))),
                             Unit(22, Side::Enemy, FightsWhom(player(0, 0, BOT, false)))},
                            own);
    Check(SidesAre(picture, BOT, {11}, {21}) && SidesAre(picture, 21, {}, {11, BOT}) && InNoList(picture, 22),
          "link: a fight of casters has both its sides");
}

// Case 2, the lists: only a fighting unit's link is a fight, and a dead unit is in no list
void TestBusyInLists()
{
    // The bot and E1 fight each other; a dead E2 and units of every other state still name the bot, and A1 still
    // fights the dead E2
    Picture picture =
        Build({Unit(21, Side::Enemy, BOT), WithBusy(Unit(22, Side::Enemy, BOT), Busy::Dead), Unit(11, Side::Ally, 22),
               WithBusy(Unit(23, Side::Enemy, BOT), Busy::Idle), WithBusy(Unit(24, Side::Enemy, BOT), Busy::OnPath),
               WithBusy(Unit(25, Side::Enemy, BOT), Busy::Evading)},
              21);
    Check(SidesAre(picture, BOT, {}, {21}), "busy: only a fighting unit is against the bot");
    Check(SidesAre(picture, 22, {}, {}) && InNoList(picture, 22),
          "busy: a dead unit is in no list, also when a living unit's link names it");
    Check(SidesAre(picture, 11, {}, {}), "busy: a link to a dead unit is no fight");
    Check(InNoList(picture, 23) && InNoList(picture, 24) && InNoList(picture, 25),
          "busy: idle, on a path, evading: a stale link puts nobody in a list");
}

// Case 3: two fights at once, asked from the bot, from allies and from enemies
void TestTwoFights()
{
    // Fight 1: B fights E1, A1 fights E1, E1 fights B, E2 fights A1. Fight 2: A2 and E3 fight each other. Apart: an
    // idle A3, an idle E4, a dead E5 still naming B, E6 fighting a unit outside the picture
    Picture picture =
        Build({Unit(11, Side::Ally, 21), Unit(12, Side::Ally, 23), Unit(13, Side::Ally), Unit(21, Side::Enemy, BOT),
               Unit(22, Side::Enemy, 11), Unit(23, Side::Enemy, 12), Unit(24, Side::Enemy),
               WithBusy(Unit(25, Side::Enemy, BOT), Busy::Dead), Unit(26, Side::Enemy, 999)},
              21);
    Check(SidesAre(picture, BOT, {11}, {21, 22}), "two fights: the bot: beside A1, against E1 E2");
    Check(SidesAre(picture, 11, {BOT}, {21, 22}), "two fights: ally A1: beside the bot, against E1 E2");
    Check(SidesAre(picture, 21, {22}, {BOT, 11}), "two fights: E1: beside E2, against the bot and A1");
    Check(SidesAre(picture, 22, {21}, {BOT, 11}), "two fights: E2: beside E1, against the bot and A1");
    Check(SidesAre(picture, 12, {}, {23}), "two fights: ally A2: against E3 only");
    Check(SidesAre(picture, 23, {}, {12}), "two fights: E3: against A2 only");
    bool apart = true;
    for (std::uint64_t guid : {13, 24, 25, 26})
        apart = apart && SidesAre(picture, guid, {}, {}) && InNoList(picture, guid);
    Check(apart, "two fights: idle, dead and outside-fighting units have no fight and are in no list");
}

// Case 5: players of both factions with helpers, no creature; a helper on another enemy; a ring of three
void TestPlayers()
{
    auto player = [](std::uint64_t guid, Side side, std::uint64_t fights)
    {
        Seen unit = Unit(guid, side, fights);
        unit.type = UnitType::Player;
        unit.playerClass = 1;
        unit.canAttackNow = side == Side::Enemy;
        return unit;
    };
    // The bot P1 and P2, P3 fight Q1; Q1 and Q2 fight P1
    Picture picture = Build({player(12, Side::Ally, 21), player(13, Side::Ally, 21), player(21, Side::Enemy, BOT),
                             player(22, Side::Enemy, BOT)},
                            21);
    bool noCreature = true;
    for (Seen const& unit : UnitsOf(picture))
        noCreature = noCreature && unit.type == UnitType::Player;
    Check(noCreature && SidesAre(picture, BOT, {12, 13}, {21, 22}) && SidesAre(picture, 12, {BOT, 13}, {21, 22}) &&
              SidesAre(picture, 13, {BOT, 12}, {21, 22}),
          "players: P1, P2, P3 read the same two sides");
    Check(SidesAre(picture, 21, {22}, {BOT, 12, 13}) && SidesAre(picture, 22, {21}, {BOT, 12, 13}),
          "players: Q1 and Q2 (whom nobody fights) read the same two sides, swapped");

    // B fights E1, E1 and E2 fight B, ally A fights E2; a stranger S fights E9 apart
    picture = Build({Unit(21, Side::Enemy, BOT), Unit(22, Side::Enemy, BOT), Unit(11, Side::Ally, 22),
                     Unit(31, Side::Neither, 29), Unit(29, Side::Enemy)},
                    21);
    Check(SidesAre(picture, BOT, {11}, {21, 22}),
          "players: an ally fighting another of the bot's enemies is beside it");
    Check(SidesAre(picture, 11, {BOT}, {21, 22}), "players: the helper reads the bot beside it");
    Check(SidesAre(picture, 31, {}, {29}) && SidesAre(picture, 29, {}, {31}),
          "players: a stranger with no link into the bot's fight is in its own fight");

    // A ring of three: P fights C, C fights Q, Q fights P
    picture = Build({Unit(11, Side::Ally, 21), Unit(21, Side::Enemy, 12), Unit(12, Side::Ally, 11)});
    Check(SidesAre(picture, 11, {}, {21, 12}) && SidesAre(picture, 21, {}, {11, 12}) &&
              SidesAre(picture, 12, {}, {11, 21}) && SidesAre(picture, BOT, {}, {}),
          "players: in a ring of three each reads the other two as against, nobody beside");
}

// Case 10(d): rings of every length end, and so do the links that count nowhere
void TestRings()
{
    int broken = 0;
    for (int length = 2; length <= static_cast<int>(PICTURE_SIZE) + 1; ++length)
    {
        // Position 0 is the bot, position p the unit of guid 100 + p; each fights the next, the last the bot
        auto guidAt = [](int p) { return p ? static_cast<std::uint64_t>(100 + p) : BOT; };
        std::vector<Seen> units;
        for (int p = 1; p < length; ++p)
            units.push_back(Unit(guidAt(p), p % 2 ? Side::Enemy : Side::Ally, guidAt((p + 1) % length)));
        Picture picture = Build(units, guidAt(1));
        for (int c = 0; c < length; ++c)
        {
            std::vector<std::uint64_t> beside;
            std::vector<std::uint64_t> against;
            for (int p = 0; p < length; ++p)
            {
                if (p == c)
                    continue;
                int const d = std::abs(p - c);
                (std::min(d, length - d) % 2 ? against : beside).push_back(guidAt(p));
            }
            if (!SidesAre(picture, guidAt(c), beside, against))
                ++broken;
        }
    }
    if (broken)
        std::printf("rings: %d centres read wrong\n", broken);
    Check(!broken, "rings: every length from 2 to 33 ends, each unit by its fewest links");

    // A self link, a link to a dead unit, outside the picture, at the count and below the markers; the bot fights
    // itself
    Picture picture =
        Build({Unit(11, Side::Ally, 11), Unit(12, Side::Ally, 21), WithBusy(Unit(21, Side::Enemy, 12), Busy::Dead),
               Unit(13, Side::Ally, 999), Unit(14, Side::Ally, 998), Unit(15, Side::Ally, 997)},
              BOT);
    picture.units[4].fightsIndex = picture.count;
    picture.units[5].fightsIndex = -7;
    bool none = true;
    for (std::uint64_t guid : std::array<std::uint64_t, 7>{BOT, 11, 12, 13, 14, 15, 21})
        none = none && SidesAre(picture, guid, {}, {});
    Sides past = SidesAround(picture, picture.count);
    Sides below = SidesAround(picture, -7);
    Check(none && !past.beside.size && !past.against.size && !below.beside.size && !below.against.size,
          "rings: links that count nowhere make no fight, and no unit is asked past the count");
}

// Case 10(b): an empty picture
void TestEmpty()
{
    Picture picture = Build({}, 21);
    Sides bot = SidesAround(picture, THE_BOT);
    Sides first = SidesAround(picture, 0);
    Check(!picture.count && !bot.beside.size && !bot.against.size && !first.beside.size && !first.against.size &&
              !picture.leftOut[0] && !picture.leftOut[1] && !picture.leftOut[2] &&
              picture.self.fightsIndex == NOT_IN_PICTURE,
          "empty: empty lists, nothing left out, the bot's link names nobody");
}

// The test's own reading of the links, not the rule's: node i < count is the array's unit i, node count the bot;
// `to` is -1 where a link counts nowhere
struct Graph
{
    int nodes = 0;
    std::array<int, PICTURE_SIZE + 1> to{};
    std::array<bool, PICTURE_SIZE + 1> member{};
    std::array<int, PICTURE_SIZE + 1> component{};
    std::array<bool, PICTURE_SIZE + 1> oddRing{};  // by component
};

int NodeOf(Picture const& picture, int ref)
{
    if (ref == THE_BOT)
        return picture.count;
    if (ref >= 0 && ref < picture.count && picture.units[ref].busy != Busy::Dead)
        return ref;
    return -1;
}

std::int16_t RefOfNode(Picture const& picture, int node)
{
    return node == picture.count ? THE_BOT : static_cast<std::int16_t>(node);
}

std::uint64_t Bit(int node) { return std::uint64_t(1) << node; }

// A list as bits by node; bit 63 for an entry that names no member
std::uint64_t MaskOf(Picture const& picture, UnitList const& list)
{
    std::uint64_t mask = 0;
    for (int i = 0; i < list.size; ++i)
    {
        int const node = NodeOf(picture, list.refs[i]);
        mask |= node < 0 ? Bit(63) : Bit(node);
    }
    return mask;
}

Graph GraphOf(Picture const& picture)
{
    Graph graph;
    int const bot = picture.count;
    graph.nodes = bot + 1;
    for (int u = 0; u < graph.nodes; ++u)
    {
        graph.member[u] = u == bot || picture.units[u].busy != Busy::Dead;
        bool const fighting = u == bot || picture.units[u].busy == Busy::Fighting;
        int const ref = u == bot ? picture.self.fightsIndex : picture.units[u].fightsIndex;
        int const target = graph.member[u] && fighting ? NodeOf(picture, ref) : -1;
        graph.to[u] = target == u ? -1 : target;
        graph.component[u] = u;
    }
    // Components: the lowest label spreads over the links until nothing changes
    for (bool changed = true; changed;)
    {
        changed = false;
        for (int u = 0; u < graph.nodes; ++u)
        {
            int const v = graph.to[u];
            if (v < 0)
                continue;
            int const low = std::min(graph.component[u], graph.component[v]);
            if (graph.component[u] != low || graph.component[v] != low)
            {
                graph.component[u] = low;
                graph.component[v] = low;
                changed = true;
            }
        }
    }
    // An odd ring: following the links from a member comes back to it after an odd number (3 or more) of links
    for (int u = 0; u < graph.nodes; ++u)
    {
        int at = u;
        for (int step = 1; step <= graph.nodes; ++step)
        {
            at = graph.to[at];
            if (at < 0)
                break;
            if (at == u)
            {
                if (step >= 3 && step % 2)
                    graph.oddRing[graph.component[u]] = true;
                break;
            }
        }
    }
    return graph;
}

// Counts of generated asks that broke a sentence of the rule (AW2-design.md section 1)
struct Broken
{
    int lists = 0;    // 1, 2, 4: members only, each once, not the centre, a dead unit or a non-member asked: empty
    int fight = 0;    // 3: the lists hold the centre's linked fight
    int alone = 0;    // 5: no link from or to the centre: empty lists
    int direct = 0;   // 6: whom it fights and who fights it are against it
    int closed = 0;   // 7
    int cross = 0;    // 9(a)
    int swap = 0;     // 9(b)
    int same = 0;     // 9(c)
    int order = 0;    // 10(a)
    int known = 0;    // 10(f)
    int removed = 0;  // 10(c)
    int ringAsks = 0;
    int splitAsks = 0;
};

void CheckCentre(Picture const& picture, Graph const& graph, int x, Broken& broken)
{
    Sides sides = SidesAround(picture, RefOfNode(picture, x));
    if (!graph.member[x])
    {
        if (sides.beside.size || sides.against.size)
            ++broken.lists;
        return;
    }
    std::uint64_t const beside = MaskOf(picture, sides.beside);
    std::uint64_t const against = MaskOf(picture, sides.against);
    if (((beside | against) & (Bit(63) | Bit(x))) || (beside & against) || std::popcount(beside) != sides.beside.size ||
        std::popcount(against) != sides.against.size)
        ++broken.lists;
    bool named = false;
    std::uint64_t component = 0;
    for (int u = 0; u < graph.nodes; ++u)
    {
        named = named || graph.to[u] == x;
        if (graph.member[u] && graph.component[u] == graph.component[x])
            component |= Bit(u);
    }
    if (graph.to[x] < 0 && !named)
    {
        if (beside | against)
            ++broken.alone;
        return;
    }
    std::uint64_t const fight = Bit(x) | beside | against;
    if (fight != component)
        ++broken.fight;
    if (graph.to[x] >= 0 && !(against & Bit(graph.to[x])))
        ++broken.direct;
    for (int u = 0; u < graph.nodes; ++u)
    {
        int const v = graph.to[u];
        if (v < 0)
            continue;
        if (v == x && !(against & Bit(u)))
            ++broken.direct;
        if (!(fight & Bit(u)) != !(fight & Bit(v)))
            ++broken.closed;
    }
    if (graph.oddRing[graph.component[x]])
    {
        ++broken.ringAsks;
        return;
    }
    ++broken.splitAsks;
    std::uint64_t const ours = Bit(x) | beside;
    for (int u = 0; u < graph.nodes; ++u)
    {
        int const v = graph.to[u];
        if (v < 0 || !(fight & Bit(u)))
            continue;
        bool const crosses = ((ours & Bit(u)) && (against & Bit(v))) || ((against & Bit(u)) && (ours & Bit(v)));
        if (!crosses)
            ++broken.cross;
    }
    if (graph.to[x] >= 0)
    {
        int const y = graph.to[x];
        Sides other = SidesAround(picture, RefOfNode(picture, y));
        if ((Bit(y) | MaskOf(picture, other.beside)) != against || MaskOf(picture, other.against) != ours)
            ++broken.swap;
    }
    for (int z = 0; z < graph.nodes; ++z)
    {
        if (!(beside & Bit(z)))
            continue;
        Sides other = SidesAround(picture, RefOfNode(picture, z));
        if ((Bit(z) | MaskOf(picture, other.beside)) != ours || MaskOf(picture, other.against) != against)
            ++broken.same;
    }
}

// Up to 32 units of every side, kind and state; most fight, and a link leads to another unit, the bot, itself,
// outside the picture or nowhere. A third of the pictures holds an odd ring of 3 or 5 built on purpose, with a
// unit hanging on it
Picture RandomPicture(Generator& generator)
{
    int const n = static_cast<int>(generator.Next() % (PICTURE_SIZE + 1));
    std::uint32_t const units32 = static_cast<std::uint32_t>(n);
    auto randomLink = [&generator, units32](std::uint64_t own) -> std::uint64_t
    {
        std::uint32_t const roll = generator.Next() % 20;
        if (roll < 12 && units32)
            return 100 + generator.Next() % units32;
        if (roll < 15)
            return BOT;
        if (roll < 16)
            return own;
        if (roll < 18)
            return 900 + roll;
        return 0;
    };
    std::vector<Seen> units;
    for (int i = 0; i < n; ++i)
    {
        Seen unit = Unit(static_cast<std::uint64_t>(100 + i), static_cast<Side>(generator.Next() % 3));
        unit.kind = unit.side == Side::Ally ? static_cast<Kind>(1 + generator.Next() % 4) : Kind::None;
        unit.type = static_cast<UnitType>(generator.Next() % 3);
        std::uint32_t const roll = generator.Next() % 10;
        unit.busy = roll < 5 ? Busy::Fighting : static_cast<Busy>(roll % 4);
        unit.known = static_cast<Known>(generator.Next() % 3);
        unit.estimateRadius = unit.known == Known::Seen ? 0.0f : generator.Range(0.0f, 20.0f);
        unit.x = generator.Range(-100.0f, 100.0f);
        unit.y = generator.Range(-100.0f, 100.0f);
        unit.fightsGuid = randomLink(unit.guid);
        units.push_back(unit);
    }
    std::uint64_t botFights = randomLink(BOT);
    if (n >= 5 && generator.Next() % 3 == 0)
    {
        std::size_t const length = generator.Next() % 2 ? 3 : 5;
        std::vector<std::uint64_t> ring;
        if (generator.Next() % 2)
            ring.push_back(BOT);
        std::uint32_t const start = generator.Next() % units32;
        std::uint32_t next = 0;
        for (; ring.size() < length; ++next)
            ring.push_back(100 + (start + next) % units32);
        for (std::size_t k = 0; k < length; ++k)
        {
            std::uint64_t const from = ring[k];
            std::uint64_t const to = ring[(k + 1) % length];
            if (from == BOT)
            {
                botFights = to;
                continue;
            }
            units[from - 100].fightsGuid = to;
            units[from - 100].busy = Busy::Fighting;
        }
        Seen& hanger = units[(start + next) % units32];
        if (std::find(ring.begin(), ring.end(), hanger.guid) == ring.end())
        {
            hanger.fightsGuid = ring[0];
            hanger.busy = Busy::Fighting;
        }
    }
    Picture picture = Build(units, botFights);
    // Links that count nowhere by their index: at or past the count, below the markers
    for (int i = 0; i < picture.count; ++i)
    {
        if (picture.units[i].fightsGuid < 900 || generator.Next() % 2)
            continue;
        int const past = picture.count + static_cast<int>(generator.Next() % 8);
        picture.units[i].fightsIndex = static_cast<std::int16_t>(generator.Next() % 2 ? past : -7);
    }
    return picture;
}

// Cases 4, 10(a), 10(c), 10(e), 10(f) for the lists and 10(g) on generated pictures
void TestSidesGenerated()
{
    constexpr std::uint32_t seed = SEED + 2;
    Generator generator;
    generator.state = seed;
    Broken broken;
    for (int round = 0; round < 300; ++round)
    {
        Picture picture = RandomPicture(generator);
        Graph graph = GraphOf(picture);
        for (int x = 0; x < graph.nodes; ++x)
            CheckCentre(picture, graph, x, broken);
        for (int ref : {static_cast<int>(picture.count), static_cast<int>(PICTURE_SIZE), -7})
        {
            Sides sides = SidesAround(picture, static_cast<std::int16_t>(ref));
            if (sides.beside.size || sides.against.size)
                ++broken.lists;
        }

        // Another order of the same units, links set again; and every unit known otherwise, placed elsewhere
        std::vector<Seen> units = UnitsOf(picture);
        std::vector<Seen> shuffled = units;
        Shuffle(shuffled, generator);
        Picture reordered = Rebuild(picture.self, shuffled);
        Picture vague = picture;
        for (int i = 0; i < vague.count; ++i)
        {
            vague.units[i].known = static_cast<Known>((static_cast<int>(vague.units[i].known) + 1) % 3);
            vague.units[i].estimateRadius = generator.Range(0.0f, 20.0f);
            vague.units[i].x += generator.Range(-50.0f, 50.0f);
        }
        for (int x = 0; x < graph.nodes; ++x)
        {
            std::uint64_t const guid = x == picture.count ? BOT : picture.units[x].guid;
            if (!SameSides(picture, reordered, guid))
                ++broken.order;
            if (!SameSides(picture, vague, guid))
                ++broken.known;
            // A unit that is not in this unit's fight leaves the picture
            Sides sides = SidesAround(picture, RefOfNode(picture, x));
            std::uint64_t const fight = Bit(x) | MaskOf(picture, sides.beside) | MaskOf(picture, sides.against);
            std::vector<int> outside;
            for (int i = 0; i < picture.count; ++i)
                if (!(fight & Bit(i)))
                    outside.push_back(i);
            if (outside.empty())
                continue;
            std::vector<Seen> fewer = units;
            fewer.erase(fewer.begin() + outside[generator.Next() % outside.size()]);
            if (!SameSides(picture, Rebuild(picture.self, fewer), guid))
                ++broken.removed;
        }
    }
    std::printf("sides: generated asks in a split fight %d, in a fight with an odd ring %d (seed %u)\n",
                broken.splitAsks, broken.ringAsks, seed);
    Check(broken.splitAsks > 1000 && broken.ringAsks > 100, "sides: the generator asks in both kinds of fight");
    Check(!broken.lists, "sides: lists hold members only, each once, never the centre; no fight for a non-member");
    Check(!broken.fight, "sides: the lists hold the centre's whole linked fight");
    Check(!broken.alone, "sides: a unit with no link from or to it has empty lists");
    Check(!broken.direct, "sides: whom it fights and who fights it are against it");
    Check(!broken.closed, "sides: the fight is closed over the links");
    Check(!broken.cross, "sides: without an odd ring every link crosses between the sides");
    Check(!broken.swap, "sides: without an odd ring the lists swap between a unit and the one it fights");
    Check(!broken.same, "sides: without an odd ring a unit beside reads the same two sides");
    Check(!broken.order, "sides: the lists do not depend on the order of the array");
    Check(!broken.known, "sides: a remembered or inferred unit is listed like a seen one");
    Check(!broken.removed, "sides: removing a unit outside the fight changes no list");
}

// Enemies, allies and neithers in a row from the bot, each side at its own distinct distances; guids 1000 + i,
// 2000 + i and 3000 + i, the lower i the nearer
std::vector<Seen> Row(int enemies, int allies, int neithers)
{
    std::vector<Seen> units;
    int const counts[] = {enemies, allies, neithers};
    for (int side = 0; side < 3; ++side)
    {
        for (int i = 0; i < counts[side]; ++i)
        {
            Seen unit = Unit(static_cast<std::uint64_t>(1000 * (side + 1) + i), static_cast<Side>(side));
            unit.x = 1.0f + static_cast<float>(i) + 0.25f * static_cast<float>(side);
            units.push_back(unit);
        }
    }
    return units;
}

Picture Fill(std::vector<Seen> const& units, std::size_t capacity = PICTURE_SIZE)
{
    Picture picture;
    picture.self.guid = BOT;
    for (Seen const& unit : units)
        Admit(picture, unit, capacity);
    return picture;
}

// The fill's test before it describes a unit: what LeavesOut names, Admit keeps nowhere, and all else it keeps
void TestLeavesOut()
{
    std::uint32_t random = 12345;
    bool agrees = true;
    int dropped = 0;
    for (int round = 0; round < 200; ++round)
    {
        Picture picture;
        picture.self.guid = BOT;
        for (int i = 0; i < 40; ++i)
        {
            random = random * 1103515245u + 12345u;
            Seen unit = Unit(static_cast<std::uint64_t>(1000 + i), static_cast<Side>((random >> 8) % 3));
            unit.x = static_cast<float>((random >> 16) % 50);
            bool const out = LeavesOut(picture, unit, 6);
            dropped += out;
            Admit(picture, unit, 6);
            bool held = false;
            for (Seen const& kept : UnitsOf(picture))
                held = held || kept.guid == unit.guid;
            agrees = agrees && out != held;
        }
    }
    Check(agrees && dropped > 0, "fill: a unit left out by the test before its description is one Admit drops");
}

// The fill kept this many of each side of a Row, each side's nearest, and counted the rest
bool FillIs(Picture const& picture, std::vector<Seen> const& offered, std::array<int, 3> const& kept)
{
    std::array<int, 3> offeredPerSide{};
    for (Seen const& unit : offered)
        ++offeredPerSide[static_cast<std::size_t>(unit.side)];
    std::vector<std::uint64_t> expected;
    for (int side = 0; side < 3; ++side)
        for (int i = 0; i < kept[side]; ++i)
            expected.push_back(static_cast<std::uint64_t>(1000 * (side + 1) + i));
    std::vector<std::uint64_t> guids;
    for (Seen const& unit : UnitsOf(picture))
        guids.push_back(unit.guid);
    std::sort(expected.begin(), expected.end());
    std::sort(guids.begin(), guids.end());
    bool ok = guids == expected;
    for (int side = 0; side < 3; ++side)
        ok = ok && picture.leftOut[side] == offeredPerSide[side] - kept[side];
    return ok;
}

// Case 6: the full array
void TestFill()
{
    struct Case
    {
        char const* what;
        std::vector<Seen> units;
        std::array<int, 3> kept;
    };
    std::vector<Seen> farAllies = Row(40, 0, 0);
    for (int i = 0; i < 3; ++i)
    {
        Seen ally = Unit(static_cast<std::uint64_t>(2000 + i), Side::Ally);
        ally.x = 50.0f + static_cast<float>(i);
        farAllies.push_back(ally);
    }
    std::vector<Case> cases = {
        {"fill (a): 40 enemies: the 32 nearest kept, 8 counted", Row(40, 0, 0), {32, 0, 0}},
        {"fill (b): 20 units of mixed sides: all kept", Row(7, 7, 6), {7, 7, 6}},
        {"fill (c): 40/40/0 offered: 16/16/0 kept", Row(40, 40, 0), {16, 16, 0}},
        {"fill (d): 20/20/20 offered: 11/11/10 kept", Row(20, 20, 20), {11, 11, 10}},
        {"fill (e): 40 enemies, 3 allies farther than all: 29/3/0 kept", farAllies, {29, 3, 0}},
        {"fill (f): 40/40/4 offered: 14/14/4 kept", Row(40, 40, 4), {14, 14, 4}},
        {"fill (g): 20/30/5 offered: 14/13/5 kept, the odd slot to the enemies", Row(20, 30, 5), {14, 13, 5}},
    };
    constexpr std::uint32_t seed = SEED + 3;
    Generator generator;
    generator.state = seed;
    for (Case& fill : cases)
    {
        Check(FillIs(Fill(fill.units), fill.units, fill.kept), fill.what);
        int broken = 0;
        for (int order = 0; order < 100; ++order)
        {
            Shuffle(fill.units, generator);
            if (!FillIs(Fill(fill.units), fill.units, fill.kept))
                ++broken;
        }
        if (broken)
            std::printf("%s: %d of 100 shuffled orders differ (seed %u)\n", fill.what, broken, seed);
        Check(!broken, "fill (h): 100 shuffled arrival orders keep the same units and counts");
    }

    // (i) A full array of 20 enemies and 12 allies; a newcomer of the side with the most units
    Picture picture = Fill(Row(20, 12, 0));
    int const farthest = SlotOf(picture, 1019);
    Seen nearer = Unit(1500, Side::Enemy);
    nearer.x = 5.5f;
    Admit(picture, nearer);
    Check(farthest >= 0 && static_cast<std::size_t>(picture.count) == PICTURE_SIZE &&
              picture.units[farthest].guid == 1500 && SlotOf(picture, 1019) == NOT_IN_PICTURE &&
              picture.leftOut[0] == 1,
          "fill (i): a nearer newcomer takes the slot of its side's farthest, which is counted");
    Picture before = picture;
    Seen farther = Unit(1501, Side::Enemy);
    farther.x = 30.0f;
    Admit(picture, farther);
    bool unchanged = picture.count == before.count;
    for (int i = 0; i < picture.count; ++i)
        unchanged = unchanged && picture.units[i].guid == before.units[i].guid;
    Check(unchanged && picture.leftOut[0] == 2, "fill (i): a farther newcomer is counted and nothing moves");

    // (j) Two enemies at equal distance for the last slot
    std::vector<Seen> tie = Row(31, 0, 0);
    Seen first = Unit(1500, Side::Enemy);
    first.x = 40.0f;
    Seen second = Unit(1501, Side::Enemy);
    second.y = 40.0f;
    tie.push_back(first);
    tie.push_back(second);
    Picture one = Fill(tie);
    std::swap(tie[31], tie[32]);
    Picture other = Fill(tie);
    Check(SlotOf(one, 1500) >= 0 && SlotOf(one, 1501) == NOT_IN_PICTURE && SlotOf(other, 1500) >= 0 &&
              SlotOf(other, 1501) == NOT_IN_PICTURE,
          "fill (j): at equal distance the lower guid is kept, in both arrival orders");

    // (k) The links after the last Admit, in an array of 3: E1000 fights the bot (a stale index first), E1001 fights
    // A2000, A2000 fights E1003, which is left out; the bot fights E1001
    std::vector<Seen> linked = Row(4, 1, 0);
    linked[0].fightsGuid = BOT;
    linked[0].busy = Busy::Fighting;
    linked[0].fightsIndex = 5;
    linked[1].fightsGuid = 2000;
    linked[1].busy = Busy::Fighting;
    linked[4].fightsGuid = 1003;
    linked[4].busy = Busy::Fighting;
    Picture small;
    small.self.guid = BOT;
    small.self.fightsGuid = 1001;
    for (Seen const& unit : linked)
        Admit(small, unit, 3);
    LinkUp(small);
    int const e1000 = SlotOf(small, 1000);
    int const e1001 = SlotOf(small, 1001);
    int const a2000 = SlotOf(small, 2000);
    bool linksOk = small.count == 3 && e1000 >= 0 && e1001 >= 0 && a2000 >= 0 && small.leftOut[0] == 2;
    linksOk = linksOk && small.units[e1000].fightsIndex == THE_BOT && small.units[e1001].fightsIndex == a2000 &&
              small.units[a2000].fightsIndex == NOT_IN_PICTURE && small.self.fightsIndex == e1001;
    Check(linksOk, "fill (k): after LinkUp each link names its unit's slot, the bot, or nobody for a unit left out");
}

// The test's own nearer (the design's sentence 1 at the origin, radius 0): distance, then the lower guid
bool CloserThan(Seen const& a, Seen const& b)
{
    float const da = std::hypot(a.x, a.y);
    float const db = std::hypot(b.x, b.y);
    return da != db ? da < db : a.guid < b.guid;
}

// The design's sentence 2 by a sort: each unit's rank within its side, then rank and side order; the first `size`
std::vector<std::uint64_t> FirstByOrder(std::vector<Seen> units, std::size_t size)
{
    std::sort(units.begin(), units.end(),
              [](Seen const& a, Seen const& b) { return a.side != b.side ? a.side < b.side : CloserThan(a, b); });
    std::vector<std::tuple<int, int, std::uint64_t>> order;
    int rank = 0;
    for (std::size_t i = 0; i < units.size(); ++i)
    {
        rank = i && units[i].side == units[i - 1].side ? rank + 1 : 0;
        order.emplace_back(rank, static_cast<int>(units[i].side), units[i].guid);
    }
    std::sort(order.begin(), order.end());
    std::vector<std::uint64_t> kept;
    for (std::size_t i = 0; i < order.size() && i < size; ++i)
        kept.push_back(std::get<2>(order[i]));
    std::sort(kept.begin(), kept.end());
    return kept;
}

// Case 10(h): fills of 0 to 60 units per side at few places, in array sizes 2, 3, 5, 8 and 32
void TestFillGenerated()
{
    constexpr std::uint32_t seed = SEED + 4;
    Generator generator;
    generator.state = seed;
    int differs = 0;
    int counts = 0;
    int nearest = 0;
    int shares = 0;
    for (std::size_t size : {std::size_t(2), std::size_t(3), std::size_t(5), std::size_t(8), PICTURE_SIZE})
    {
        int const share = static_cast<int>(size / 3);
        for (int trial = 0; trial < 200; ++trial)
        {
            std::vector<Seen> units;
            std::array<int, 3> offered{};
            std::uint64_t guid = 10;
            for (int side = 0; side < 3; ++side)
            {
                offered[side] = static_cast<int>(generator.Next() % 61);
                for (int i = 0; i < offered[side]; ++i)
                {
                    Seen unit = Unit(guid++, static_cast<Side>(side));
                    // Few places, so many units stand at equal distances
                    unit.x = static_cast<float>(static_cast<int>(generator.Next() % 9) - 4);
                    unit.y = static_cast<float>(static_cast<int>(generator.Next() % 9) - 4);
                    units.push_back(unit);
                }
            }
            Shuffle(units, generator);
            Picture picture = Fill(units, size);
            std::vector<std::uint64_t> kept;
            std::array<int, 3> keptPerSide{};
            for (Seen const& unit : UnitsOf(picture))
            {
                kept.push_back(unit.guid);
                ++keptPerSide[static_cast<std::size_t>(unit.side)];
            }
            std::sort(kept.begin(), kept.end());
            if (kept != FirstByOrder(units, size))
                ++differs;
            int const total = offered[0] + offered[1] + offered[2];
            if (picture.count != std::min(total, static_cast<int>(size)))
                ++counts;
            for (int side = 0; side < 3; ++side)
                if (picture.leftOut[side] != offered[side] - keptPerSide[side])
                    ++counts;
            for (Seen const& out : units)
            {
                if (std::binary_search(kept.begin(), kept.end(), out.guid))
                    continue;
                for (Seen const& in : UnitsOf(picture))
                    if (in.side == out.side && CloserThan(out, in))
                        ++nearest;
            }
            for (int side = 0; side < 3; ++side)
            {
                if (offered[side] <= share && keptPerSide[side] != offered[side])
                    ++shares;
                if (keptPerSide[side] == offered[side])
                    continue;
                if (keptPerSide[side] < share)
                    ++shares;
                for (int other = 0; other < 3; ++other)
                    if ((other > side && keptPerSide[side] < keptPerSide[other]) ||
                        (other < side && keptPerSide[side] < keptPerSide[other] - 1))
                        ++shares;
            }
        }
    }
    if (differs || counts || nearest || shares)
        std::printf("fill generated: differs %d, counts %d, nearest %d, shares %d (seed %u)\n", differs, counts,
                    nearest, shares, seed);
    Check(!differs, "fill (10h): any arrival order keeps the first N of the order by rank and side");
    Check(!counts, "fill (10h): count is min(N, offered) and leftOut the units of each side not kept");
    Check(!nearest, "fill (10h): within a side no unit left out is nearer than a kept one");
    Check(!shares, "fill (10h): a small side is kept whole, a side with units left out keeps its share");
}

// A creature hostile to the bot at this place, idle
Seen Hostile(std::uint64_t guid, float x, float y, float radius = 0.0f)
{
    Seen unit = At(x, y, radius);
    unit.guid = guid;
    unit.side = Side::Enemy;
    return unit;
}

// Case 11 (AW4): the place part of who would join a target, the engine's assist radius (10 yd by default) centre
// to centre, for creatures hostile to the bot that are free to answer the call
void TestJoin()
{
    Seen const target = Hostile(1, 0.0f, 0.0f);
    Check(WouldAssistByPlace(Hostile(2, 6.0f, 0.0f), target, 10.0f), "join: a neighbour 6 yd away joins");
    Check(!WouldAssistByPlace(Hostile(2, 14.0f, 0.0f), target, 10.0f), "join: a neighbour 14 yd away does not");
    Check(WouldAssistByPlace(Hostile(2, 0.0f, 10.0f), target, 10.0f), "join: exactly the radius joins");
    Check(!WouldAssistByPlace(Hostile(2, 0.0f, 10.01f), target, 10.0f), "join: just beyond the radius does not");
    Check(WouldAssistByPlace(Hostile(2, 14.0f, 0.0f, 5.0f), target, 10.0f),
          "join: an estimate disc (radius 5) 14 yd away may join: a wider estimate never moves it away");
    Check(!WouldAssistByPlace(target, target, 10.0f), "join: the target never joins itself");
    Check(!WouldAssistByPlace(Hostile(2, 6.0f, 0.0f), target, 0.0f), "join: radius 0 (assistance off) calls nobody");

    Seen const near = Hostile(2, 6.0f, 0.0f);
    Check(WouldAssistByPlace(WithBusy(near, Busy::OnPath), target, 10.0f), "join: a creature on its path joins");
    Check(!WouldAssistByPlace(WithBusy(near, Busy::Dead), target, 10.0f), "join: a dead neighbour never joins");
    Check(!WouldAssistByPlace(WithBusy(near, Busy::Evading), target, 10.0f), "join: an evading neighbour never joins");
    Check(!WouldAssistByPlace(WithBusy(near, Busy::Fighting), target, 10.0f),
          "join: a neighbour that fights already never joins (the engine skips engaged creatures)");
    Seen player = near;
    player.type = UnitType::Player;
    Check(!WouldAssistByPlace(player, target, 10.0f), "join: a player never answers a creature's call");
    Seen pet = near;
    pet.type = UnitType::Pet;
    Check(!WouldAssistByPlace(pet, target, 10.0f), "join: a pet never answers (it has an owner)");
    Seen neither = near;
    neither.side = Side::Neither;
    Check(!WouldAssistByPlace(neither, target, 10.0f), "join: a creature not hostile to the bot never joins");
    Seen ally = near;
    ally.side = Side::Ally;
    Check(!WouldAssistByPlace(ally, target, 10.0f), "join: a creature friendly to the bot never joins");

    // AW12: the engine measures in three dimensions; a neighbour 6 yd away and 12 yd above is 13.4 yd away
    Seen above = near;
    above.z = 12.0f;
    Check(!WouldAssistByPlace(above, target, 10.0f) && WouldAssistByPlace(above, target, 13.5f),
          "join: a neighbour 6 yd away on the map and 12 yd above is 13.4 yd away");

    // Generated: the place test never names a unit that the planar test (Within, the radius widened by the estimate)
    // would not, is Within when both stand at one height, and a wider estimate never drops a joiner
    Generator generator;
    int broken = 0;
    for (int i = 0; i < 2000; ++i)
    {
        Seen centre = Hostile(1, generator.Range(-30.0f, 30.0f), generator.Range(-30.0f, 30.0f));
        Seen const other =
            Hostile(2, generator.Range(-30.0f, 30.0f), generator.Range(-30.0f, 30.0f), generator.Range(0.0f, 10.0f));
        centre.z = generator.Next() % 2 ? 0.0f : generator.Range(-20.0f, 20.0f);
        float const radius = generator.Range(0.5f, 20.0f);
        Seen wider = other;
        wider.estimateRadius += generator.Range(0.0f, 10.0f);
        bool const joins = WouldAssistByPlace(other, centre, radius);
        bool ok = !joins || Within(other, centre, radius);
        ok = ok && (centre.z != other.z || joins == Within(other, centre, radius));
        ok = ok && (!joins || WouldAssistByPlace(wider, centre, radius));
        if (!ok)
            ++broken;
    }
    if (broken)
        std::printf("join: %d broken cases (seed %u)\n", broken, SEED);
    Check(!broken,
          "join: 2000 generated cases, the place test is within Within, Within at one height, and a wider "
          "estimate keeps a joiner");
}

// AW5: how a fight began, from the bot's own attack note and the unit the engine names at the enter edge
void TestBegan()
{
    auto facts =
        [](std::uint64_t first, std::uint64_t noted, Caller caller, std::uint64_t victim, std::uint64_t selection)
    {
        BeginFacts f;
        f.firstEnemy = first;
        f.notedTarget = noted;
        f.notedCaller = caller;
        f.victim = victim;
        f.selection = selection;
        return f;
    };
    Beginning b = HowBegan(facts(7, 7, Caller::Grind, 7, 7));
    Check(b.began == Began::Chosen && b.caller == Caller::Grind && std::strcmp(Word(b), "chosen_grind") == 0,
          "began: the grind's attack on the unit that entered is chosen_grind");
    b = HowBegan(facts(7, 7, Caller::Quest, 0, 7));
    Check(b.began == Began::Chosen && std::strcmp(Word(b), "chosen_quest") == 0,
          "began: a deferred attack (no victim yet, the unit selected) is still the bot's choice");
    b = HowBegan(facts(7, 7, Caller::Other, 7, 0));
    Check(std::strcmp(Word(b), "chosen_other") == 0, "began: another caller's attack is chosen_other");
    b = HowBegan(facts(7, 9, Caller::Grind, 9, 9));
    Check(b.began == Began::Attacked && std::strcmp(Word(b), "attacked") == 0,
          "began: the bot chose 9 but 7 struck first: attacked");
    b = HowBegan(facts(7, 7, Caller::Grind, 8, 8));
    Check(b.began == Began::Attacked, "began: a note of 7 while the bot attacks 8 is stale: attacked");
    b = HowBegan(facts(7, 0, Caller::Grind, 7, 7));
    Check(b.began == Began::Attacked, "began: no note (the bot struck back) is attacked");
    b = HowBegan(facts(0, 0, Caller::Grind, 0, 0));
    Check(b.began == Began::Attacked, "began: no unit named and no note: attacked (0 never matches)");
    Check(CallerOf("attack anything", false) == Caller::Grind, "caller: attack anything is the grind");
    Check(CallerOf("new rpg attack quest target", false) == Caller::Quest, "caller: the quest executor's attack");
    Check(CallerOf("dps assist", false) == Caller::Other && CallerOf("", false) == Caller::Other,
          "caller: any other is other");
    Check(CallerOf("new rpg attack quest target", true) == Caller::Walk, "caller: the walk's attack is the walk's");
    b = HowBegan(facts(7, 7, Caller::Walk, 7, 7));
    Check(std::strcmp(Word(b), "chosen_walk") == 0, "began: the walk's attack reads chosen_walk");
    Check(KeptCaller(7, Caller::Walk, 7, Caller::Other) == Caller::Walk, "kept: melee on the walk's target keeps it");
    Check(KeptCaller(7, Caller::Grind, 7, Caller::Other) == Caller::Grind &&
              KeptCaller(7, Caller::Quest, 7, Caller::Other) == Caller::Quest,
          "kept: melee on the target a chooser noted keeps the chooser");
    Check(KeptCaller(7, Caller::Grind, 9, Caller::Other) == Caller::Other,
          "kept: a new target no chooser picked is other");
    Check(KeptCaller(0, Caller::Grind, 7, Caller::Other) == Caller::Other,
          "kept: after a fight's edge the stale caller does not stick");
    Check(KeptCaller(7, Caller::Grind, 7, Caller::Quest) == Caller::Quest &&
              KeptCaller(7, Caller::Other, 7, Caller::Grind) == Caller::Grind &&
              KeptCaller(7, Caller::Quest, 9, Caller::Grind) == Caller::Grind,
          "kept: a named chooser takes the note");
}

// AW5: the rows' fields packed as the SQL of awareness.sql unpacks them
void TestRows()
{
    SceneRow scene;
    scene.level = 25;
    scene.healthPct = 87;
    scene.powerPct = 40;
    scene.itemLevel = 31;
    scene.roseSeconds = 75;
    scene.group = 2;
    scene.guards = 3;
    scene.allies = 1;
    scene.nearby = 4;
    std::uint32_t id = SceneId(scene);
    std::uint64_t amount = SceneAmount(scene);
    Check((id & 127) == 25 && ((id >> 7) & 127) == 87 && ((id >> 14) & 127) == 40 && ((id >> 21) & 511) == 31,
          "rows: FightScene id = level | health << 7 | power << 14 | item level << 21");
    Check((amount & 32767) == 75 && ((amount >> 15) & 127) == 2 && ((amount >> 22) & 127) == 3 &&
              ((amount >> 29) & 127) == 1 && ((amount >> 36) & 127) == 4,
          "rows: FightScene amount = rose s | group << 15 | guards << 22 | allies << 29 | near << 36");
    scene.level = 200;
    scene.healthPct = 150;
    scene.itemLevel = 600;
    scene.roseSeconds = 50000;
    scene.group = 300;
    id = SceneId(scene);
    amount = SceneAmount(scene);
    Check((id & 127) == 127 && ((id >> 7) & 127) == 100 && ((id >> 21) & 511) == 511 && (id >> 30) == 0,
          "rows: FightScene id fields capped, bits 30 and 31 free");
    Check((amount & 32767) == ROSE_NONE && ((amount >> 15) & 127) == 127 && ((amount >> 22) & 127) == 3,
          "rows: FightScene amount fields capped without spilling into the next");
    scene.powerPct = 250;
    scene.guards = 200;
    scene.allies = 500;
    scene.nearby = 1000;
    id = SceneId(scene);
    amount = SceneAmount(scene);
    Check(((id >> 14) & 127) == 100 && ((id >> 21) & 511) == 511 && ((amount >> 22) & 127) == 127 &&
              ((amount >> 29) & 127) == 127 && ((amount >> 36) & 127) == 127 && (amount >> 43) == 0,
          "rows: FightScene power, guards, allies and near capped; not moving, no leg: nothing above bit 42");
    scene.moving = true;
    amount = SceneAmount(scene);
    Check(((amount >> 36) & 127) == 127 && ((amount >> 43) & 1) == 1 && (amount >> 44) == 0,
          "rows: FightScene moving is bit 43, beside a full near field");
    scene.moving = false;
    scene.onLeg = true;
    amount = SceneAmount(scene);
    Check(((amount >> 43) & 1) == 0 && ((amount >> 44) & 1) == 1 && (amount >> 45) == 0,
          "rows: FightScene a trip leg under way is bit 44, nothing above it");
    // AW54: the worth in hundredths, 0 in an older build's row
    scene.onLeg = false;
    scene.worth = 287;
    amount = SceneAmount(scene);
    Check(((amount >> 44) & 1) == 0 && ((amount >> 45) & 511) == 287 && (amount >> 54) == 0,
          "rows: FightScene worth in hundredths at bits 45-53, beside a clear leg bit");
    scene.worth = static_cast<std::uint32_t>(WORTH_TOP * 100.0 + 0.5);
    amount = SceneAmount(scene);
    Check(((amount >> 45) & 511) == 400 && ((amount >> 36) & 127) == 127 && ((amount >> 43) & 3) == 0,
          "rows: FightScene worth at its top reads 400, the fields below unchanged");
    scene.worth = 5000;
    Check((SceneAmount(scene) >> 45) == 511, "rows: FightScene worth capped in its 9 bits, nothing above bit 53");

    EnemyRow enemy;
    enemy.tenths = 21;
    enemy.levelDiff = -3;
    enemy.rank = Rank::Elite;
    enemy.casts = true;
    enemy.creatureType = 7;
    enemy.healthPct = 64;
    enemy.type = UnitType::Pet;
    amount = EnemyAmount(enemy);
    Check((amount & 32767) == 21 && static_cast<int>((amount >> 15) & 127) - 64 == -3 && ((amount >> 22) & 7) == 1 &&
              ((amount >> 25) & 1) == 1 && ((amount >> 26) & 31) == 7 && ((amount >> 31) & 127) == 64 &&
              ((amount >> 38) & 3) == 2,
          "rows: FightEnemy amount = tenths | diff+64 << 15 | rank << 22 | casts << 25 | type << 26 | health << 31 | "
          "unit << 38");
    enemy.levelDiff = -100;
    enemy.tenths = 40000;
    Check(((EnemyAmount(enemy) >> 15) & 127) == 0 && (EnemyAmount(enemy) & 32767) == 32767,
          "rows: FightEnemy level difference and time capped");
    enemy.levelDiff = 100;
    Check(((EnemyAmount(enemy) >> 15) & 127) == 127, "rows: FightEnemy level difference capped above");
    EnemyRow plain;
    plain.creatureType = 40;
    plain.healthPct = 150;
    amount = EnemyAmount(plain);
    Check(((amount >> 25) & 1) == 0 && ((amount >> 26) & 31) == 31 && ((amount >> 31) & 127) == 100 &&
              ((amount >> 38) & 3) == 0 && ((amount >> 40) & 7) == 1 && (amount >> 43) == 0,
          "rows: FightEnemy without casts has no casts bit; creature type and health capped, a standing unit's "
          "motion 1, nothing above bit 42");
    // The motion is stored plus 1, so 0 stays a row of an older build
    bool motions = true;
    for (int i = 0; i < static_cast<int>(Motion::Count); ++i)
    {
        plain.motion = static_cast<Motion>(i);
        amount = EnemyAmount(plain);
        motions = motions && ((amount >> 40) & 7) == static_cast<std::uint64_t>(i) + 1 && (amount >> 43) == 0 &&
                  ((amount >> 38) & 3) == 0;
    }
    Check(motions, "rows: FightEnemy motion + 1 << 40 for every kind, apart from the unit type");
    plain.motion = Motion::Count;
    Check(((EnemyAmount(plain) >> 40) & 7) == static_cast<std::uint64_t>(Motion::Other) + 1,
          "rows: FightEnemy a motion out of range is capped, never 0 or spilling");
    // AW54: named at the pull, above the motion's field
    plain.named = true;
    amount = EnemyAmount(plain);
    Check(((amount >> 43) & 1) == 1 && (amount >> 44) == 0 &&
              ((amount >> 40) & 7) == static_cast<std::uint64_t>(Motion::Other) + 1,
          "rows: FightEnemy named at the pull is bit 43, beside a full motion field, nothing above it");
    plain.named = false;
    Check((EnemyAmount(plain) >> 43) == 0, "rows: FightEnemy not named leaves bit 43 clear");
    // AW57: the bot's health % at the join, 7 bits from bit 44, above the named bit
    plain.named = true;
    plain.botPct = 64;
    amount = EnemyAmount(plain);
    Check(((amount >> 44) & 127) == 64 && (amount >> 51) == 0 && ((amount >> 43) & 1) == 1 &&
              ((amount >> 40) & 7) == static_cast<std::uint64_t>(Motion::Other) + 1 && ((amount >> 31) & 127) == 100,
          "rows: FightEnemy the bot's health << 44, beside the named bit, the motion and the unit's health");
    plain.named = false;
    plain.botPct = 150;
    amount = EnemyAmount(plain);
    Check(((amount >> 44) & 127) == 100 && (amount >> 51) == 0 && ((amount >> 43) & 1) == 0,
          "rows: FightEnemy the bot's health capped at 100, nothing above bit 50");
    plain.botPct = 0;

    // AW32b: the kind an enemy joins with: live, unless the chase; then the last picture's, when it is fresh
    Seen wandered;
    wandered.motion = Motion::Wandering;
    Check(MotionAtJoin(Motion::Path, &wandered, 0) == Motion::Path &&
              MotionAtJoin(Motion::Standing, &wandered, 0) == Motion::Standing,
          "join: a live kind other than the chase is recorded as it is");
    Check(MotionAtJoin(Motion::Chasing, &wandered, 0) == Motion::Wandering &&
              MotionAtJoin(Motion::Chasing, &wandered, FRESH_OUTSIDE_MS) == Motion::Wandering,
          "join: a chaser the fresh picture held keeps the picture's kind (the limit is still fresh)");
    Check(MotionAtJoin(Motion::Chasing, &wandered, FRESH_OUTSIDE_MS + 1) == Motion::Chasing,
          "join: a stale picture does not say how it moved");
    Check(MotionAtJoin(Motion::Chasing, nullptr, 0) == Motion::Chasing,
          "join: a chaser the picture did not hold is chasing");
    wandered.motion = Motion::Chasing;
    Check(MotionAtJoin(Motion::Chasing, &wandered, 0) == Motion::Chasing,
          "join: a unit chasing in the picture already is chasing");

    DeathRow death;
    death.killerLevelDiff = 2;
    death.killerRank = Rank::Rare;
    death.killerType = KILLER_NONE;
    death.enemies = 3;
    death.roseSeconds = 12;
    death.roseYards = 30;
    death.helperYards = 15;
    amount = DeathAmount(death);
    Check(static_cast<int>(amount & 127) - 64 == 2 && ((amount >> 7) & 7) == 2 && ((amount >> 10) & 127) == 3 &&
              ((amount >> 17) & 32767) == 12 && ((amount >> 32) & 1023) == 30 && ((amount >> 42) & 255) == 15 &&
              ((amount >> 50) & 3) == KILLER_NONE,
          "rows: DeathScene amount = diff+64 | rank << 7 | enemies << 10 | rose s << 17 | rose yd << 32 | helper yd << "
          "42 | killer << 50");
    death.roseYards = 5000;
    death.helperYards = 999;
    amount = DeathAmount(death);
    Check(((amount >> 32) & 1023) == YARDS_NONE && ((amount >> 42) & 255) == HELPER_NONE,
          "rows: DeathScene yards capped at their none values");
    death.killerType = static_cast<std::uint32_t>(UnitType::Pet);
    death.enemies = 300;
    death.roseSeconds = 50000;
    amount = DeathAmount(death);
    Check(((amount >> 50) & 3) == 2 && ((amount >> 10) & 127) == 127 && ((amount >> 17) & 32767) == ROSE_NONE &&
              ((amount >> 32) & 1023) == YARDS_NONE && (amount >> 52) == 0,
          "rows: DeathScene killer type stored (2 a pet); enemies and rose seconds capped, nothing above bit 51");
}

// AW5: the FightScene's counts and the DeathScene's nearest helper, read off the picture
void TestScene()
{
    auto at = [](Seen unit, float x, float y, float reach = 0.0f)
    {
        unit.x = x;
        unit.y = y;
        unit.reachYards = reach;
        return unit;
    };
    auto kind = [](Seen unit, Kind k, UnitType type = UnitType::Player, std::uint64_t owner = 0)
    {
        unit.kind = k;
        unit.type = type;
        unit.ownerGuid = owner;
        return unit;
    };
    std::vector<Seen> const units = {
        at(Unit(101, Side::Enemy, BOT), 5.0f, 0.0f, 10.0f),   // the target, fights the bot
        at(Unit(102, Side::Enemy), 12.0f, 0.0f, 10.0f),       // covers the target (7 yd): near
        at(Unit(103, Side::Enemy), 40.0f, 0.0f, 10.0f),       // covers neither
        at(Unit(104, Side::Enemy), -8.0f, 0.0f, 10.0f),       // covers the bot: near
        at(Unit(117, Side::Enemy, BOT), 30.0f, 30.0f, 0.0f),  // fights the bot, no reach
        kind(at(Unit(110, Side::Ally), 3.0f, 3.0f), Kind::Group),
        kind(at(Unit(111, Side::Ally), 50.0f, 0.0f), Kind::Guard, UnitType::Creature),
        at(Unit(112, Side::Ally, 101), 6.0f, 1.0f),    // fights the target
        at(Unit(113, Side::Ally), 2.0f, 0.0f),         // a stranger that fights nobody
        at(Unit(116, Side::Ally, 117), 30.0f, 28.0f),  // fights an enemy that fights the bot
        kind(at(Unit(114, Side::Ally), 1.0f, 0.0f), Kind::Group, UnitType::Pet, BOT),  // the bot's own pet
        kind(at(Unit(115, Side::Ally), 4.0f, 0.0f), Kind::Group, UnitType::Pet, 110),  // a group member's pet
    };
    Picture const picture = Build(units, 101);
    SceneCounts const counts = CountScene(picture, 101);
    Check(counts.group == 2 && counts.guards == 1 && counts.allies == 2 && counts.nearby == 2,
          "scene: group 2 (a member and its pet, not the bot's own pet), guards 1, allies that fight the bot's "
          "enemies 2, enemies whose reach covers the bot or the target 2");
    SceneCounts const none = CountScene(Build({}), 101);
    Check(none.group == 0 && none.guards == 0 && none.allies == 0 && none.nearby == 0, "scene: an empty picture");
    SceneCounts const noTarget = CountScene(picture, 199);
    Check(noTarget.nearby == 2 && noTarget.allies == 2,
          "scene: a target not in the picture: only the bot's place counts (1 and 4 cover it, 2 does not); the "
          "allies still fight enemies that fight the bot");

    std::array<std::uint64_t, 1> const enemies = {101};
    Helper helper = NearestHelper(picture, enemies.data(), enemies.size());
    Check(helper.found && helper.kind == Kind::Group && std::fabs(helper.yards - 4.0f) < 0.01f &&
              std::strcmp(Word(helper), "group") == 0,
          "helper: the nearest is the group member's pet 4 yd away (not the bot's own pet at 1 yd, not the stranger "
          "at 2 yd)");
    std::vector<Seen> rest;
    for (Seen const& unit : units)
        if (unit.kind != Kind::Group)
            rest.push_back(unit);
    helper = NearestHelper(Build(rest, 101), enemies.data(), enemies.size());
    Check(helper.found && helper.kind == Kind::Player && std::fabs(helper.yards - std::hypot(6.0f, 1.0f)) < 0.01f &&
              std::strcmp(Word(helper), "ally") == 0,
          "helper: without the group the ally that fights the target, 6.1 yd");
    std::vector<Seen> guardOnly = {at(Unit(101, Side::Enemy, BOT), 5.0f, 0.0f, 10.0f),
                                   kind(at(Unit(111, Side::Ally), 50.0f, 0.0f), Kind::Guard, UnitType::Creature)};
    helper = NearestHelper(Build(guardOnly, 101), enemies.data(), enemies.size());
    Check(helper.found && helper.kind == Kind::Guard && std::strcmp(Word(helper), "guard") == 0,
          "helper: a guard 50 yd away");
    helper = NearestHelper(Build({at(Unit(113, Side::Ally), 2.0f, 0.0f)}), enemies.data(), enemies.size());
    Check(!helper.found && std::strcmp(Word(helper), "none") == 0, "helper: a stranger that fights nobody is none");

    // Who helps and what is near, case by case; here the target 201 fights the ally 210 and nobody fights the bot
    std::vector<Seen> const cases = {
        at(Unit(201, Side::Enemy, 210), 5.0f, 0.0f, 10.0f),                     // the target
        at(Unit(210, Side::Ally, 201), 6.0f, 0.0f),                             // fights the target: helps
        at(Unit(211, Side::Enemy, 201), 7.0f, 0.0f),                            // an enemy that fights the target
        at(WithBusy(Unit(212, Side::Ally, 201), Busy::Idle), 8.0f, 0.0f),       // a stale link, it fights nobody
        at(WithBusy(Unit(202, Side::Enemy, BOT), Busy::Evading), 30.0f, 0.0f),  // evading: its link is no fight
        at(Unit(213, Side::Ally, 202), 31.0f, 0.0f),                            // fights the evading enemy
        at(WithBusy(Unit(203, Side::Enemy), Busy::Dead), -3.0f, 0.0f, 10.0f),   // dead, its reach would cover the bot
    };
    Picture const second = Build(cases);
    SceneCounts const strict = CountScene(second, 201);
    Check(strict.group == 0 && strict.guards == 0 && strict.allies == 1 && strict.nearby == 0,
          "scene: only the ally that fights the target helps (not an enemy that fights it, an ally with a stale "
          "link or an ally whose enemy is evading); a dead enemy in reach is not near");
    std::array<std::uint64_t, 1> const listed = {201};
    helper = NearestHelper(second, listed.data(), listed.size());
    Check(helper.found && helper.kind == Kind::Player && std::fabs(helper.yards - 6.0f) < 0.01f,
          "helper: the ally that fights a listed enemy which does not fight the bot, 6 yd");
}

// AW7: the point judgement and the safe-point search (INTERFACE.md §3.2, §3.3). Each generated invariant searches a
// counterexample over at least INVARIANT_CASES pictures and prints its name and its number of cases
constexpr int INVARIANT_CASES = 10000;

void Report(char const* name, int cases, int counterexamples, std::uint32_t seed)
{
    std::printf("AW7 invariant %s: %d cases, %d counterexamples (seed %u)\n", name, cases, counterexamples, seed);
    Check(cases >= INVARIANT_CASES && counterexamples == 0, name);
}

// A creature's strength by the rule (AW12), at this level difference and health
std::uint32_t CreatureStrength(Rank rank, int levelDiff, float healthPct = 100.0f)
{
    return Strength(STRENGTH.rank[static_cast<std::size_t>(rank)], levelDiff, healthPct);
}

constexpr std::size_t ENEMY = static_cast<std::size_t>(Side::Enemy);

// AW50: a route ahead of `count` points, legs of 1 to 15 yd in any direction from the unit's place
void RandomRoute(Generator& generator, Seen& unit, std::size_t count)
{
    float x = unit.x;
    float y = unit.y;
    unit.aheadCount = static_cast<std::uint8_t>(count);
    for (std::size_t i = 0; i < count; ++i)
    {
        float const angle = generator.Range(0.0f, 6.2831853f);
        float const yards = generator.Range(1.0f, 15.0f);
        x += yards * std::cos(angle);
        y += yards * std::sin(angle);
        unit.aheadX[i] = x;
        unit.aheadY[i] = y;
    }
}

// A unit of a generated picture: an enemy creature in any busy state, 5 levels below to 8 above, any rank, reach 0
// (one in eight) or 5 to 45, an estimate radius of 0 to 20 (half of them 0), a home up to 30 yd from its place, and
// on a path half of them with a velocity of up to 4 yd/s per axis
Seen RandomEnemy(Generator& generator, std::uint64_t guid)
{
    Seen unit;
    unit.guid = guid;
    unit.side = Side::Enemy;
    unit.type = UnitType::Creature;
    unit.busy = static_cast<Busy>(generator.Next() % static_cast<std::uint32_t>(Busy::Count));
    unit.levelDiff = static_cast<std::int16_t>(static_cast<int>(generator.Next() % 14) - 5);
    unit.rank = generator.Next() % 4 == 0 ? static_cast<Rank>(1 + generator.Next() % 3) : Rank::Normal;
    unit.reachYards = generator.Next() % 8 == 0 ? 0.0f : generator.Range(5.0f, 45.0f);
    unit.estimateRadius = generator.Next() % 2 ? 0.0f : generator.Range(0.0f, 20.0f);
    unit.x = generator.Range(-90.0f, 90.0f);
    unit.y = generator.Range(-90.0f, 90.0f);
    unit.homeX = unit.x + generator.Range(-30.0f, 30.0f);
    unit.homeY = unit.y + generator.Range(-30.0f, 30.0f);
    if (unit.busy == Busy::OnPath && generator.Next() % 2)
    {
        unit.moveX = generator.Range(-4.0f, 4.0f);
        unit.moveY = generator.Range(-4.0f, 4.0f);
    }
    // AW50: a route ahead for a third of the creatures on a path
    if (unit.busy == Busy::OnPath && generator.Next() % 3 == 0)
        RandomRoute(generator, unit, 1 + generator.Next() % PATH_AHEAD_POINTS);
    return unit;
}

// 0 to 12 enemies
std::vector<Seen> RandomEnemies(Generator& generator, std::uint64_t& guid)
{
    std::vector<Seen> units;
    int const count = static_cast<int>(generator.Next() % 13);
    for (int i = 0; i < count; ++i)
        units.push_back(RandomEnemy(generator, guid++));
    return units;
}

// The bot at 0 0; the units as given (no Admit: a generated picture may hold what a fill would not keep)
Picture Pictured(std::vector<Seen> const& units, std::uint16_t enemiesLeftOut = 0)
{
    Picture picture;
    picture.self.guid = BOT;
    picture.self.level = 20;
    for (Seen const& unit : units)
        picture.units[picture.count++] = unit;
    picture.leftOut[ENEMY] = enemiesLeftOut;
    return picture;
}

std::uint16_t RandomLeftOut(Generator& generator)
{
    return generator.Next() % 4 == 0 ? static_cast<std::uint16_t>(1 + generator.Next() % 5) : 0;
}

// Never safer: reached stays reached, the clearance does not rise, the count does not fall
bool NoSafer(PointAnswer const& before, PointAnswer const& after)
{
    return (before.clear || !after.clear) && after.clearance <= before.clearance + 1e-3f &&
           after.reaching >= before.reaching;
}

// The test's own reckoning of a unit's yards outside its reach (double, the segment by projection)
double ReferenceOver(Seen const& unit, double x, double y)
{
    double gx = unit.x;
    double gy = unit.y;
    if (unit.busy == Busy::Evading)
    {
        gx = unit.homeX;
        gy = unit.homeY;
    }
    else if (unit.busy == Busy::OnPath && unit.aheadCount > 0)
    {
        // AW50: the nearest point of the route ahead, leg by leg
        double best = 1e30;
        double ax = unit.x;
        double ay = unit.y;
        for (std::size_t i = 0; i < unit.aheadCount; ++i)
        {
            double const dx = double(unit.aheadX[i]) - ax;
            double const dy = double(unit.aheadY[i]) - ay;
            double const lengthSq = dx * dx + dy * dy;
            double const t = lengthSq > 0.0 ? std::clamp(((x - ax) * dx + (y - ay) * dy) / lengthSq, 0.0, 1.0) : 0.0;
            best = std::min(best, std::hypot(x - (ax + t * dx), y - (ay + t * dy)));
            ax = unit.aheadX[i];
            ay = unit.aheadY[i];
        }
        return std::max(0.0, best - unit.estimateRadius) - unit.reachYards;
    }
    else if (unit.busy == Busy::OnPath && (unit.moveX != 0.0f || unit.moveY != 0.0f))
    {
        double const dx = double(unit.moveX) * PATH_AHEAD_SECONDS;
        double const dy = double(unit.moveY) * PATH_AHEAD_SECONDS;
        double const t = std::clamp(((x - gx) * dx + (y - gy) * dy) / (dx * dx + dy * dy), 0.0, 1.0);
        gx += t * dx;
        gy += t * dy;
    }
    return std::max(0.0, std::hypot(x - gx, y - gy) - unit.estimateRadius) - unit.reachYards;
}

bool Counting(Seen const& unit)
{
    return unit.side == Side::Enemy && unit.type == UnitType::Creature && unit.reachYards > 0.0f &&
           unit.busy != Busy::Dead;
}

void TestPointFixed()
{
    // One idle creature at 30 0 with a reach of 10
    Seen idle = Hostile(301, 30.0f, 0.0f);
    idle.reachYards = 10.0f;
    PointAnswer answer = JudgePoint(Pictured({idle}), 30.0f, 0.0f);
    Check(!answer.clear && answer.reaching == 1 && answer.nearest == 301 &&
              std::fabs(answer.clearance + 10.0f) < 1e-4f && answer.inView,
          "point: its own place is reached, clearance -10, in view");
    Check(ViewYards(Pictured({idle})) == PICTURE_YARDS && std::fabs(ViewYards(Pictured({idle}, 1)) - 30.0f) < 1e-4f,
          "view: the whole picture, or up to the farthest kept enemy while one was left out");
    answer = JudgePoint(Pictured({idle}), 43.0f, 0.0f);
    Check(!answer.clear && std::fabs(answer.clearance - 3.0f) < 1e-4f, "point: 3 yd outside the reach is reached");
    answer = JudgePoint(Pictured({idle}), 43.5f, 0.0f);
    Check(answer.clear && answer.reaching == 0 && answer.nearest == 0 && std::fabs(answer.clearance - 3.5f) < 1e-4f,
          "point: 3.5 yd outside the reach is clear");
    answer = JudgePoint(Pictured({idle}), 55.0f, 0.0f);
    Check(answer.clear && std::fabs(answer.clearance - 15.0f) < 1e-4f, "point: 15 yd outside every reach, clear");

    // Evading: its home counts, not its place
    Seen evading = WithBusy(idle, Busy::Evading);
    evading.homeX = 60.0f;
    Check(JudgePoint(Pictured({evading}), 30.0f, 0.0f).clear, "point: an evading creature's place on the way is clear");
    Check(!JudgePoint(Pictured({evading}), 60.0f, 0.0f).clear, "point: an evading creature's home is reached");
    Seen evadingNoReach = evading;
    evadingNoReach.reachYards = 0.0f;
    Check(JudgePoint(Pictured({evadingNoReach}), 60.0f, 0.0f).clear, "point: reach 0 (a civilian) reaches nothing");

    // On a path at 0 30 going +x at 1 yd/s: 10 s ahead is the segment to 10 30
    Seen path = WithBusy(Hostile(302, 0.0f, 30.0f), Busy::OnPath);
    path.reachYards = 10.0f;
    path.moveX = 1.0f;
    Check(!JudgePoint(Pictured({path}), 22.0f, 30.0f).clear, "point: 12 yd ahead of a path creature is reached");
    Check(JudgePoint(Pictured({WithBusy(path, Busy::Idle)}), 22.0f, 30.0f).clear,
          "point: the same place beside an idle creature is clear");
    Check(JudgePoint(Pictured({path}), -14.0f, 30.0f).clear, "point: 14 yd behind a path creature is clear");
    Check(!JudgePoint(Pictured({path}), -5.0f, 30.0f).clear, "point: 5 yd behind it, inside its reach, is reached");

    // AW50: a patroller waiting at a node at 0 30 (velocity 0) whose route turns to 0 50, then 20 50: counted along it
    Seen paused = WithBusy(Hostile(303, 0.0f, 30.0f), Busy::OnPath);
    paused.reachYards = 10.0f;
    float const nodeX[] = {0.0f, 0.0f, 20.0f, 20.0f};
    float const nodeY[] = {30.0f, 50.0f, 50.0f, 90.0f};
    SetRouteAhead(paused, nodeX, nodeY, 4, 30.0f);
    Check(paused.aheadCount == 2 && paused.aheadX[0] == 0.0f && paused.aheadY[0] == 50.0f &&
              paused.aheadX[1] == 10.0f && paused.aheadY[1] == 50.0f,
          "route: the node at its place skipped, cut at 30 yd halfway along the second leg");
    Check(!JudgePoint(Pictured({paused}), 15.0f, 58.0f).clear,
          "point: beside a paused patroller's route ahead is reached (AW46 cause E)");
    Check(JudgePoint(Pictured({WithBusy(paused, Busy::Idle)}), 15.0f, 58.0f).clear,
          "point: the same place beside it idle is clear");
    Check(JudgePoint(Pictured({paused}), 22.0f, 62.0f).clear, "point: past the cut of its route is clear");
    SetRouteAhead(paused, nodeX, nodeY, 4, 200.0f);
    Check(paused.aheadCount == PATH_AHEAD_POINTS && paused.aheadY[2] == 90.0f,
          "route: at most PATH_AHEAD_POINTS points");
    SetRouteAhead(paused, nodeX, nodeY, 4, 0.0f);
    Check(paused.aheadCount == 0, "route: no yards, no route");

    // Not counted: an ally, a player the bot does not keep away from (it has no reach), a pet, the side neither, a dead
    // creature
    Seen ally = idle;
    ally.side = Side::Ally;
    Seen player = idle;
    player.type = UnitType::Player;
    player.reachYards = 0.0f;
    Seen pet = idle;
    pet.type = UnitType::Pet;
    Seen neither = idle;
    neither.side = Side::Neither;
    Seen dead = WithBusy(idle, Busy::Dead);
    for (Seen const& unit : {ally, player, pet, neither, dead})
    {
        PointAnswer const none = JudgePoint(Pictured({unit}), 30.0f, 0.0f);
        Check(none.clear && none.reaching == 0 && none.clearance == CLEARANCE_NONE,
              "point: a unit that does not count");
    }

    // In view: 80 yd off with the unseen reach of 25 is not (80 + 25 + 3 > 100), 72 is; a reach of 40 widens it
    Check(!JudgePoint(Pictured({}), 80.0f, 0.0f).inView && JudgePoint(Pictured({}), 72.0f, 0.0f).inView,
          "point: 80 yd is not in view, 72 yd is");
    Seen wide = Hostile(303, -50.0f, 0.0f);
    wide.reachYards = 40.0f;
    Check(JudgePoint(Pictured({wide}), 57.0f, 0.0f).inView && !JudgePoint(Pictured({wide}), 58.0f, 0.0f).inView,
          "point: the largest reach of the picture widens the unseen reach");
    Seen far = Hostile(304, 0.0f, 60.0f);
    far.reachYards = 10.0f;
    Check(JudgePoint(Pictured({far}, 1), 0.0f, -32.0f).inView && !JudgePoint(Pictured({far}, 1), 0.0f, -33.0f).inView,
          "point: with enemies left out the view ends at the farthest kept enemy (60 yd)");

    // The record's nearby count skips an evading creature whose reach (the one it has at home) covers the bot
    Seen home = Hostile(307, 4.0f, 0.0f);
    home.reachYards = 10.0f;
    Check(CountScene(Build({home}), 999).nearby == 1 &&
              CountScene(Build({WithBusy(home, Busy::Evading)}), 999).nearby == 0,
          "scene: an evading creature in reach is not nearby");

    // AW55 (AW.41): the rise's one line. One ordinary creature of the bot's level is within it at 2.5 (1.02), not at
    // the start worth 2.0 (0.82)
    Check(TakeableAtRise(JudgePoint(Pictured({idle}), 30.0f, 0.0f), STRENGTH.otherPlayer) &&
              !TakeableAtRise(JudgePoint(Pictured({idle}), 30.0f, 0.0f), WORTH_START),
          "point: one ordinary creature of its level is takeable at 2.5, not at the start worth");
    Seen above = idle;
    above.levelDiff = 1;
    Seen elite = idle;
    elite.rank = Rank::Elite;
    Seen second = Hostile(305, 32.0f, 0.0f);
    second.reachYards = 10.0f;
    Check(!TakeableAtRise(JudgePoint(Pictured({above}), 30.0f, 0.0f), STRENGTH.otherPlayer) &&
              !TakeableAtRise(JudgePoint(Pictured({elite}), 30.0f, 0.0f), STRENGTH.otherPlayer) &&
              !TakeableAtRise(JudgePoint(Pictured({idle, second}), 30.0f, 0.0f), STRENGTH.otherPlayer) &&
              !TakeableAtRise(JudgePoint(Pictured({}), 30.0f, 0.0f), STRENGTH.otherPlayer),
          "point: at 2.5 a level above, an elite, two units or none is not takeable");

    // The rings: the death return's radius 31 holds the centre and 4 rings, 61 points
    std::array<Spot, CANDIDATES_MAX> spots{};
    std::size_t const count = RingSpots(5.0f, -5.0f, 31.0f, spots.data(), spots.size());
    bool rings = count == 61 && spots[0].x == 5.0f && spots[0].y == -5.0f && std::fabs(spots[1].x - 12.75f) < 1e-4f &&
                 std::fabs(spots[1].y + 5.0f) < 1e-4f;
    std::size_t index = 1;
    for (int k = 1; k <= 4; ++k)
        for (int j = 0; j < 6 * k; ++j, ++index)
            rings = rings && index < count &&
                    std::fabs(PlanarDistance(spots[index].x, spots[index].y, 5.0f, -5.0f) - 7.75f * k) < 1e-3f;
    Check(rings, "safe: radius 31 gives the centre and rings of 6, 12, 18, 24 points every 7.75 yd from angle 0");
    Check(RingSpots(0.0f, 0.0f, 7.7f, spots.data(), spots.size()) == 1 &&
              RingSpots(0.0f, 0.0f, 7.75f, spots.data(), spots.size()) == 7 &&
              RingSpots(0.0f, 0.0f, 31.0f, spots.data(), 20) == 19 &&
              RingSpots(0.0f, 0.0f, 500.0f, spots.data(), spots.size()) == CANDIDATES_MAX,
          "safe: a ring is whole or left out; at most the space given");

    // The search: the centre reached, the clear ring point nearest the bot wins
    Seen camp = Hostile(306, 0.0f, 0.0f);
    camp.reachYards = 12.0f;
    std::size_t const n = RingSpots(0.0f, 0.0f, 31.0f, spots.data(), spots.size());
    auto always = [](std::size_t, bool) { return WalkAnswer{Walk::Yes, true, 2.0f}; };
    SafePoint safe = FindSafePoint(Pictured({camp}), 0.0f, -40.0f, spots.data(), n, always);
    Check(safe.found && safe.clear && safe.answer.clearance >= COMFORT_YARDS && std::fabs(safe.x) < 1e-3f &&
              std::fabs(safe.y + 31.0f) < 1e-3f && safe.z == 2.0f && safe.tests == 1,
          "safe: in a camp the clear point nearest the bot wins, z from the walkable test, one test");
    auto never = [](std::size_t, bool mayTest)
    { return WalkAnswer{mayTest ? Walk::No : Walk::Unknown, mayTest, 0.0f}; };
    safe = FindSafePoint(Pictured({camp}), 0.0f, -40.0f, spots.data(), n, never);
    Check(!safe.found && safe.outOfTests && safe.tests == WALK_TESTS_MAX, "safe: no walkable point found in 8 tests");

    // AW7 review (mutants that survived): the fields of the reaching units, the view's edge, Takeable's view, and a
    // call out of tests stops at its first untested candidate even when a later one has a kept result
    Seen low = Hostile(401, 30.0f, 0.0f);
    low.reachYards = 10.0f;
    low.levelDiff = -2;
    Seen high = Hostile(402, 36.0f, 0.0f);
    high.reachYards = 10.0f;
    high.levelDiff = 3;
    high.rank = Rank::Elite;
    answer = JudgePoint(Pictured({high, low}), 30.0f, 0.0f);
    Check(answer.reaching == 2 && answer.nearest == 401 && answer.topLevelDiff == 3 && answer.topRank == Rank::Elite,
          "point: nearest is the smallest over; top level and rank are the highest of the reaching units");
    Check(JudgePoint(Pictured({low}), 30.0f, 0.0f).topLevelDiff == -2,
          "point: one reaching unit 2 levels below gives its own level difference, not 0");
    Seen twinA = Hostile(404, 30.0f, 5.0f);
    twinA.reachYards = 10.0f;
    Seen twinB = Hostile(403, 30.0f, -5.0f);
    twinB.reachYards = 10.0f;
    Check(JudgePoint(Pictured({twinA, twinB}), 30.0f, 0.0f).nearest == 403, "point: at equal over the lower guid");
    Seen wideFar = Hostile(405, 0.0f, 60.0f, 10.0f);
    wideFar.reachYards = 10.0f;
    Check(JudgePoint(Pictured({wideFar}, 1), 0.0f, -22.0f).inView &&
              !JudgePoint(Pictured({wideFar}, 1), 0.0f, -23.0f).inView,
          "point: with enemies left out the view ends at the farthest kept enemy's disc (60 - 10 yd)");
    Seen beyond = Hostile(406, 80.0f, 0.0f);
    beyond.reachYards = 10.0f;
    answer = JudgePoint(Pictured({beyond}), 80.0f, 0.0f);
    Check(answer.reaching == 1 && !answer.inView && !TakeableAtRise(answer, WORTH_START),
          "point: one unit out of view is not takeable");
    std::size_t const lastSpot = n - 1;
    auto keptLast = [lastSpot](std::size_t index, bool)
    { return index == lastSpot ? WalkAnswer{Walk::Yes, false, 1.0f} : WalkAnswer{}; };
    safe = FindSafePoint(Pictured({}), 0.0f, 0.0f, spots.data(), n, keptLast, 0);
    Check(!safe.found && safe.outOfTests && safe.tests == 0,
          "safe: out of tests the call stops at the first untested candidate, not at a later kept one");
    Check(safe.untestedClear, "safe: out of tests with a clear candidate not tested says so");
    // The camp's centre alone, which the camp reaches
    auto untestable = [](std::size_t, bool) { return WalkAnswer{}; };
    safe = FindSafePoint(Pictured({camp}), 0.0f, 0.0f, spots.data(), 1, untestable, 0);
    Check(safe.outOfTests && !safe.untestedClear, "safe: out of tests with every candidate reached says no clear one");
}

// The units, the point and what one change makes of the answer
struct PointCase
{
    std::vector<Seen> units;
    std::uint16_t leftOut = 0;
    float x = 0.0f;
    float y = 0.0f;

    PointAnswer Judge() const { return JudgePoint(Pictured(units, leftOut), x, y); }
};

PointCase RandomPointCase(Generator& generator, std::uint64_t& guid)
{
    PointCase c;
    c.units = RandomEnemies(generator, guid);
    c.leftOut = RandomLeftOut(generator);
    c.x = generator.Range(-100.0f, 100.0f);
    c.y = generator.Range(-100.0f, 100.0f);
    return c;
}

void TestPointGenerated()
{
    constexpr std::uint32_t seed = SEED + 7;
    Generator generator;
    generator.state = seed;
    std::uint64_t guid = 1000;

    int bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        PointCase c = RandomPointCase(generator, guid);
        PointAnswer const before = c.Judge();
        c.units.push_back(RandomEnemy(generator, guid++));
        PointAnswer const after = c.Judge();
        // While enemies are left out, a kept one is never farther than they are (Admit): a unit added farther would
        // be a picture no fill makes, so the view is compared only on whole pictures
        bad += !NoSafer(before, after) || (c.leftOut == 0 && after.inView && !before.inView);
    }
    Report("point-one-more-unit", INVARIANT_CASES, bad, seed);

    int cases = 0;
    bad = 0;
    while (cases < INVARIANT_CASES)
    {
        PointCase c = RandomPointCase(generator, guid);
        if (c.units.empty())
            continue;
        ++cases;
        PointAnswer const before = c.Judge();
        c.units[generator.Next() % c.units.size()].reachYards += generator.Range(0.1f, 20.0f);
        PointAnswer const after = c.Judge();
        bad += !NoSafer(before, after) || (after.inView && !before.inView);
    }
    Report("point-larger-reach", cases, bad, seed);

    cases = 0;
    bad = 0;
    while (cases < INVARIANT_CASES)
    {
        PointCase c = RandomPointCase(generator, guid);
        if (c.units.empty())
            continue;
        ++cases;
        PointAnswer const before = c.Judge();
        c.units[generator.Next() % c.units.size()].estimateRadius += generator.Range(0.1f, 20.0f);
        bad += !NoSafer(before, c.Judge());
    }
    Report("point-larger-estimate", cases, bad, seed);

    cases = 0;
    bad = 0;
    while (cases < INVARIANT_CASES)
    {
        PointCase c = RandomPointCase(generator, guid);
        if (c.units.empty())
            continue;
        ++cases;
        Seen& unit = c.units[generator.Next() % c.units.size()];
        unit.busy = Busy::OnPath;
        unit.moveX = generator.Range(-4.0f, 4.0f);
        unit.moveY = generator.Range(-4.0f, 4.0f);
        PointAnswer const before = c.Judge();
        float const scale = generator.Range(1.0f, 3.0f);
        unit.moveX *= scale;
        unit.moveY *= scale;
        bad += !NoSafer(before, c.Judge());
    }
    Report("point-longer-velocity", cases, bad, seed);

    // A unit that does not count changes no field: an ally, the side neither, a player, a pet, reach 0, dead
    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        PointCase c = RandomPointCase(generator, guid);
        PointAnswer const before = c.Judge();
        Seen unit = RandomEnemy(generator, guid++);
        unit.reachYards = generator.Range(5.0f, 45.0f);
        switch (i % 6)
        {
            case 0:
                unit.side = Side::Ally;
                break;
            case 1:
                unit.side = Side::Neither;
                break;
            case 2:
                unit.type = UnitType::Player;
                unit.reachYards = 0.0f;
                break;
            case 3:
                unit.type = UnitType::Pet;
                break;
            case 4:
                unit.reachYards = 0.0f;
                break;
            default:
                unit.busy = Busy::Dead;
                break;
        }
        // An enemy of the picture marks where the view ends while enemies are left out: put it at the bot
        if (unit.side == Side::Enemy && c.leftOut > 0)
            unit.x = unit.y = 0.0f;
        c.units.insert(c.units.begin() + generator.Next() % (c.units.size() + 1), unit);
        bad += !(c.Judge() == before);
    }
    Report("point-not-counting", INVARIANT_CASES, bad, seed);

    cases = 0;
    bad = 0;
    while (cases < INVARIANT_CASES)
    {
        PointCase c = RandomPointCase(generator, guid);
        if (c.units.empty())
            continue;
        ++cases;
        Seen& unit = c.units[generator.Next() % c.units.size()];
        unit.busy = Busy::Evading;
        // The view's end is the farthest kept enemy's place while enemies are left out (a fact of the picture, not of
        // reach); the invariant is about who reaches, so on whole pictures
        c.leftOut = 0;
        PointAnswer const before = c.Judge();
        unit.x = generator.Range(-90.0f, 90.0f);
        unit.y = generator.Range(-90.0f, 90.0f);
        bad += !(c.Judge() == before);
    }
    Report("point-evading-place", cases, bad, seed);

    cases = 0;
    bad = 0;
    while (cases < INVARIANT_CASES)
    {
        PointCase c = RandomPointCase(generator, guid);
        if (c.units.empty())
            continue;
        ++cases;
        Seen& unit = c.units[generator.Next() % c.units.size()];
        unit.busy = Busy::OnPath;
        unit.moveX = 0.0f;
        unit.moveY = 0.0f;
        unit.aheadCount = 0;  // AW50: with no route ahead and velocity 0 it answers as idle
        PointAnswer const onPath = c.Judge();
        unit.busy = Busy::Idle;
        bad += !(c.Judge() == onPath);
    }
    Report("point-path-standing", cases, bad, seed);

    // A point behind a path creature, outside its reach plus the margin from its place, is not reached by it
    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        Seen unit = RandomEnemy(generator, guid++);
        unit.busy = Busy::OnPath;
        unit.aheadCount = 0;
        unit.reachYards = generator.Range(5.0f, 45.0f);
        float const angle = generator.Range(0.0f, 6.2831853f);
        float const speed = generator.Range(0.1f, 10.0f);
        unit.moveX = speed * std::cos(angle);
        unit.moveY = speed * std::sin(angle);
        // Behind: 90 to 270 degrees from the way it goes
        float const behind = angle + generator.Range(1.5708f, 4.7124f);
        float const yards = unit.estimateRadius + unit.reachYards + POINT_MARGIN_YARDS + generator.Range(0.01f, 30.0f);
        float const x = unit.x + yards * std::cos(behind);
        float const y = unit.y + yards * std::sin(behind);
        bad += OverOf(unit, x, y) <= POINT_MARGIN_YARDS || !JudgePoint(Pictured({unit}), x, y).clear;
    }
    Report("point-path-passed", INVARIANT_CASES, bad, seed);

    // AW50 (§3.2 restated): one more point on the same route ahead never turns reached into clear, never raises the
    // clearance and never lowers the count
    cases = 0;
    bad = 0;
    while (cases < INVARIANT_CASES)
    {
        PointCase c = RandomPointCase(generator, guid);
        if (c.units.empty())
            continue;
        ++cases;
        Seen& unit = c.units[generator.Next() % c.units.size()];
        unit.busy = Busy::OnPath;
        RandomRoute(generator, unit, PATH_AHEAD_POINTS);
        unit.aheadCount = static_cast<std::uint8_t>(1 + generator.Next() % (PATH_AHEAD_POINTS - 1));
        PointAnswer const before = c.Judge();
        ++unit.aheadCount;
        bad += !NoSafer(before, c.Judge());
    }
    Report("point-longer-route", cases, bad, seed);

    // AW50: a point the creature has passed is not reached by it: a route whose every leg goes forward (within 80
    // degrees of its first), a point more than its estimate, reach and margin behind its place along that first leg
    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        Seen unit = RandomEnemy(generator, guid++);
        unit.busy = Busy::OnPath;
        unit.reachYards = generator.Range(5.0f, 45.0f);
        float const heading = generator.Range(0.0f, 6.2831853f);
        unit.aheadCount = static_cast<std::uint8_t>(1 + generator.Next() % PATH_AHEAD_POINTS);
        float px = unit.x;
        float py = unit.y;
        for (std::size_t k = 0; k < unit.aheadCount; ++k)
        {
            float const turn = k == 0 ? 0.0f : generator.Range(-1.396f, 1.396f);
            float const yards = generator.Range(1.0f, 15.0f);
            px += yards * std::cos(heading + turn);
            py += yards * std::sin(heading + turn);
            unit.aheadX[k] = px;
            unit.aheadY[k] = py;
        }
        float const back = unit.estimateRadius + unit.reachYards + POINT_MARGIN_YARDS + generator.Range(0.01f, 30.0f);
        float const side = generator.Range(-60.0f, 60.0f);
        float const x = unit.x - back * std::cos(heading) - side * std::sin(heading);
        float const y = unit.y - back * std::sin(heading) + side * std::cos(heading);
        bad += OverOf(unit, x, y) <= POINT_MARGIN_YARDS || !JudgePoint(Pictured({unit}), x, y).clear;
    }
    Report("point-route-passed", INVARIANT_CASES, bad, seed);

    // The answer's fields agree with each other and with the test's own reckoning of every unit
    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        PointCase const c = RandomPointCase(generator, guid);
        PointAnswer const answer = c.Judge();
        std::uint32_t reaching = 0;
        bool counting = false;
        double lowest = CLEARANCE_NONE;
        for (Seen const& unit : c.units)
        {
            if (!Counting(unit))
                continue;
            counting = true;
            double const over = ReferenceOver(unit, c.x, c.y);
            lowest = std::min(lowest, over);
            reaching += over <= POINT_MARGIN_YARDS + 1e-4;
            bad += std::fabs(over - OverOf(unit, c.x, c.y)) > 1e-3;
        }
        bool const consistent =
            (answer.reaching == 0) == answer.clear && answer.clear == (answer.clearance > POINT_MARGIN_YARDS) &&
            (answer.nearest == 0) == answer.clear && (counting || answer.clearance == CLEARANCE_NONE);
        bad += !consistent || answer.reaching != reaching || std::fabs(answer.clearance - lowest) > 1e-3;
    }
    Report("point-fields-agree", INVARIANT_CASES, bad, seed);

    // inView never turns true by moving the point away from the bot, by a left-out enemy or by a larger reach
    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        PointCase c = RandomPointCase(generator, guid);
        PointAnswer const before = c.Judge();
        if (i % 3 == 0)
        {
            float const scale = generator.Range(1.0f, 2.0f);
            c.x *= scale;
            c.y *= scale;
        }
        else if (i % 3 == 1)
            c.leftOut = static_cast<std::uint16_t>(c.leftOut + 1 + generator.Next() % 5);
        else if (!c.units.empty())
            c.units[generator.Next() % c.units.size()].reachYards += generator.Range(0.1f, 30.0f);
        bad += c.Judge().inView && !before.inView;
    }
    Report("point-in-view", INVARIANT_CASES, bad, seed);

    // AW55 (AW.41): one ordinary creature of the bot's level or below at a point in view, the others outside reach, at
    // a worth drawn between the floor and the top: takeable exactly within the rise's line; so with one more reaching
    // unit, a level above or a rank above normal (AW12: the weight decides)
    cases = 0;
    bad = 0;
    while (cases < INVARIANT_CASES)
    {
        PointCase c;
        c.x = generator.Range(-30.0f, 30.0f);
        c.y = generator.Range(-30.0f, 30.0f);
        for (Seen const& unit : RandomEnemies(generator, guid))
            if (unit.reachYards <= 30.0f && ReferenceOver(unit, c.x, c.y) > POINT_MARGIN_YARDS + 0.01)
                c.units.push_back(unit);
        Seen one = RandomEnemy(generator, guid++);
        one.busy = static_cast<Busy>(generator.Next() % 3);  // idle, path or evading
        one.x = one.homeX = c.x + generator.Range(-5.0f, 5.0f);
        one.y = one.homeY = c.y + generator.Range(-5.0f, 5.0f);
        one.moveX = one.moveY = 0.0f;
        one.reachYards = generator.Range(10.0f, 30.0f);
        one.levelDiff = static_cast<std::int16_t>(-static_cast<int>(generator.Next() % 6));
        one.rank = Rank::Normal;
        std::size_t const at = generator.Next() % (c.units.size() + 1);
        c.units.insert(c.units.begin() + at, one);
        double const worth =
            static_cast<double>(generator.Range(static_cast<float>(WORTH_FLOOR), static_cast<float>(WORTH_TOP)));
        bool ok = TakeableAtRise(c.Judge(), worth) == (StrengthOf(one) <= RiseLine(worth));
        PointCase more = c;
        Seen two = one;
        two.guid = guid++;
        more.units.push_back(two);
        ok = ok && TakeableAtRise(more.Judge(), worth) == (2 * StrengthOf(one) <= RiseLine(worth));
        PointCase higher = c;
        higher.units[at].levelDiff = static_cast<std::int16_t>(1 + generator.Next() % 8);
        ok = ok && TakeableAtRise(higher.Judge(), worth) == (StrengthOf(higher.units[at]) <= RiseLine(worth));
        PointCase ranked = c;
        ranked.units[at].rank = static_cast<Rank>(1 + generator.Next() % 3);
        ok = ok && TakeableAtRise(ranked.Judge(), worth) == (StrengthOf(ranked.units[at]) <= RiseLine(worth));
        cases += 3;
        bad += !ok;
    }
    Report("point-takeable", cases, bad, seed);

    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        PointCase c = RandomPointCase(generator, guid);
        PointAnswer const before = c.Judge();
        Shuffle(c.units, generator);
        bad += !(c.Judge() == before);
    }
    Report("point-unit-order", INVARIANT_CASES, bad, seed);
}

// The walkable test of the search's table: the truth per candidate, the results kept across calls (the game side's
// per centre), the tests made in the current call
struct WalkTable
{
    std::vector<bool> truth;
    std::vector<Walk> kept;
    int tests = 0;

    WalkAnswer operator()(std::size_t index, bool mayTest)
    {
        if (kept[index] != Walk::Unknown)
            return WalkAnswer{kept[index], false, 0.0f};
        if (!mayTest)
            return WalkAnswer{};
        ++tests;
        kept[index] = truth[index] ? Walk::Yes : Walk::No;
        return WalkAnswer{kept[index], true, static_cast<float>(index)};
    }
};

struct SearchCase
{
    std::vector<Seen> units;
    std::uint16_t leftOut = 0;
    std::vector<Spot> spots;
    std::vector<bool> truth;
    float fromX = 0.0f;
    float fromY = 0.0f;

    SafePoint Search(WalkTable& table, std::uint32_t testsMax = WALK_TESTS_MAX) const
    {
        table.tests = 0;
        return FindSafePoint(Pictured(units, leftOut), fromX, fromY, spots.data(), spots.size(), table, testsMax);
    }

    WalkTable Table() const { return WalkTable{truth, std::vector<Walk>(truth.size(), Walk::Unknown), 0}; }
};

SearchCase RandomSearch(Generator& generator, std::uint64_t& guid)
{
    SearchCase c;
    c.units = RandomEnemies(generator, guid);
    c.leftOut = RandomLeftOut(generator);
    std::array<Spot, CANDIDATES_MAX> spots{};
    std::size_t count = 0;
    if (generator.Next() % 4)
        count = RingSpots(generator.Range(-60.0f, 60.0f), generator.Range(-60.0f, 60.0f), generator.Range(0.0f, 46.5f),
                          spots.data(), spots.size());
    else
    {
        count = 1 + generator.Next() % CANDIDATES_MAX;
        for (std::size_t i = 0; i < count; ++i)
            spots[i] = Spot{generator.Range(-100.0f, 100.0f), generator.Range(-100.0f, 100.0f)};
    }
    c.spots.assign(spots.begin(), spots.begin() + count);
    for (std::size_t i = 0; i < count; ++i)
        c.truth.push_back(generator.Next() % 10 < 6);
    c.fromX = generator.Next() % 2 ? 0.0f : generator.Range(-60.0f, 60.0f);
    c.fromY = generator.Next() % 2 ? 0.0f : generator.Range(-60.0f, 60.0f);
    return c;
}

// The test's own ordering of the candidates: clear by the capped clearance, else the least reached (AW50, Addendum 3:
// the lower weight first); then nearer, then the lower index. -1 when no candidate is in view and walkable
int ReferenceWinner(SearchCase const& c)
{
    using Key = std::tuple<int, float, float, int, float, float, std::size_t>;
    Picture const picture = Pictured(c.units, c.leftOut);
    int best = -1;
    Key bestKey{};
    for (std::size_t i = 0; i < c.spots.size(); ++i)
    {
        PointAnswer const answer = JudgePoint(picture, c.spots[i].x, c.spots[i].y);
        if (!answer.inView || !c.truth[i])
            continue;
        float const yards = PlanarDistance(c.fromX, c.fromY, c.spots[i].x, c.spots[i].y);
        Key const key = answer.clear ? Key{0, -std::min(answer.clearance, COMFORT_YARDS), 0.0f, 0, 0.0f, yards, i}
                                     : Key{1,
                                           static_cast<float>(answer.weight),
                                           static_cast<float>(answer.reaching),
                                           answer.topLevelDiff,
                                           -answer.clearance,
                                           yards,
                                           i};
        if (best < 0 || key < bestKey)
        {
            best = static_cast<int>(i);
            bestKey = key;
        }
    }
    return best;
}

constexpr std::uint32_t NO_LIMIT = 1000;

void TestSafeGenerated()
{
    constexpr std::uint32_t seed = SEED + 8;
    Generator generator;
    generator.state = seed;
    std::uint64_t guid = 5000;

    // Only from the candidates, only in view, only walkable, at most WALK_TESTS_MAX new tests; unseen counts the
    // candidates out of view
    int bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        SearchCase const c = RandomSearch(generator, guid);
        WalkTable table = c.Table();
        SafePoint const safe = c.Search(table);
        Picture const picture = Pictured(c.units, c.leftOut);
        std::uint32_t unseen = 0;
        for (Spot const& spot : c.spots)
            unseen += !JudgePoint(picture, spot.x, spot.y).inView;
        bool ok = safe.unseen == unseen && table.tests <= static_cast<int>(WALK_TESTS_MAX) &&
                  safe.tests == static_cast<std::uint32_t>(table.tests);
        if (safe.found)
        {
            std::size_t const at = static_cast<std::size_t>(safe.index);
            ok = ok && safe.index >= 0 && at < c.spots.size() && safe.x == c.spots[at].x && safe.y == c.spots[at].y &&
                 safe.answer.inView && c.truth[at] && safe.clear == safe.answer.clear &&
                 safe.answer == JudgePoint(picture, safe.x, safe.y);
        }
        bad += !ok;
    }
    Report("safe-from-candidates", INVARIANT_CASES, bad, seed);

    // With no limit: a clear candidate in view and walkable makes the answer clear; the winner is the test's own
    bad = 0;
    int clearBad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        SearchCase const c = RandomSearch(generator, guid);
        WalkTable table = c.Table();
        SafePoint const safe = c.Search(table, NO_LIMIT);
        int const winner = ReferenceWinner(c);
        bad += safe.found != (winner >= 0) || (winner >= 0 && safe.index != winner) || safe.outOfTests;
        Picture const picture = Pictured(c.units, c.leftOut);
        bool clearExists = false;
        for (std::size_t s = 0; s < c.spots.size(); ++s)
        {
            PointAnswer const answer = JudgePoint(picture, c.spots[s].x, c.spots[s].y);
            clearExists = clearExists || (answer.clear && answer.inView && c.truth[s]);
        }
        clearBad += clearExists && !(safe.found && safe.clear);
    }
    Report("safe-winner-order", INVARIANT_CASES, bad, seed);
    Report("safe-clear-exists", INVARIANT_CASES, clearBad, seed);

    // With no unit the winner is the walkable candidate in view nearest to from
    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        SearchCase c = RandomSearch(generator, guid);
        c.units.clear();
        c.leftOut = 0;
        WalkTable table = c.Table();
        SafePoint const safe = c.Search(table, NO_LIMIT);
        Picture const picture = Pictured({});
        int nearest = -1;
        float yards = 0.0f;
        for (std::size_t s = 0; s < c.spots.size(); ++s)
        {
            float const d = PlanarDistance(c.fromX, c.fromY, c.spots[s].x, c.spots[s].y);
            if (c.truth[s] && JudgePoint(picture, c.spots[s].x, c.spots[s].y).inView && (nearest < 0 || d < yards))
            {
                nearest = static_cast<int>(s);
                yards = d;
            }
        }
        bad += safe.index != nearest || (nearest >= 0 && !safe.clear);
    }
    Report("safe-empty-nearest", INVARIANT_CASES, bad, seed);

    // The order of the units and one more candidate that fails do not move the winner (no limit)
    bad = 0;
    int extraBad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        SearchCase c = RandomSearch(generator, guid);
        WalkTable table = c.Table();
        SafePoint const before = c.Search(table, NO_LIMIT);
        Shuffle(c.units, generator);
        table = c.Table();
        bad += c.Search(table, NO_LIMIT).index != before.index;
        if (c.spots.size() < CANDIDATES_MAX)
        {
            c.spots.push_back(Spot{generator.Range(-100.0f, 100.0f), generator.Range(-100.0f, 100.0f)});
            c.truth.push_back(false);
            table = c.Table();
            extraBad += c.Search(table, NO_LIMIT).index != before.index;
        }
    }
    Report("safe-unit-order", INVARIANT_CASES, bad, seed);
    Report("safe-failing-candidate", INVARIANT_CASES, extraBad, seed);

    // While the tests suffice the limit changes nothing; where not, calls repeated with the results kept reach the
    // same answer within count / WALK_TESTS_MAX calls, rounded up, each making at most WALK_TESTS_MAX tests
    bad = 0;
    int repeatBad = 0;
    int repeated = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        SearchCase c = RandomSearch(generator, guid);
        // Fewer walkable candidates, so the tests often do not suffice
        for (std::size_t s = 0; s < c.truth.size(); ++s)
            c.truth[s] = c.truth[s] && generator.Next() % 3 == 0;
        WalkTable unlimitedTable = c.Table();
        SafePoint const unlimited = c.Search(unlimitedTable, NO_LIMIT);
        WalkTable table = c.Table();
        SafePoint safe = c.Search(table);
        if (unlimited.tests <= WALK_TESTS_MAX)
            bad += safe.index != unlimited.index || safe.outOfTests;
        std::size_t const calls = (c.spots.size() + WALK_TESTS_MAX - 1) / WALK_TESTS_MAX;
        std::size_t call = 1;
        repeated += safe.outOfTests;
        while (safe.outOfTests && call < calls)
        {
            safe = c.Search(table);
            ++call;
            repeatBad += table.tests > static_cast<int>(WALK_TESTS_MAX);
        }
        repeatBad += safe.outOfTests || safe.index != unlimited.index || safe.clear != unlimited.clear;
    }
    Report("safe-tests-suffice", INVARIANT_CASES, bad, seed);
    Report("safe-repeat-converges", INVARIANT_CASES, repeatBad, seed);
    std::printf("AW7 safe: %d of %d searches ran out of tests on the first call\n", repeated, INVARIANT_CASES);
}

// The reading of the research's 140 corpse rises (INTERFACE.md §3.3): each case a picture with the bot at its corpse
// and every spawn of the research's set within 85 yd an idle enemy at its spawn point; the search over radius 31
// with every candidate walkable (the research's grid had no terrain either), and the judgement of the rise place
void TestRiseCases(char const* file)
{
    std::ifstream in(file);
    std::string line;
    if (!in || !std::getline(in, line))
    {
        std::printf("AW7 reading: no data (%s)\n", file);
        Check(false, "reading: tests/data/aw-rise-cases.tsv is read");
        return;
    }
    struct Case
    {
        std::string id;
        Picture picture;
        float riseX = 0.0f;
        float riseY = 0.0f;
    };
    std::vector<Case> cases;
    std::uint64_t guid = 1;
    while (std::getline(in, line))
    {
        std::istringstream cells(line);
        std::string id;
        int botLevel = 0;
        int entry = 0;
        int maxLevel = 0;
        float corpseX = 0.0f, corpseY = 0.0f, riseX = 0.0f, riseY = 0.0f, x = 0.0f, y = 0.0f, reach = 0.0f;
        if (!(cells >> id >> botLevel >> corpseX >> corpseY >> riseX >> riseY >> entry >> x >> y >> maxLevel >> reach))
            continue;
        if (cases.empty() || cases.back().id != id)
        {
            Case c;
            c.id = id;
            c.picture.self.guid = BOT;
            c.picture.self.level = static_cast<std::uint8_t>(botLevel);
            c.picture.self.x = corpseX;
            c.picture.self.y = corpseY;
            c.riseX = riseX;
            c.riseY = riseY;
            cases.push_back(c);
        }
        Seen spawn = Hostile(++guid, x, y);
        spawn.entry = static_cast<std::uint32_t>(entry);
        spawn.homeX = x;
        spawn.homeY = y;
        spawn.levelDiff = static_cast<std::int16_t>(maxLevel - botLevel);
        spawn.reachYards = reach;
        Admit(cases.back().picture, spawn);
    }

    int found = 0;
    int clear = 0;
    int reached = 0;
    int full = 0;
    for (Case const& c : cases)
    {
        Picture const& picture = c.picture;
        std::array<Spot, CANDIDATES_MAX> spots{};
        std::size_t const count = RingSpots(picture.self.x, picture.self.y, 31.0f, spots.data(), spots.size());
        auto walkable = [](std::size_t, bool mayTest) { return WalkAnswer{Walk::Yes, mayTest, 0.0f}; };
        SafePoint const safe =
            FindSafePoint(picture, picture.self.x, picture.self.y, spots.data(), count, walkable, NO_LIMIT);
        found += safe.found;
        clear += safe.found && safe.clear;
        reached += !JudgePoint(picture, c.riseX, c.riseY).clear;
        full += picture.leftOut[ENEMY] > 0;
    }
    std::printf(
        "AW7 reading: %zu rise cases; the search finds a clear point in %d (the research's 3 yd grid with a "
        "fixed 30 yd: 95 of 140), a point in view in %d; the place the bot rose at is reached in %d; %d "
        "pictures full\n",
        cases.size(), clear, found, reached, full);
    Check(!cases.empty(), "reading: the rise cases are read");
}

// AW8: the rule of the dead (INTERFACE.md §3.4). Fixed cases per line, then the proof obligations P1 to P6 over
// generated facts, each printed with its number of cases and the seed
void ReportDead(char const* name, int cases, int counterexamples, std::uint32_t seed)
{
    std::printf("AW8 invariant %s: %d cases, %d counterexamples (seed %u)\n", name, cases, counterexamples, seed);
    Check(cases >= INVARIANT_CASES && counterexamples == 0, name);
}

// A ghost at its corpse with nothing around: line 7 with a clear point under it
DeadFacts QuietGhost()
{
    DeadFacts facts;
    facts.ghostSeconds = 40;
    facts.corpseYards = 1.0f;
    facts.reclaimHere = true;
    facts.own.inView = true;
    facts.best.found = true;
    facts.best.clear = true;
    facts.best.answer.inView = true;
    facts.atBest = true;
    return facts;
}

// One ordinary creature two levels below the bot reaches the answer, in view: within the rise's line at the start
// worth (AW55, AW.41: 0.69 <= 0.82; one of the bot's level, 1.0, is no longer)
PointAnswer OneTakeable()
{
    PointAnswer answer;
    answer.clear = false;
    answer.reaching = 1;
    answer.nearest = 7;
    answer.clearance = -2.0f;
    answer.inView = true;
    answer.topLevelDiff = -2;
    answer.weight = CreatureStrength(Rank::Normal, -2);
    return answer;
}

bool Is(DeadFacts const& facts, DeadAct act, DeadReason reason)
{
    DeadStep const step = NextOfDead(facts);
    return step.act == act && step.reason == reason;
}

void TestDeadFixed()
{
    Check(AllWordsDistinct<DeadAct>() && AllWordsDistinct<DeadReason>(), "dead: every step and reason its own word");
    Check(Is(QuietGhost(), DeadAct::Rise, DeadReason::Clear), "dead: a quiet ghost at its corpse rises (clear)");

    // Line 1
    DeadFacts facts = QuietGhost();
    facts.inBattleground = true;
    Check(Is(facts, DeadAct::None, DeadReason::None), "dead 1: a battleground ghost is not the rule's");
    facts = QuietGhost();
    facts.released = false;
    Check(Is(facts, DeadAct::None, DeadReason::None), "dead 1: a body not released is not a ghost yet");
    facts = QuietGhost();
    facts.ownedByPlayer = true;
    facts.corpseHere = false;
    Check(Is(facts, DeadAct::None, DeadReason::None), "dead 1: a player's ghost with its corpse away waits for it");

    // Line 2: the bound
    facts = QuietGhost();
    facts.ghostSeconds = GHOST_BOUND_SECONDS;
    Check(Is(facts, DeadAct::TeleportGrave, DeadReason::WaitEnded),
          "dead 2: at the bound away from the grave: teleport");
    facts.ghostSeconds = GHOST_BOUND_SECONDS - 1;
    Check(Is(facts, DeadAct::Rise, DeadReason::Clear), "dead 2: a second before the bound the rule goes on");
    facts.ghostSeconds = GHOST_BOUND_SECONDS + 5;
    facts.atGravePoint = true;
    facts.healerInRange = true;
    Check(Is(facts, DeadAct::HealerRevive, DeadReason::WaitEnded), "dead 2: at the grave with a healer: its revive");
    facts.healerInRange = false;
    Check(Is(facts, DeadAct::ReviveGrave, DeadReason::WaitEnded), "dead 2: at the grave without one: revive there");
    facts.graveKnown = false;
    Check(Is(facts, DeadAct::ReviveHere, DeadReason::WaitEnded), "dead 2: no grave known: revive here");

    // AW33b: the delay of a step of the dead never sleeps past the bound
    Check(DeadDelayMs(3600 * 1000, 0) == GHOST_BOUND_SECONDS * 1000 && DeadDelayMs(1000, 0) == 1000,
          "dead delay: an hour's hold at the death is cut to the bound, a second stays");
    Check(DeadDelayMs(5000, GHOST_BOUND_SECONDS - 1) == 1000 && DeadDelayMs(1000, GHOST_BOUND_SECONDS) == 1 &&
              DeadDelayMs(1000, GHOST_BOUND_SECONDS + 300) == 1 && DeadDelayMs(0, 10) == 1,
          "dead delay: the time left to the bound, 1 ms at least");
    // AW33b: the walk's progress test
    {
        WalkWatch watch = WatchWalk({}, WalkKind::Corpse, 0.0f, 0.0f, 100.0f, 1000);
        Check(!WalkStalled(watch, 1000 + 59999) && WalkStalled(watch, 1000 + 60000),
              "walk watch: a ghost 100 yd off that comes no nearer stalls after 60 s");
        WalkWatch nearer = WatchWalk(watch, WalkKind::Corpse, 0.0f, 0.0f, 70.0f, 50000);
        Check(nearer.startMs == 50000 && !WalkStalled(nearer, 1000 + 60000),
              "walk watch: 30 yd nearer starts a new window");
        WalkWatch creeps = WatchWalk(watch, WalkKind::Corpse, 0.0f, 0.0f, 71.0f, 50000);
        Check(creeps.startMs == 1000 && WalkStalled(creeps, 1000 + 60000),
              "walk watch: 29 yd nearer in a minute stalls");
        Check(WatchWalk(watch, WalkKind::Corpse, 31.0f, 0.0f, 100.0f, 50000).startMs == 50000 &&
                  WatchWalk(watch, WalkKind::Corpse, 29.0f, 0.0f, 100.0f, 50000).startMs == 1000,
              "walk watch: a target moved more than 30 yd is a new walk, a nearer one is not");
        Check(WatchWalk(watch, WalkKind::Grave, 0.0f, 0.0f, 100.0f, 50000).startMs == 50000,
              "walk watch: the walk to the grave is another walk");
        Check(WatchWalk(watch, WalkKind::Corpse, 0.0f, 0.0f, ARRIVE_YARDS, 61000).startMs == 61000,
              "walk watch: at the target the window starts anew");
        Check(WatchPause(watch, 30000).kind == WalkKind::None && WatchPause(watch, 61000).kind == WalkKind::Corpse,
              "walk watch: a step that does not walk ends the window, not a stalled one");
        Check(!WalkStalled(WalkWatch{}, 1000000), "walk watch: no walk, no stall");

        // PB15a: a corpse 78 yd off in a straight line, 800 yd round (out, across, back). Ghost steps of 40 yd, 4 s
        // each
        std::array<WayPoint, 4> const round{WayPoint{78.0f, 0.0f, 0.0f}, WayPoint{78.0f, 361.0f, 0.0f},
                                            WayPoint{0.0f, 361.0f, 0.0f}, WayPoint{0.0f, 0.0f, 0.0f}};
        auto const at = [](float yards) -> WayPoint
        {
            if (yards <= 361.0f)
                return {78.0f, yards, 0.0f};
            if (yards <= 439.0f)
                return {78.0f - (yards - 361.0f), 361.0f, 0.0f};
            return {0.0f, 361.0f - (yards - 439.0f), 0.0f};
        };
        Check(std::fabs(WayLeft(round, 78.0f, 0.0f, 0.0f) - 800.0f) < 0.1f &&
                  std::fabs(WayLeft(round, 80.0f, 100.0f, 0.0f) - 700.0f) < 0.1f &&
                  WayLeft(round, 0.0f, 0.0f, 0.0f) < 0.1f && WayLeft({}, 1.0f, 1.0f, 1.0f) == 0.0f,
              "walk way: the yards ahead from the nearest place on the way");
        // As the game runs it: the straight distance until the first order, then the way's
        WalkWatch walked = WatchWalk({}, WalkKind::Corpse, 0.0f, 0.0f, 78.0f, 1000);
        bool stalled = false;
        for (std::uint32_t tick = 0; tick <= 20; ++tick)
        {
            WayPoint const ghost = at(40.0f * static_cast<float>(tick));
            std::uint32_t const nowMs = 2000 + 4000 * tick;
            walked =
                WatchWalk(walked, WalkKind::Corpse, 0.0f, 0.0f, WayLeft(round, ghost.x, ghost.y, ghost.z), nowMs, true);
            stalled = stalled || WalkStalled(walked, nowMs);
        }
        Check(!stalled, "walk watch: a way that leads 800 yd round from 78 yd off does not stall");
        WalkWatch paces = WatchWalk({}, WalkKind::Corpse, 0.0f, 0.0f, 800.0f, 1000, true);
        for (std::uint32_t tick = 1; tick <= 20; ++tick)
        {
            WayPoint const ghost = at(tick % 2 ? 50.0f : 0.0f);
            paces = WatchWalk(paces, WalkKind::Corpse, 0.0f, 0.0f, WayLeft(round, ghost.x, ghost.y, ghost.z),
                              1000 + 4000 * tick, true);
        }
        Check(WalkStalled(paces, 81000), "walk watch: a ghost that paces between two points of its way stalls");
    }

    // Line 3: the healer's way
    facts = QuietGhost();
    facts.corpseHere = false;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::CorpseAway), "dead 3: no corpse here: walk to the grave");
    facts = QuietGhost();
    facts.deathsInRow = ROW_HEALER_AT;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::CorpseRunsExhausted), "dead 3: the third death in a row");
    facts.deathsInRow = ROW_HEALER_AT - 1;
    Check(Is(facts, DeadAct::Rise, DeadReason::Clear), "dead 3: the second death in a row still runs");
    facts.deathsInRow = ROW_HEALER_AT + 4;
    facts.ownedByPlayer = true;
    Check(Is(facts, DeadAct::Rise, DeadReason::Clear), "dead 3: a player's bot is not sent by the row");
    // GC6 (GR.24): a living leader at the body sends no ghost to the healer by the row or the deadly ground
    facts = QuietGhost();
    facts.deathsInRow = ROW_HEALER_AT;
    facts.leaderAtCorpse = true;
    facts.atLeader = true;
    Check(Is(facts, DeadAct::Rise, DeadReason::Leader),
          "dead 3: the third death with the leader at the body: run back");
    facts.deathsInRow = ROW_DEADLY_AT;
    facts.corpseGround = Ground::Deadly;
    Check(Is(facts, DeadAct::Rise, DeadReason::Leader), "dead 3: deadly ground with the leader at the body: run back");
    facts.leaderAtCorpse = false;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::DeadlyGround), "dead 3: deadly ground without it: the healer");
    facts.deathsInRow = ROW_HEALER_AT;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::CorpseRunsExhausted),
          "dead 3: the third death without the leader: the healer");
    facts = QuietGhost();
    facts.corpseWalkFailed = true;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::NoPath), "dead 3: the walk could not start");
    facts = QuietGhost();
    facts.healerChosen = true;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::None), "dead 3: the healer once chosen is kept");
    facts.atGravePoint = true;
    Check(Is(facts, DeadAct::WaitGrave, DeadReason::NoHealer), "dead 3: at the grave without a healer: wait");
    facts.healerInRange = true;
    Check(Is(facts, DeadAct::HealerRevive, DeadReason::None), "dead 3: at the grave with a healer: its revive");
    // AW33b: a healer seen from off the grave's point (in sight of the grave) is walked to: the revive is at the point
    facts.atGravePoint = false;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::None), "dead 3: a healer seen off the grave's point: walk on");
    facts.graveWalkFailed = true;
    Check(Is(facts, DeadAct::TeleportGrave, DeadReason::None), "dead 3: no walk to the grave: teleport unseen");
    facts.teleportSeen = true;
    Check(Is(facts, DeadAct::WaitGrave, DeadReason::Seen), "dead 3: a seen teleport waits");
    facts.graveKnown = false;
    Check(Is(facts, DeadAct::WaitGrave, DeadReason::NoGrave), "dead 3: no grave known: wait for the bound");

    // Line 5: the leader
    facts = QuietGhost();
    facts.leaderAtCorpse = true;
    facts.best.clear = false;
    facts.atLeader = true;
    Check(Is(facts, DeadAct::Rise, DeadReason::Leader), "dead 5: beside the leader at the corpse: rise");
    facts.atLeader = false;
    Check(Is(facts, DeadAct::WalkPoint, DeadReason::Leader), "dead 5: not yet beside it: walk to the leader");
    facts.atLeader = true;
    facts.reclaimHere = false;
    facts.atBest = false;
    Check(Is(facts, DeadAct::WalkPoint, DeadReason::Leader), "dead 5: beside it out of the reclaim's reach: walk");
    facts.atBest = true;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::NoPath),
          "dead 5: at its kept point out of the reclaim's reach: a failed walk first (AW50e)");
    facts.atBest = false;
    facts.reclaimHere = true;
    facts.leaderDown = true;
    Check(Is(facts, DeadAct::Wait, DeadReason::LeaderDown), "dead 5: the real leader lies dead near: wait");
    facts.leaderDown = false;
    facts.best.playerReaches = true;
    facts.own = OneTakeable();
    Check(!Is(facts, DeadAct::Rise, DeadReason::Leader) && NextOfDead(facts).reason != DeadReason::Leader,
          "dead 5 (WP61): no rise beside the leader where a player it keeps away from reaches");
    facts.corpseYards = GHOST_LOOK_YARDS + 1.0f;
    facts.best = SafePoint{};
    facts.reclaimHere = false;
    facts.atBest = false;
    Check(Is(facts, DeadAct::WalkPoint, DeadReason::Leader), "dead 5 (WP61): too far to see one, it walks there");

    // Line 6
    facts = QuietGhost();
    facts.corpseYards = GHOST_LOOK_YARDS + 1.0f;
    Check(Is(facts, DeadAct::WalkCorpse, DeadReason::None), "dead 6: far from the corpse: walk to it");
    facts.corpseYards = GHOST_LOOK_YARDS;
    Check(Is(facts, DeadAct::Rise, DeadReason::Clear), "dead 6: at the look's edge the rule judges");

    // Line 7: a clear point
    facts = QuietGhost();
    facts.own.clearance = COMFORT_YARDS;
    facts.atBest = false;
    Check(Is(facts, DeadAct::Rise, DeadReason::Clear), "dead 7: room to spare on the way: rise");
    facts.own.clearance = COMFORT_YARDS - 1.0f;
    Check(Is(facts, DeadAct::WalkPoint, DeadReason::Clear), "dead 7: little room, not at the best: walk on");
    facts.atBest = true;
    Check(Is(facts, DeadAct::Rise, DeadReason::Clear), "dead 7: little room at the best: rise");
    // AW50 (after AW50e): at the point the point's answer, not the own place's
    facts.own.inView = false;
    Check(Is(facts, DeadAct::Rise, DeadReason::Clear), "dead 7: at the point its own place not in view: rise");
    facts.own = OneTakeable();
    Check(Is(facts, DeadAct::Rise, DeadReason::Clear), "dead 7: at the point its own place reached: rise");
    facts.atBest = false;
    Check(Is(facts, DeadAct::WalkPoint, DeadReason::Clear), "dead 7: its place reached off the point: walk to it");
    facts = QuietGhost();
    facts.reclaimHere = false;
    facts.atBest = false;
    Check(Is(facts, DeadAct::WalkPoint, DeadReason::Clear), "dead 7: out of the reclaim's reach: walk");
    facts.atBest = true;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::NoPath),
          "dead 7: at the point out of the reclaim's reach: a failed walk, the healer (AW50e)");
    facts.graveWithoutHealer = true;
    Check(Is(facts, DeadAct::TeleportGrave, DeadReason::NoWay),
          "dead 7: at the point out of the reclaim's reach, closed: the bound's step (Addendum 3; AW50e waited)");
    facts = QuietGhost();
    facts.leaderDown = true;
    Check(Is(facts, DeadAct::Wait, DeadReason::LeaderDown), "dead 7: the real leader lies dead near: wait");

    // Line 8: no clear point
    DeadFacts none = QuietGhost();
    none.best.clear = false;
    none.best.answer = OneTakeable();
    none.own = OneTakeable();
    facts = none;
    facts.best.unseen = 2;
    facts.corpseYards = ARRIVE_YARDS + 1.0f;
    Check(Is(facts, DeadAct::WalkCorpse, DeadReason::NoClearPoint), "dead 8: candidates unseen: walk to the corpse");
    facts.corpseYards = ARRIVE_YARDS;
    Check(Is(facts, DeadAct::Wait, DeadReason::NoClearPoint), "dead 8: unseen from the corpse: they count as reached");
    facts.corpseYards = ARRIVE_YARDS + 1.0f;
    facts.lookedAround = true;
    Check(Is(facts, DeadAct::Wait, DeadReason::NoClearPoint),
          "dead 8: unseen after the look around: they count as reached, no walk to the corpse (AW50)");
    Check(!LooksAround(false, facts.best, true, ARRIVE_YARDS + 1.0f) &&
              LooksAround(false, facts.best, false, ARRIVE_YARDS) &&
              LooksAround(true, facts.best, false, ARRIVE_YARDS + 1.0f),
          "dead 8: the look around: made at the corpse, kept once made");
    facts.best.unseen = 0;
    Check(LooksAround(false, facts.best, false, ARRIVE_YARDS + 1.0f),
          "dead 8: the look around: every candidate in view");
    // AX25: the candidates are tested from the ghost's place, so a search that finds none there is no look around
    SafePoint fromAfar;
    Check(!LooksAround(false, fromAfar, false, ARRIVE_YARDS + 1.0f) &&
              LooksAround(false, fromAfar, true, ARRIVE_YARDS + 1.0f) &&
              LooksAround(false, fromAfar, false, ARRIVE_YARDS),
          "dead 8: the look around: no point from afar is none, unless one is kept or it was made at the corpse");
    facts = none;
    facts.best.found = false;
    facts.corpseYards = ARRIVE_YARDS + 1.0f;
    Check(Is(facts, DeadAct::WalkCorpse, DeadReason::NoClearPoint), "dead 8: no point from afar: walk to the corpse");
    facts.lookedAround = true;
    Check(Is(facts, DeadAct::Wait, DeadReason::NoClearPoint), "dead 8: no point after the look around: wait");
    facts.lookedAround = false;
    facts.corpseYards = ARRIVE_YARDS;
    Check(Is(facts, DeadAct::Wait, DeadReason::NoClearPoint), "dead 8: no point from the corpse: wait");
    // AX25: the reclaim's reach has three dimensions, the rings two
    Check(ReclaimReaches(24.0f, 17.0f) && ReclaimReaches(24.0f, -17.0f), "reach: 24 yd off and 17 below: in");
    Check(!ReclaimReaches(36.0f, 17.0f) && !ReclaimReaches(36.0f, -17.0f), "reach: 36 yd off and 17 below: out");
    Check(ReclaimReaches(36.0f, 0.0f) && !ReclaimReaches(36.1f, 0.0f) && !ReclaimReaches(0.0f, 36.1f),
          "reach: the reclaim's 39 yd less the arrival's 3");
    // WM9b: a ghost's floor over water (ground, level, the corpse's height, yards from it)
    Check(GhostFloor(-78.5f, 0.0f, -8.0f, 0.0f) == 0.0f && GhostFloor(-78.5f, 0.0f, -8.0f, 31.0f) == 0.0f,
          "ghost floor: over a corpse 8 yd down the surface");
    Check(GhostFloor(-100000.0f, 0.0f, -8.0f, 0.0f) == 0.0f, "ghost floor: the surface with no bed in the search");
    Check(GhostFloor(-78.5f, 0.0f, -45.0f, 0.0f) == -45.0f,
          "ghost floor: the surface out of reach: the corpse's depth");
    Check(GhostFloor(-40.0f, 0.0f, -45.0f, 10.0f) == -40.0f, "ghost floor: the bed that lies above that depth");
    Check(GhostFloor(-78.5f, 0.0f, -30.0f, 5.0f) == 0.0f && GhostFloor(-78.5f, 0.0f, -30.0f, 31.0f) == -30.0f,
          "ghost floor: the reach has three dimensions");
    Check(GhostFloor(-10.0f, 0.0f, 50.0f, 10.0f) == 0.0f, "ghost floor: never over the water, for a corpse on a cliff");
    Check(GhostFloor(4.0f, 5.0f, 4.0f, 0.0f) == 4.0f && GhostFloor(4.0f, -200000.0f, 4.0f, 0.0f) == 4.0f,
          "ghost floor: waded and dry ground stay");
    Check(LooksAnew(false, 0.0f, false, false), "look place: the death's first look");
    Check(!LooksAnew(true, ARRIVE_YARDS, false, false) && LooksAnew(true, ARRIVE_YARDS + 0.1f, false, false),
          "look place: kept until the ghost moved more than ARRIVE_YARDS");
    Check(!LooksAnew(true, 40.0f, true, false), "look place: kept on the walk to a point");
    Check(!LooksAnew(true, 40.0f, false, true), "look place: kept until a search out of tests has finished");
    facts = none;
    facts.unclearSeconds = UNCLEAR_WAIT_SECONDS - 1;
    Check(Is(facts, DeadAct::Wait, DeadReason::NoClearPoint), "dead 8: during the wait at the best: wait");
    facts.atBest = false;
    Check(Is(facts, DeadAct::WalkPoint, DeadReason::NoClearPoint), "dead 8: during the wait: to the best first");
    facts.best.found = false;
    Check(Is(facts, DeadAct::Wait, DeadReason::NoClearPoint), "dead 8: during the wait with no point: wait");
    facts = none;
    facts.unclearSeconds = UNCLEAR_WAIT_SECONDS;
    Check(Is(facts, DeadAct::Rise, DeadReason::ReachedOne), "dead 8: after the wait beside one creature: rise");
    facts.own = PointAnswer{};
    facts.own.inView = true;
    Check(Is(facts, DeadAct::Rise, DeadReason::ReachedOne), "dead 8: after the wait at a clear place: rise");
    facts.own.inView = false;
    Check(Is(facts, DeadAct::Rise, DeadReason::ReachedOne), "dead 8: at the point its place not in view: rise (AW50e)");
    facts.best.answer.inView = false;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::NoClearPoint),
          "dead 8: at a point out of view: no hold, the healer");
    facts = none;
    facts.unclearSeconds = UNCLEAR_WAIT_SECONDS;
    facts.atBest = false;
    Check(Is(facts, DeadAct::WalkPoint, DeadReason::ReachedOne), "dead 8: after the wait, not at the best: walk");
    facts.reclaimHere = false;
    Check(Is(facts, DeadAct::WalkPoint, DeadReason::ReachedOne), "dead 8: out of the reclaim's reach: walk");
    facts.atBest = true;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::NoPath),
          "dead 8: at the point out of the reclaim's reach: a failed walk, the healer (AW50e)");
    facts = none;
    facts.unclearSeconds = UNCLEAR_WAIT_SECONDS;
    facts.leaderDown = true;
    Check(Is(facts, DeadAct::Wait, DeadReason::LeaderDown), "dead 8: the real leader lies dead near: wait");
    facts = none;
    facts.unclearSeconds = UNCLEAR_WAIT_SECONDS;
    facts.best.answer.reaching = 2;
    facts.best.answer.weight = 2 * CreatureStrength(Rank::Normal, 0);
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::NoClearPoint), "dead 8: two reach the best: the healer");
    facts.best.answer.reaching = 1;
    facts.best.answer.topLevelDiff = 1;
    facts.best.answer.weight = CreatureStrength(Rank::Normal, 1);
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::NoClearPoint), "dead 8: one above its level: the healer");
    facts.ownedByPlayer = true;
    Check(Is(facts, DeadAct::Wait, DeadReason::NoClearPoint), "dead 8: a player's bot keeps waiting");
    facts = none;
    facts.unclearSeconds = UNCLEAR_WAIT_SECONDS;
    facts.best.found = false;
    facts.best.answer = OneTakeable();
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::NoClearPoint), "dead 8: no point found: the healer");
    // The mutation check's survivors (AW8a): a search that found nothing is no clear point, whatever its answer's
    // defaults say; the classes of the steps the caller's memo and P4 read
    facts = QuietGhost();
    facts.best = SafePoint{};
    facts.own = OneTakeable();  // Addendum 3: a clear own place with room rises first
    Check(Is(facts, DeadAct::Wait, DeadReason::NoClearPoint), "dead 7: a search that found nothing has no clear point");
    Check(CorpseWay(DeadAct::WalkCorpse) && CorpseWay(DeadAct::WalkPoint) && CorpseWay(DeadAct::Wait) &&
              CorpseWay(DeadAct::Rise) && !CorpseWay(DeadAct::None) && !CorpseWay(DeadAct::WaitGrave) &&
              !CorpseWay(DeadAct::TeleportGrave),
          "dead: the corpse's way is its four steps");
    Check(ChoosesHealer(DeadStep{DeadAct::WalkGrave, DeadReason::NoPath}) &&
              ChoosesHealer(DeadStep{DeadAct::WaitGrave, DeadReason::NoGrave}) &&
              !ChoosesHealer(DeadStep{DeadAct::TeleportGrave, DeadReason::WaitEnded}) &&
              !ChoosesHealer(DeadStep{DeadAct::HealerRevive, DeadReason::WaitEnded}) &&
              !ChoosesHealer(DeadStep{DeadAct::Wait, DeadReason::NoClearPoint}),
          "dead: a step of the healer's way chooses it, a step of the bound does not");
    // The AW8 review's survivors: the teleport is a step of the healer's way; one unseen candidate sends the ghost on
    // to its corpse, also after the wait; the order of line 3's causes; a player's bot takes a failed walk and the
    // rise beside one creature like any bot; a dead leader holds the rise, not the walk
    Check(ChoosesHealer(DeadStep{DeadAct::TeleportGrave, DeadReason::NoPath}) &&
              !std::strcmp(RiseWord(DeadStep{DeadAct::TeleportGrave, DeadReason::WaitEnded}, true, false), "bound") &&
              !std::strcmp(RiseWord(DeadStep{DeadAct::TeleportGrave, DeadReason::NoPath}, true, false), "healer"),
          "dead: the teleport to the grave is a step of the healer's way");
    facts = none;
    facts.best.unseen = 1;
    facts.corpseYards = ARRIVE_YARDS + 1.0f;
    Check(Is(facts, DeadAct::WalkCorpse, DeadReason::NoClearPoint), "dead 8: one candidate unseen: walk to the corpse");
    facts.unclearSeconds = UNCLEAR_WAIT_SECONDS;
    Check(Is(facts, DeadAct::WalkCorpse, DeadReason::NoClearPoint),
          "dead 8: unseen after the wait: walk to the corpse");
    facts = QuietGhost();
    facts.deathsInRow = ROW_HEALER_AT;
    facts.corpseWalkFailed = true;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::CorpseRunsExhausted), "dead 3: the row's word before the walk's");
    facts = QuietGhost();
    facts.ownedByPlayer = true;
    facts.corpseWalkFailed = true;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::NoPath), "dead 3: a player's bot whose walk could not start");
    facts = none;
    facts.ownedByPlayer = true;
    facts.unclearSeconds = UNCLEAR_WAIT_SECONDS;
    Check(Is(facts, DeadAct::Rise, DeadReason::ReachedOne), "dead 8: a player's bot rises beside one creature too");
    facts = QuietGhost();
    facts.leaderDown = true;
    facts.reclaimHere = false;
    facts.atBest = false;
    Check(Is(facts, DeadAct::WalkPoint, DeadReason::Clear), "dead 7: under a dead leader the ghost still walks");
    facts = none;
    facts.unclearSeconds = UNCLEAR_WAIT_SECONDS;
    facts.leaderDown = true;
    facts.atBest = false;
    Check(Is(facts, DeadAct::WalkPoint, DeadReason::ReachedOne), "dead 8: under a dead leader the ghost still walks");

    // AW30b: a grave without a spirit healer closes this death's healer's way while the corpse lies on this map
    facts = QuietGhost();
    facts.deathsInRow = ROW_HEALER_AT;
    facts.graveWithoutHealer = true;
    Check(Is(facts, DeadAct::Rise, DeadReason::Clear), "dead 3 closed: the third death in a row rises at its corpse");
    facts.corpseYards = GHOST_LOOK_YARDS + 1.0f;
    facts.atGravePoint = true;
    Check(Is(facts, DeadAct::WalkCorpse, DeadReason::None), "dead 3 closed: from the grave back to the corpse");
    facts = QuietGhost();
    facts.healerChosen = true;
    facts.graveWithoutHealer = true;
    Check(Is(facts, DeadAct::Rise, DeadReason::Clear), "dead 3 closed: the healer once chosen holds no longer");

    // AW38a: the two grounds. A grave in deadly ground closes the healer's way while the corpse lies here
    facts = QuietGhost();
    facts.deathsInRow = ROW_HEALER_AT;
    facts.graveGround = Ground::Deadly;
    Check(Is(facts, DeadAct::Rise, DeadReason::Clear), "dead 3 danger: the third death rises at a clear corpse");
    facts.healerChosen = true;
    Check(Is(facts, DeadAct::Rise, DeadReason::Clear), "dead 3 danger: the healer once chosen holds no longer");
    facts.corpseWalkFailed = true;
    Check(Is(facts, DeadAct::Wait, DeadReason::NoPath), "dead 3 danger: a walk that cannot start waits where it is");
    facts.graveWithoutHealer = true;
    Check(Is(facts, DeadAct::WaitGrave, DeadReason::NoHealer), "dead 3 both closures: AW30b's wait at the grave");
    // AW50: no way left. The same walk that cannot start beyond GHOST_LOOK_YARDS takes the bound's steps (no_way), and
    // keeps them for the death; a player's bot waits as built. Addendum 3: out
    // of the reclaim's reach, so also within GHOST_LOOK_YARDS; within the reach the wait as built
    facts.graveWithoutHealer = false;
    facts.corpseYards = GHOST_LOOK_YARDS + 1.0f;
    facts.reclaimHere = false;
    Check(Is(facts, DeadAct::TeleportGrave, DeadReason::NoWay), "dead 2 no way: the bound's teleport before the bound");
    facts.teleportSeen = true;
    Check(Is(facts, DeadAct::WaitGrave, DeadReason::Seen), "dead 2 no way: a teleport a player would see waits");
    facts.teleportSeen = false;
    facts.atGravePoint = true;
    Check(Is(facts, DeadAct::ReviveGrave, DeadReason::NoWay), "dead 2 no way: at the grave without a healer, revived");
    facts.healerInRange = true;
    Check(Is(facts, DeadAct::HealerRevive, DeadReason::NoWay), "dead 2 no way: at the grave the healer's revive");
    facts.atGravePoint = false;
    facts.healerInRange = false;
    facts.ownedByPlayer = true;
    Check(Is(facts, DeadAct::Wait, DeadReason::NoPath), "dead 2 no way: a player's bot waits as built");
    facts.ownedByPlayer = false;
    facts.corpseYards = 50.0f;
    Check(Is(facts, DeadAct::TeleportGrave, DeadReason::NoWay),
          "dead 2 no way: within GHOST_LOOK_YARDS out of the reclaim's reach (Addendum 3)");
    facts.corpseYards = 30.0f;
    facts.reclaimHere = true;
    Check(Is(facts, DeadAct::Wait, DeadReason::NoPath), "dead 2 no way: within the reclaim's reach the wait as built");
    facts.corpseWalkFailed = false;
    facts.graveGround = Ground::Quiet;
    facts.boundTaken = true;
    Check(Is(facts, DeadAct::TeleportGrave, DeadReason::NoWay), "dead 2 no way: kept for the death (boundTaken)");
    facts.ghostSeconds = GHOST_BOUND_SECONDS;
    Check(Is(facts, DeadAct::TeleportGrave, DeadReason::WaitEnded), "dead 2 no way: the bound's own word at the bound");
    facts = QuietGhost();
    facts.corpseHere = false;
    facts.graveGround = Ground::Deadly;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::CorpseAway), "dead 3 X1: without a corpse here the healer anyway");
    facts = QuietGhost();
    facts.graveGround = Ground::Deadly;
    facts.ghostSeconds = GHOST_BOUND_SECONDS;
    facts.atGravePoint = true;
    facts.healerInRange = true;
    Check(Is(facts, DeadAct::HealerRevive, DeadReason::WaitEnded), "dead 2 X2: the bound revives at its grave");
    // A corpse in deadly ground: the healer from the second death in a row, where the grave's ground is not deadly
    facts = QuietGhost();
    facts.corpseGround = Ground::Deadly;
    Check(Is(facts, DeadAct::Rise, DeadReason::Clear), "dead 3 deadly corpse: a first death rises at a clear corpse");
    facts.deathsInRow = ROW_DEADLY_AT;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::DeadlyGround), "dead 3 deadly corpse: the second death the healer");
    facts.graveGround = Ground::Passable;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::DeadlyGround), "dead 3 deadly corpse: to a passable grave too");
    facts.ownedByPlayer = true;
    Check(Is(facts, DeadAct::Rise, DeadReason::Clear), "dead 3 deadly corpse: a player's bot keeps its corpse");
    facts.ownedByPlayer = false;
    facts.graveGround = Ground::Deadly;
    Check(Is(facts, DeadAct::Rise, DeadReason::Clear), "dead 3 deadly corpse: both deadly: the corpse's way");
    facts.deathsInRow = ROW_HEALER_AT;
    facts.graveGround = Ground::Quiet;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::CorpseRunsExhausted), "dead 3: the row's word before the ground's");
    // Line 8 on a closed way: the rise within the rise's line (AW55: the bot's worth at half health less the reserve,
    // 0.82 at the start worth); else the wait (grave_danger or no_healer)
    facts = none;
    facts.unclearSeconds = UNCLEAR_WAIT_SECONDS;
    facts.graveGround = Ground::Deadly;
    facts.best.answer.weight = 2 * CreatureStrength(Rank::Normal, -6);
    facts.best.answer.reaching = 2;
    facts.own = facts.best.answer;
    Check(Is(facts, DeadAct::Rise, DeadReason::ReachedHolds), "dead 8 closed: two six levels below: within the line");
    facts.atBest = false;
    Check(Is(facts, DeadAct::WalkPoint, DeadReason::ReachedHolds), "dead 8 closed: the walk to the point within it");
    facts.atBest = true;
    facts.graveWithoutHealer = true;
    Check(Is(facts, DeadAct::Rise, DeadReason::ReachedHolds), "dead 8 closed: either closure: within the line");
    facts.graveWithoutHealer = false;
    facts.best.answer.reaching = 1;
    facts.best.answer.weight = CreatureStrength(Rank::Elite, 0);
    facts.own = facts.best.answer;
    Check(Is(facts, DeadAct::Wait, DeadReason::GraveDanger), "dead 8 closed: an elite of its level: the wait");
    // AS.64: the danger wait lasts GRAVE_DANGER_WAIT_SECONDS on its clock; then the body where the bot outlives its
    // rise (below W x sqrt(0.5), 1.41 at the start worth), at a first death in a row, else the healer
    facts.unclearSeconds = GRAVE_DANGER_WAIT_SECONDS - 1;
    Check(Is(facts, DeadAct::Wait, DeadReason::GraveDanger), "dead 8 closed (AS.64): an elite: the wait before 60 s");
    facts.unclearSeconds = GRAVE_DANGER_WAIT_SECONDS;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::GraveDanger),
          "dead 8 closed (AS.64): an elite of its level (2.0 against 1.41): the healer at 60 s, named grave_danger");
    Check(ChoosesHealer(NextOfDead(facts)), "dead 8 closed (AS.64): that step chooses the healer, kept for the death");
    facts.graveWithoutHealer = true;
    Check(Is(facts, DeadAct::Wait, DeadReason::NoHealer), "dead 8 closed: both closures wait no_healer");
    facts.graveWithoutHealer = false;
    facts.ownedByPlayer = true;
    Check(Is(facts, DeadAct::Wait, DeadReason::NoClearPoint), "dead 8 closed: a player's bot keeps waiting");
    facts.ownedByPlayer = false;
    facts.best.answer.weight = CreatureStrength(Rank::Normal, 0);
    facts.own = facts.best.answer;
    Check(!TakeableAtRise(facts.best.answer, WORTH_START) && SurvivesAtRise(facts.best.answer, WORTH_START) &&
              !SurvivesAtRise(facts.best.answer, WORTH_FLOOR),
          "dead 8 closed (AS.64): one ordinary creature of its level: beyond the rise's line, within its survival");
    Check(Is(facts, DeadAct::Rise, DeadReason::GraveDanger),
          "dead 8 closed (AS.64): one ordinary creature of its level: the body at 60 s, at the point");
    facts.atBest = false;
    Check(Is(facts, DeadAct::WalkPoint, DeadReason::GraveDanger),
          "dead 8 closed (AS.64): off the point the walk to it, named grave_danger");
    facts.atBest = true;
    facts.unclearSeconds = GRAVE_DANGER_WAIT_SECONDS - 1;
    Check(Is(facts, DeadAct::Wait, DeadReason::GraveDanger), "dead 8 closed (AS.64): the same before 60 s: the wait");
    facts.unclearSeconds = GRAVE_DANGER_WAIT_SECONDS;
    facts.leaderDown = true;
    Check(Is(facts, DeadAct::Wait, DeadReason::LeaderDown),
          "dead 8 closed (AS.64): the body's rise waits a dead leader");
    facts.leaderDown = false;
    facts.deathsInRow = ROW_DEADLY_AT;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::GraveDanger),
          "dead 8 closed (AS.64): the same at the second death in a row: the healer");
    facts.deathsInRow = 1;
    facts.best.answer.inView = false;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::GraveDanger),
          "dead 8 closed (AS.64): a point out of view is not chosen: the healer");
    facts.best.answer.inView = true;
    facts.best.found = false;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::GraveDanger), "dead 8 closed (AS.64): no point found: the healer");
    facts.best.found = true;
    // The healer chosen there is kept: beyond GHOST_LOOK_YARDS (where line 6 walks to the corpse) and before the
    // danger wait's clock (a new look's clock), with a rise in reach
    facts.dangerHealer = true;
    facts.healerChosen = true;
    facts.atBest = false;
    facts.corpseYards = GHOST_LOOK_YARDS + 40.0f;
    facts.unclearSeconds = 0;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::GraveDanger),
          "dead 3 closed (AS.64): the healer taken at the danger wait's end is kept beyond 60 yd, not WalkCorpse");
    facts.dangerHealer = false;
    Check(Is(facts, DeadAct::WalkCorpse, DeadReason::None),
          "dead 6 (AS.64): without it the closed way's ghost walks to the corpse there, as built");
    facts.dangerHealer = true;
    facts.corpseYards = 1.0f;
    facts.atBest = true;
    facts.best.clear = true;
    facts.best.answer = PointAnswer{};
    facts.best.answer.inView = true;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::GraveDanger),
          "dead 3 closed (AS.64): the healer kept is kept with a clear point at the corpse");
    facts.atGravePoint = true;
    facts.healerInRange = true;
    Check(Is(facts, DeadAct::HealerRevive, DeadReason::GraveDanger), "dead 3 closed (AS.64): the healer's revive");
    // AS.60's first bullet: a gap that opens during the danger wait is taken at the body
    facts = none;
    facts.graveGround = Ground::Deadly;
    facts.unclearSeconds = 45;
    facts.best.clear = true;
    facts.best.answer = PointAnswer{};
    facts.best.answer.inView = true;
    facts.own = facts.best.answer;
    facts.own.clear = false;
    Check(Is(facts, DeadAct::Rise, DeadReason::Clear),
          "dead 7 closed (AS.60): the kept point turns clear at 45 s: the ghost rises there, clear");
    facts = none;
    facts.unclearSeconds = UNCLEAR_WAIT_SECONDS;
    facts.graveGround = Ground::Passable;
    facts.best.answer.weight = 2 * CreatureStrength(Rank::Normal, -2);
    facts.best.answer.reaching = 2;
    facts.own = facts.best.answer;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::NoClearPoint), "dead 8 open: beyond the line no rise there");
    Check(!TakeableAtRise(facts.best.answer, WORTH_START) && TakeableAtRise(facts.best.answer, WORTH_TOP),
          "dead 8 (AW55): the line is the bot's worth: what the start worth leaves, the top worth rises beside");
    facts.worth = WORTH_TOP;
    Check(Is(facts, DeadAct::Rise, DeadReason::ReachedOne), "dead 8 open (AW55): at the top worth it rises there");
    facts.worth = WORTH_START;
    facts.best.answer.weight = 2 * CreatureStrength(Rank::Normal, -6);
    facts.own = facts.best.answer;
    Check(Is(facts, DeadAct::Rise, DeadReason::ReachedOne),
          "dead 8 open (AW55): within the line it rises, reached_one");
    facts.graveGround = Ground::Deadly;
    Check(Is(facts, DeadAct::Rise, DeadReason::ReachedHolds),
          "dead 8 closed (AW55): the same line on a closed way, named reached_holds");
    facts = none;
    facts.unclearSeconds = UNCLEAR_WAIT_SECONDS;
    facts.best.answer.reaching = 2;
    facts.best.answer.weight = 2 * CreatureStrength(Rank::Normal, 0);
    facts.graveWithoutHealer = true;
    Check(Is(facts, DeadAct::Wait, DeadReason::NoHealer), "dead 8 closed: two reach the best: wait, not the healer");
    facts.best.found = false;
    Check(Is(facts, DeadAct::Wait, DeadReason::NoHealer), "dead 8 closed: no point found: wait");
    facts.ownedByPlayer = true;
    Check(Is(facts, DeadAct::Wait, DeadReason::NoClearPoint), "dead 8 closed: a player's bot waits as before");
    facts = none;
    facts.unclearSeconds = UNCLEAR_WAIT_SECONDS;
    facts.graveWithoutHealer = true;
    Check(Is(facts, DeadAct::Rise, DeadReason::ReachedHolds),
          "dead 8 closed: beside one creature within the line it still rises (AW55: one line for both ways)");
    facts = QuietGhost();
    facts.graveWithoutHealer = true;
    facts.deathsInRow = ROW_HEALER_AT;
    facts.corpseWalkFailed = true;
    facts.atGravePoint = true;
    Check(Is(facts, DeadAct::WaitGrave, DeadReason::NoHealer), "dead 3 closed: a walk that cannot start waits");
    facts.atGravePoint = false;
    facts.graveWalkFailed = true;
    facts.teleportSeen = true;
    Check(Is(facts, DeadAct::WaitGrave, DeadReason::NoHealer), "dead 3 closed: a failed walk never teleports");
    facts = QuietGhost();
    facts.graveWithoutHealer = true;
    facts.corpseHere = false;
    facts.atGravePoint = true;
    Check(Is(facts, DeadAct::WaitGrave, DeadReason::NoHealer), "dead 3: no corpse here: the grave's wait as before");
    facts.atGravePoint = false;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::CorpseAway), "dead 3: no corpse here: the healer's way as before");
    facts.healerChosen = true;
    facts.corpseWalkFailed = true;
    Check(Is(facts, DeadAct::WalkGrave, DeadReason::CorpseAway),
          "dead 3: no corpse here: the healer once chosen and a failed walk close nothing");
    facts.atGravePoint = true;
    Check(Is(facts, DeadAct::WaitGrave, DeadReason::NoHealer),
          "dead 3: no corpse here: the healer once chosen still waits at the grave");
    facts = QuietGhost();
    facts.graveWithoutHealer = true;
    facts.healerChosen = true;
    facts.ghostSeconds = GHOST_BOUND_SECONDS;
    facts.atGravePoint = true;
    Check(Is(facts, DeadAct::ReviveGrave, DeadReason::WaitEnded), "dead 2 closed: the bound comes first");
    facts.atGravePoint = false;
    Check(Is(facts, DeadAct::TeleportGrave, DeadReason::WaitEnded), "dead 2 closed: the bound's teleport");
    facts = QuietGhost();
    facts.graveWithoutHealer = true;
    facts.leaderDown = true;
    Check(Is(facts, DeadAct::Wait, DeadReason::LeaderDown), "dead 7 closed: the dead leader's hold stays");
    facts = QuietGhost();
    facts.graveWithoutHealer = true;
    facts.deathsInRow = ROW_HEALER_AT;
    facts.leaderAtCorpse = true;
    facts.atLeader = true;
    Check(Is(facts, DeadAct::Rise, DeadReason::Leader), "dead 5 closed: beside the leader at the corpse: rise");

    // The Rise row
    Check(RiseAmount(RiseRow{45, 1, 12, 2}) == (45ull | 1ull << 15 | 12ull << 22 | 2ull << 32),
          "rise row: the fields at their places");
    Check(RiseAmount(RiseRow{40000, 300, 5000, 500}) == (32767ull | 127ull << 15 | 1023ull << 22 | 127ull << 32),
          "rise row: each field capped");
    Check(RiseAmount(RiseRow{0, 300, 0, 0}) == 127ull << 15, "rise row: the reaching count capped in its 7 bits");
    Check(!std::strcmp(RiseWord(DeadStep{DeadAct::Rise, DeadReason::ReachedOne}, true, true), "reached_one") &&
              !std::strcmp(RiseWord(DeadStep{DeadAct::Rise, DeadReason::Clear}, false, true), "other") &&
              !std::strcmp(RiseWord(DeadStep{DeadAct::Rise, DeadReason::Clear}, true, false), "other") &&
              !std::strcmp(RiseWord(DeadStep{DeadAct::WalkGrave, DeadReason::NoPath}, true, false), "healer") &&
              !std::strcmp(RiseWord(DeadStep{DeadAct::HealerRevive, DeadReason::WaitEnded}, true, false), "bound") &&
              !std::strcmp(RiseWord(DeadStep{DeadAct::ReviveHere, DeadReason::WaitEnded}, true, false), "bound") &&
              !std::strcmp(RiseWord(DeadStep{DeadAct::Wait, DeadReason::Player}, true, false), "other") &&
              !std::strcmp(RiseWord(DeadStep{DeadAct::WalkGrave, DeadReason::NoPath}, true, true), "other"),
          "rise row: the word by the rule's last step and the place");
    Check(!std::strcmp(RiseWord(DeadStep{}, false, false, true), "self") &&
              !std::strcmp(RiseWord(DeadStep{DeadAct::Rise, DeadReason::Clear}, true, true, true), "self") &&
              !std::strcmp(RiseWord(DeadStep{DeadAct::Rise, DeadReason::Clear}, true, true, false), "clear"),
          "rise row: a self-resurrection the self-rise rule ordered: self");

    // AW33b: the self-rise rule, a body that holds a self-resurrection
    SelfRiseFacts body;
    body.own.clear = true;
    body.own.inView = true;
    Check(SelfRiseStep(body) == SelfRiseAct::Rise, "self rise: a clear place in view: rise at once");
    body.own.inView = false;
    Check(SelfRiseStep(body) == SelfRiseAct::Wait, "self rise: a clear place out of view waits");
    body.own = OneTakeable();
    body.bodySeconds = SELF_RISE_WAIT_SECONDS - 1;
    Check(SelfRiseStep(body) == SelfRiseAct::Wait, "self rise: a reached place waits for it to clear");
    body.bodySeconds = SELF_RISE_WAIT_SECONDS;
    Check(SelfRiseStep(body) == SelfRiseAct::Release, "self rise: the wait over: release");
    // WJ20a: a grouped body on a dungeon map waits out its group's fight (here one that ends 90 s after the death)
    body.bodySeconds = 90;
    Check(SelfRiseStep(body) == SelfRiseAct::Release, "self rise: 90 s after the death the open world has released");
    body.inDungeonParty = true;
    Check(SelfRiseStep(body) == SelfRiseAct::Wait, "self rise: 90 s after the death a dungeon body still holds it");
    body.own.clear = true;
    body.own.inView = true;
    Check(SelfRiseStep(body) == SelfRiseAct::Rise, "self rise: and rises when the fight has ended");
    body.own = OneTakeable();
    body.bodySeconds = SELF_RISE_DUNGEON_WAIT_SECONDS - 1;
    Check(SelfRiseStep(body) == SelfRiseAct::Wait, "self rise: a dungeon body waits to its bound");
    body.bodySeconds = SELF_RISE_DUNGEON_WAIT_SECONDS;
    Check(SelfRiseStep(body) == SelfRiseAct::Release, "self rise: a dungeon body releases at its bound");
    body.inDungeonParty = false;
    body.inBattleground = true;
    Check(SelfRiseStep(body) == SelfRiseAct::Rise, "self rise: a battleground body rises at once");
    body.inBattleground = false;
    body.ownedByPlayer = true;
    body.bodySeconds = 0;
    Check(SelfRiseStep(body) == SelfRiseAct::Rise, "self rise: a player's bot rises at once");
}

// A generated point answer as JudgePoint gives them: clear exactly when none reaches, a clearance above the margin
// when clear (or none counts) and at most the margin when reached, the top level and rank of the reaching units
PointAnswer RandomAnswer(Generator& generator)
{
    PointAnswer answer;
    answer.reaching = generator.Next() % 2 ? 0 : 1 + generator.Next() % 3;
    answer.clear = answer.reaching == 0;
    if (answer.clear)
        answer.clearance =
            generator.Next() % 4 == 0 ? CLEARANCE_NONE : generator.Range(POINT_MARGIN_YARDS + 0.01f, 30.0f);
    else
    {
        answer.clearance = generator.Range(-30.0f, POINT_MARGIN_YARDS);
        answer.nearest = 1 + generator.Next() % 100;
        answer.topLevelDiff = static_cast<std::int16_t>(static_cast<int>(generator.Next() % 10) - 5);
        answer.topRank = generator.Next() % 4 == 0 ? static_cast<Rank>(1 + generator.Next() % 3) : Rank::Normal;
        // AW12: the weight as if every reaching unit were the top one
        answer.weight = answer.reaching * CreatureStrength(answer.topRank, answer.topLevelDiff);
    }
    answer.inView = generator.Next() % 4 != 0;
    return answer;
}

// A generated search result: a found point is in view; clear as its answer
SafePoint RandomBest(Generator& generator)
{
    SafePoint best;
    best.found = generator.Next() % 4 != 0;
    best.unseen = generator.Next() % 2 ? 0 : generator.Next() % 6;
    if (!best.found)
        return best;
    best.answer = RandomAnswer(generator);
    best.answer.inView = true;
    best.clear = best.answer.clear;
    best.x = generator.Range(-31.0f, 31.0f);
    best.y = generator.Range(-31.0f, 31.0f);
    return best;
}

DeadFacts RandomDeadFacts(Generator& generator)
{
    DeadFacts facts;
    facts.inBattleground = generator.Next() % 16 == 0;
    facts.released = generator.Next() % 16 != 0;
    facts.ghostSeconds = generator.Next() % (GHOST_BOUND_SECONDS + 100);
    facts.corpseHere = generator.Next() % 8 != 0;
    facts.corpseYards = generator.Next() % 2 ? generator.Range(0.0f, GHOST_LOOK_YARDS) : generator.Range(0.0f, 150.0f);
    facts.reclaimHere = generator.Next() % 2;
    facts.deathsInRow = 1 + generator.Next() % 5;
    facts.ownedByPlayer = generator.Next() % 4 == 0;
    bool const camped = generator.Next() % 4 == 0;  // WP61
    facts.leaderAtCorpse = generator.Next() % 4 == 0;
    facts.atLeader = generator.Next() % 2;
    facts.leaderDown = generator.Next() % 6 == 0;
    facts.own = RandomAnswer(generator);
    facts.best = RandomBest(generator);
    facts.best.onlyPlayers = camped;
    facts.best.playerReaches = camped || generator.Next() % 8 == 0;
    facts.atBest = generator.Next() % 2;
    // AS.64: the clock reaches past the danger wait's end
    facts.unclearSeconds = generator.Next() % 2 ? 0 : generator.Next() % (2 * GRAVE_DANGER_WAIT_SECONDS);
    facts.corpseWalkFailed = generator.Next() % 8 == 0;
    facts.healerChosen = generator.Next() % 4 == 0;
    facts.graveKnown = generator.Next() % 8 != 0;
    facts.atGravePoint = generator.Next() % 3 == 0;
    facts.healerInRange = generator.Next() % 2;
    facts.graveWalkFailed = generator.Next() % 4 == 0;
    facts.teleportSeen = generator.Next() % 2;
    facts.graveWithoutHealer = generator.Next() % 4 == 0;
    facts.lookedAround = generator.Next() % 4 == 0;  // AW50
    facts.winnerRises = generator.Next() % 4 == 0;   // AW50, Addendum 3
    // AW38a: the two grounds, any of the nine pairs
    facts.corpseGround = static_cast<Ground>(generator.Next() % 3);
    facts.graveGround = static_cast<Ground>(generator.Next() % 3);
    return facts;
}

// AS.64: the danger wait's end chooses the body (SurvivesAtRise at the best point, a first death in a row)
bool BodyChosen(DeadFacts const& facts)
{
    return facts.deathsInRow < ROW_DEADLY_AT && facts.best.found && SurvivesAtRise(facts.best.answer, facts.worth);
}

// AS.64: the healer's step at the danger wait's end, or the one kept after it: a step of the healer's way with the
// cause grave_danger, where the healer was chosen there or the danger wait is over on the danger closure alone and
// the body is not chosen
bool DangerHealerStep(DeadFacts const& facts, DeadStep const& step)
{
    bool const dangerClosed = facts.graveGround == Ground::Deadly && facts.corpseHere;
    bool const chosenNow = !(facts.graveWithoutHealer && facts.corpseHere) &&
                           facts.unclearSeconds >= GRAVE_DANGER_WAIT_SECONDS && !BodyChosen(facts);
    return dangerClosed && (facts.dangerHealer || chosenNow) && step == HealerWayStep(facts, DeadReason::GraveDanger);
}

// AW38a: the healer's way is closed for this death (either closure: no healer at the grave, or its deadly ground)
bool ClosedWay(DeadFacts const& facts)
{
    return facts.corpseHere && (facts.graveWithoutHealer || facts.graveGround == Ground::Deadly);
}

// AW38a P15's reference: the rule of the dead as built before AW38a (AW33b's), kept unchanged
DeadStep NextOfDeadBefore38a(DeadFacts const& facts)
{
    if (facts.inBattleground || !facts.released || (facts.ownedByPlayer && !facts.corpseHere))
        return {};
    if (facts.ghostSeconds >= GHOST_BOUND_SECONDS)
        return BoundStep(facts);
    // AW50 (P15 restated, after AW50e): a walk that ended at the point out of the reclaim's reach has failed
    bool const walkFailed = facts.corpseWalkFailed || (facts.atBest && !facts.reclaimHere);
    if (facts.graveWithoutHealer && facts.corpseHere)
    {
        if (walkFailed)
            return {DeadAct::WaitGrave, DeadReason::NoHealer};
    }
    else
    {
        DeadReason healer = DeadReason::None;
        if (!facts.corpseHere)
            healer = DeadReason::CorpseAway;
        else if (facts.deathsInRow >= ROW_HEALER_AT && !facts.ownedByPlayer && !facts.leaderAtCorpse)  // GC6
            healer = DeadReason::CorpseRunsExhausted;
        else if (walkFailed)
            healer = DeadReason::NoPath;
        if (facts.healerChosen || healer != DeadReason::None)
            return HealerWayStep(facts, healer);
    }
    if (facts.leaderAtCorpse)
        return facts.atLeader && facts.reclaimHere ? RiseUnlessLeaderDown(facts, DeadReason::Leader)
                                                   : DeadStep{DeadAct::WalkPoint, DeadReason::Leader};
    if (facts.corpseYards > GHOST_LOOK_YARDS)
        return {DeadAct::WalkCorpse, DeadReason::None};
    // AW50 (P15 restated, after AW50e): at the point the point's answer (an open way's test), never a walk to it
    bool const afterWait = facts.unclearSeconds >= UNCLEAR_WAIT_SECONDS;
    bool const atPoint = facts.atBest && facts.best.found;
    bool const risesAtPoint =
        atPoint && facts.reclaimHere && facts.best.answer.inView &&
        (facts.best.answer.clear || (afterWait && TakeableAtRise(facts.best.answer, facts.worth)));
    // AW50 (P15 restated, Addendum 3): off its point the ghost first rises where it stands, with room
    if (!atPoint && facts.reclaimHere && facts.own.clear && facts.own.inView && facts.own.clearance >= COMFORT_YARDS)
        return RiseUnlessLeaderDown(facts, DeadReason::Clear);
    if (facts.best.found && facts.best.clear)
    {
        if (risesAtPoint)
            return RiseUnlessLeaderDown(facts, DeadReason::Clear);
        if (!atPoint)
            return {DeadAct::WalkPoint, DeadReason::Clear};
    }
    // AW50 (P15 restated): line 8 looks from the corpse once a death; AX25: also where no point was found
    if ((facts.best.unseen > 0 || !facts.best.found) && !facts.lookedAround && facts.corpseYards > ARRIVE_YARDS)
        return {DeadAct::WalkCorpse, DeadReason::NoClearPoint};
    DeadStep const waitStep = facts.best.found && !facts.atBest ? DeadStep{DeadAct::WalkPoint, DeadReason::NoClearPoint}
                                                                : DeadStep{DeadAct::Wait, DeadReason::NoClearPoint};
    if (!afterWait)
        return waitStep;
    if (risesAtPoint)
        return RiseUnlessLeaderDown(facts, DeadReason::ReachedOne);
    if (facts.best.found && TakeableAtRise(facts.best.answer, facts.worth))
        return {DeadAct::WalkPoint, DeadReason::ReachedOne};
    // AW50 (P15 restated, Addendum 3): while the search's winner lets the ghost rise, the wait's step
    if (facts.winnerRises)
        return waitStep;
    if (facts.ownedByPlayer)
        return {DeadAct::Wait, DeadReason::NoClearPoint};
    if (facts.graveWithoutHealer)
        return {DeadAct::Wait, DeadReason::NoHealer};
    return HealerWayStep(facts, DeadReason::NoClearPoint);
}

// Past line 1: a released ghost outside a battleground, with its corpse here or not a player's bot
void PastLineOne(DeadFacts& facts)
{
    facts.inBattleground = false;
    facts.released = true;
    if (facts.ownedByPlayer)
        facts.corpseHere = true;
}

// Half the cases on the corpse's way near the corpse, where the rule can say Rise: a ghost before the bound with its
// corpse here, in the reclaim's reach, no healer chosen, no walk failed, a short row; a ghost whose grave had
// no healer (AW30b) with any row and the healer chosen or not
void TowardRise(DeadFacts& facts, Generator& generator)
{
    if (generator.Next() % 2)
        return;
    PastLineOne(facts);
    facts.ghostSeconds %= GHOST_BOUND_SECONDS;
    facts.corpseHere = true;
    facts.corpseYards = generator.Range(0.0f, GHOST_LOOK_YARDS);
    facts.reclaimHere = true;
    facts.deathsInRow = 1 + generator.Next() % (ROW_HEALER_AT - 1);
    facts.healerChosen = false;
    facts.corpseWalkFailed = false;
    if (facts.graveWithoutHealer)
    {
        facts.deathsInRow = 1 + generator.Next() % (ROW_HEALER_AT + 2);
        facts.healerChosen = generator.Next() % 2;
    }
    facts.dangerHealer = false;  // AS.64: a death that took the healer at the danger wait's end does not rise
}

// The same answer with one more unit reaching it (§3.2's invariants: it reaches, so its over is at most the margin;
// the top level and rank only grow; the view can only shrink, as its reach raises the unseen reach)
PointAnswer OneMoreReaching(PointAnswer answer, Generator& generator)
{
    std::int16_t const level = static_cast<std::int16_t>(static_cast<int>(generator.Next() % 10) - 5);
    Rank const rank = generator.Next() % 4 == 0 ? static_cast<Rank>(1 + generator.Next() % 3) : Rank::Normal;
    answer.topLevelDiff = answer.reaching ? std::max(answer.topLevelDiff, level) : level;
    answer.topRank = answer.reaching ? std::max(answer.topRank, rank) : rank;
    answer.weight += CreatureStrength(rank, level);
    ++answer.reaching;
    answer.clear = false;
    answer.clearance = std::min(answer.clearance, generator.Range(-30.0f, POINT_MARGIN_YARDS));
    answer.inView = answer.inView && generator.Next() % 3 != 0;
    return answer;
}

// AS.64: a best point that one creature reaches, in view (levels -5 to +4, one in four of a higher rank), where the
// danger wait's end decides between the body and the healer either way; on the danger closure past that wait
void BesideOneAtDangerEnd(DeadFacts& facts, Generator& generator)
{
    facts.graveGround = Ground::Deadly;
    facts.graveWithoutHealer = false;
    facts.unclearSeconds = GRAVE_DANGER_WAIT_SECONDS + generator.Next() % 60;
    PointAnswer one;
    one.inView = true;
    facts.best.answer = OneMoreReaching(one, generator);
    facts.best.answer.inView = true;
    facts.best.clear = false;
}

void TestDeadGenerated()
{
    // P1 The bound is total
    Generator generator;
    int counterexamples = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        DeadFacts facts = RandomDeadFacts(generator);
        PastLineOne(facts);
        facts.ghostSeconds = GHOST_BOUND_SECONDS + (generator.Next() % 4 == 0 ? 0 : generator.Next() % 3600);
        facts.boundTaken = generator.Next() % 4 == 0;  // AW50 (P1 restated): the bound's steps also for boundTaken
        DeadStep const step = NextOfDead(facts);
        bool const bound = step.act == DeadAct::HealerRevive || step.act == DeadAct::ReviveGrave ||
                           step.act == DeadAct::ReviveHere || step.act == DeadAct::TeleportGrave;
        counterexamples += !bound || (facts.atGravePoint && step.act == DeadAct::TeleportGrave);
    }
    ReportDead("P1 bound-total", INVARIANT_CASES, counterexamples, SEED);

    // P2 Every run ends: the facts drawn anew each step, the memo carried as the caller carries it (the healer once
    // chosen, the unclear clock), a teleport puts the ghost at its grave; a Rise the core accepts or a revive ends the
    // run, within 2 steps asked at or past the bound. AW33b: each step draws its delay (most a second, some a hold of
    // up to an hour, world PvP's), cut by DeadDelayMs as the caller cuts it, so the first step at or past the bound is
    // asked at the bound itself
    counterexamples = 0;
    std::uint64_t steps = 0;
    int bounded = 0;
    int held = 0;
    std::array<int, 9> pairRuns{};  // AW38a P14: the runs per pair of grounds (corpse x 3 + grave), those not ended
    std::array<int, 9> pairUnended{};
    int noWayRuns = 0;  // AW50 (P18): runs that took the bound's steps before the bound
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        // A hard run: the core refuses every Rise and no healer is in range, so only the bound ends it
        bool const hard = generator.Next() % 2 == 0;
        std::uint32_t const accept = hard || generator.Next() % 3 == 0 ? 0 : 1 + generator.Next() % 4;  // 0: refuses
        std::uint32_t const start = generator.Next() % (GHOST_BOUND_SECONDS + 50);
        bool chosen = false;
        bool dangerChosen = false;  // AS.64: the healer chosen at the danger wait's end (the memo's cause)
        bool withoutHealer = generator.Next() % 8 == 0;
        bool teleported = false;
        bool boundTaken = false;
        int noWayUnseen = 0;  // the steps asked with no way left or the bound taken, a teleport nobody would see
        std::int64_t unclearStart = -1;
        bool ended = false;
        // AW38a: the two grounds are drawn once per run (a ground does not change during a death), any of the nine
        Ground const corpseGround = static_cast<Ground>(generator.Next() % 3);
        Ground const graveGround = static_cast<Ground>(generator.Next() % 3);
        ++pairRuns[static_cast<std::size_t>(corpseGround) * 3 + static_cast<std::size_t>(graveGround)];
        std::uint64_t ms = std::uint64_t{start} * 1000;
        std::uint32_t seconds = start;
        int pastBound = 0;  // the steps asked at or past the bound
        while (!ended && pastBound < 2)
        {
            seconds = static_cast<std::uint32_t>(ms / 1000);
            if (seconds >= GHOST_BOUND_SECONDS && !pastBound++)
                counterexamples += start < GHOST_BOUND_SECONDS && seconds > GHOST_BOUND_SECONDS;
            ++steps;
            DeadFacts facts = RandomDeadFacts(generator);
            PastLineOne(facts);
            facts.ghostSeconds = seconds;
            facts.healerChosen = chosen;
            facts.dangerHealer = dangerChosen;
            facts.corpseGround = facts.corpseHere ? corpseGround : Ground::Quiet;
            facts.graveGround = graveGround;
            // AW50: the clock does not go back
            if (unclearStart < 0 && !(facts.best.found && facts.best.clear))
                unclearStart = seconds;
            facts.unclearSeconds = unclearStart < 0 ? 0 : seconds - static_cast<std::uint32_t>(unclearStart);
            if (hard)
            {
                facts.healerInRange = false;
                facts.atGravePoint = false;
            }
            if (teleported)
            {
                facts.graveKnown = true;
                facts.atGravePoint = true;
            }
            // AW30b: the caller's search at the grave that finds no healer closes the healer's way for the run
            bool const searched =
                !withoutHealer && facts.atGravePoint && !facts.healerInRange && generator.Next() % 4 == 0;
            withoutHealer = GraveWithoutHealer(withoutHealer, facts.atGravePoint, searched, facts.healerInRange);
            facts.graveWithoutHealer = withoutHealer;
            facts.boundTaken = boundTaken;
            DeadStep const step = NextOfDead(facts);
            bool const noWay = seconds < GHOST_BOUND_SECONDS && (boundTaken || NoWayLeft(facts));
            noWayRuns += noWay && !boundTaken;
            boundTaken = boundTaken || step.reason == DeadReason::NoWay || NoWayLeft(facts);
            if (!chosen && ChoosesHealer(step) && !boundTaken)
                dangerChosen = step.reason == DeadReason::GraveDanger;
            chosen = chosen || (ChoosesHealer(step) && !boundTaken);
            teleported = teleported || step.act == DeadAct::TeleportGrave;
            ended = Revives(step.act) || (step.act == DeadAct::Rise && accept && generator.Next() % accept == 0);
            noWayUnseen += noWay && !facts.teleportSeen;
            counterexamples += !ended && noWay && !facts.teleportSeen && noWayUnseen == 2;
            bool const hold = generator.Next() % 4 == 0;
            std::uint32_t const delayMs = hold ? 1000 + generator.Next() % (3600 * 1000) : 1000;
            held += hold && delayMs > (GHOST_BOUND_SECONDS - std::min(seconds, GHOST_BOUND_SECONDS)) * 1000;
            ms += DeadDelayMs(delayMs, seconds);
        }
        counterexamples += !ended;
        pairUnended[static_cast<std::size_t>(corpseGround) * 3 + static_cast<std::size_t>(graveGround)] += !ended;
        bounded += ended && start < GHOST_BOUND_SECONDS && seconds >= GHOST_BOUND_SECONDS;
    }
    std::printf("AW8 reading: P2 ran %llu steps, %d runs reached the bound, %d delays cut at it\n",
                static_cast<unsigned long long>(steps), bounded, held);
    Check(held > INVARIANT_CASES / 10, "P2: holds longer than the time left to the bound");
    Check(bounded > INVARIANT_CASES / 10, "P2: runs that only the bound ends");
    Check(noWayRuns > INVARIANT_CASES / 1000, "P2 (P18): runs where no way is left");
    std::printf("AW50 reading: P2 %d runs took the bound's steps where no way was left\n", noWayRuns);
    ReportDead("P2 every-run-ends", INVARIANT_CASES, counterexamples, SEED);

    // P3 The wait ends: no clear point, not a player's bot, the wait over: never Wait (no_clear_point). AW50 (P3
    // restated, Addendum 3): but while the search's winner lets the ghost rise (winnerRises; P21 bounds that wait)
    counterexamples = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        DeadFacts facts = RandomDeadFacts(generator);
        if (facts.best.clear)
        {
            facts.best.answer = OneMoreReaching(facts.best.answer, generator);
            facts.best.answer.inView = true;
            facts.best.clear = false;
        }
        facts.ownedByPlayer = false;
        facts.unclearSeconds = UNCLEAR_WAIT_SECONDS + (generator.Next() % 4 == 0 ? 0 : generator.Next() % 600);
        counterexamples += NextOfDead(facts) == DeadStep{DeadAct::Wait, DeadReason::NoClearPoint} && !facts.winnerRises;
    }
    ReportDead("P3 wait-ends", INVARIANT_CASES, counterexamples, SEED);

    // P4 The healer is kept: with healerChosen, where the way is open (the grave did not lack a healer, AW30b, and
    // AW38a: its ground is not deadly), no step of the corpse's way; more deaths in a row never turn a step off the
    // corpse's way into one on it
    counterexamples = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        DeadFacts facts = RandomDeadFacts(generator);
        DeadFacts chosen = facts;
        chosen.healerChosen = true;
        counterexamples += !ClosedWay(chosen) && CorpseWay(NextOfDead(chosen).act);
        DeadFacts more = facts;
        more.deathsInRow += 1 + generator.Next() % 3;
        counterexamples += !CorpseWay(NextOfDead(facts).act) && CorpseWay(NextOfDead(more).act);
    }
    ReportDead("P4 healer-kept", INVARIANT_CASES, counterexamples, SEED);

    // P5 A ghost rises only where the rule allows; with deathsInRow >= ROW_HEALER_AT only a player's bot or a ghost
    // whose healer's way is closed (AW30b, AW38a). AW38a: reached_holds only on a closed way, after the wait, at the
    // best point it holds at, its own place clear and in view or held at, not a player's bot (which takes reached_one
    // as before); reached_one not on a closed way but for a player's bot; a second death in a row at a corpse in deadly
    // ground does not rise where the way is open but for a player's bot
    counterexamples = 0;
    int rises = 0;
    int closedRises = 0;
    int holdsRises = 0;
    int dangerRises = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        DeadFacts facts = RandomDeadFacts(generator);
        TowardRise(facts, generator);
        if (generator.Next() % 4 == 0)
            BesideOneAtDangerEnd(facts, generator);  // AS.64: rises at the body to judge
        DeadStep const step = NextOfDead(facts);
        if (step.act != DeadAct::Rise)
            continue;
        ++rises;
        bool const closed = ClosedWay(facts);
        bool reason = false;
        // AW50 (after AW50e): clear with the own place clear, in view and with room, or at the point and the point
        // clear; reached_one and reached_holds after the wait at the point by the way's test on its answer, with no
        // own-place term
        bool const afterWait = facts.unclearSeconds >= UNCLEAR_WAIT_SECONDS;
        if (step.reason == DeadReason::Clear)
            reason = (facts.own.clear && facts.own.inView && facts.own.clearance >= COMFORT_YARDS) ||
                     (facts.atBest && facts.best.found && facts.best.clear);
        else if (step.reason == DeadReason::ReachedOne)
            reason = afterWait && facts.atBest && facts.best.found && RisesAt(facts.best.answer, true, facts.worth) &&
                     (!closed || facts.ownedByPlayer);
        else if (step.reason == DeadReason::ReachedHolds)
        {
            reason = closed && !facts.ownedByPlayer && afterWait && facts.atBest && facts.best.found &&
                     RisesAt(facts.best.answer, true, facts.worth);
            ++holdsRises;
        }
        else if (step.reason == DeadReason::GraveDanger)
        {
            // AS.64 (P5 restated): only on the danger closure alone, past the danger wait, at the point, at a first
            // death in a row, where the bot outlives its rise
            reason = closed && facts.graveGround == Ground::Deadly && !facts.graveWithoutHealer &&
                     !facts.ownedByPlayer && facts.unclearSeconds >= GRAVE_DANGER_WAIT_SECONDS && facts.atBest &&
                     BodyChosen(facts);
            ++dangerRises;
        }
        else if (step.reason == DeadReason::Leader)
            reason = facts.atLeader;
        // GC6 (GR.24): with a living leader at the body the rows send no ghost to the healer. Where a player the bot
        // keeps away from reaches the point (WP61), it rises there by another reason than the leader
        bool const atLeader = facts.leaderAtCorpse && (step.reason == DeadReason::Leader || facts.best.playerReaches);
        bool const deadlyRow =
            facts.deathsInRow >= ROW_DEADLY_AT && facts.corpseGround == Ground::Deadly && !facts.ownedByPlayer;
        bool const allowed = reason && facts.reclaimHere && !facts.leaderDown &&
                             (facts.deathsInRow < ROW_HEALER_AT || facts.ownedByPlayer || closed || atLeader) &&
                             (!deadlyRow || closed || atLeader);
        counterexamples += !allowed;
        closedRises += closed && facts.deathsInRow >= ROW_HEALER_AT && !facts.ownedByPlayer;
    }
    std::printf("AW8 reading: P5 judged %d rises, %d of a third death or more on a closed way, %d reached_holds\n",
                rises, closedRises, holdsRises);
    Check(rises > INVARIANT_CASES / 100, "P5: the generated facts give rises to judge");
    Check(closedRises > INVARIANT_CASES / 1000, "P5: rises of a closed healer's way to judge");
    Check(holdsRises > 0, "P5: rises where the bot holds on a closed way to judge");
    std::printf("AS.64 reading: P5 judged %d rises at the body at the danger wait's end\n", dangerRises);
    Check(dangerRises > 0, "P5 (AS.64): rises at the body at the danger wait's end to judge");
    ReportDead("P5 rise-allowed", INVARIANT_CASES, counterexamples, SEED);

    // P6 Facts only: the same facts give the same step; at the same unclear clock (AW50: no precondition on the best,
    // the clock does not go back) a worse own place or best point never turns another step into Rise
    counterexamples = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        DeadFacts facts = RandomDeadFacts(generator);
        TowardRise(facts, generator);
        DeadStep const step = NextOfDead(facts);
        counterexamples += !(NextOfDead(facts) == step);
        DeadFacts worse = facts;
        std::uint32_t const which = generator.Next() % 3;
        if (which != 1)
            worse.own = OneMoreReaching(worse.own, generator);
        if (which != 0 && worse.best.found)
        {
            worse.best.answer = OneMoreReaching(worse.best.answer, generator);
            worse.best.answer.inView = true;
            worse.best.clear = false;
        }
        counterexamples += step.act != DeadAct::Rise && NextOfDead(worse).act == DeadAct::Rise;
    }
    ReportDead("P6 facts-only", INVARIANT_CASES, counterexamples, SEED);

    // P10 A closed healer's way (AW30b; AW38a: either closure, a grave without a healer or a grave in deadly ground):
    // with the corpse here, before the bound, no step of the healer's way but the wait at the grave of a walk that
    // could not start where the grave had no healer; the row, the healer once chosen and the
    // corpse's ground change nothing; on the danger closure alone a walk that could not start waits where it is
    // (no_path). The closed way's wait (no_healer where the grave had no healer, grave_danger on the danger closure
    // alone) exactly where line 8 of the open way would choose the healer and the bot does not hold the best point
    // (the closed way's wider rise; a player's bot keeps reached_one's test): the same facts with the way open, the
    // healer not chosen, a first death, no hold for the healer and no failed walk
    counterexamples = 0;
    int closedWaits = 0;
    std::array<int, 3> closures{};
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        DeadFacts facts = RandomDeadFacts(generator);
        TowardRise(facts, generator);
        PastLineOne(facts);
        facts.ghostSeconds %= GHOST_BOUND_SECONDS;
        facts.corpseHere = true;
        std::uint32_t const closure = generator.Next() % 3;  // 0 no healer, 1 deadly ground, 2 both
        ++closures[closure];
        facts.graveWithoutHealer = closure != 1;
        facts.graveGround = closure != 0 ? Ground::Deadly : static_cast<Ground>(generator.Next() % 2);
        facts.dangerHealer = false;  // AS.64: the healer kept from the danger wait's end is P24's
        // AS.64 (P10 restated): on the danger closure alone past the danger wait the body or the healer (P23), so the
        // row decides there and the closed way's wait is over
        bool const pastDangerWait = closure == 1 && facts.unclearSeconds >= GRAVE_DANGER_WAIT_SECONDS;
        DeadStep const step = NextOfDead(facts);
        // AW50 (P10 restated): where no way is left the bound's steps (P18)
        if (NoWayLeft(facts))
        {
            counterexamples +=
                step.reason != DeadReason::NoWay && !(step == DeadStep{DeadAct::WaitGrave, DeadReason::Seen});
            continue;
        }
        // AW50 (P10 restated, Addendum 3): the wait at the grave only within the reclaim's reach, but a player's bot's
        bool const graveWait = step == DeadStep{DeadAct::WaitGrave, DeadReason::NoHealer} && WalkFailed(facts) &&
                               facts.graveWithoutHealer && (facts.reclaimHere || facts.ownedByPlayer);
        counterexamples += (HealerWay(step.act) || Revives(step.act)) && !graveWait &&
                           !(pastDangerWait && DangerHealerStep(facts, step));
        counterexamples += closure == 1 && WalkFailed(facts) && !(step == DeadStep{DeadAct::Wait, DeadReason::NoPath});
        DeadFacts other = facts;
        other.healerChosen = !facts.healerChosen;
        other.deathsInRow = 1 + generator.Next() % (ROW_HEALER_AT + 3);
        other.corpseGround = static_cast<Ground>(generator.Next() % 3);
        counterexamples += !pastDangerWait && !(NextOfDead(other) == step);
        DeadReason const waitWord = facts.graveWithoutHealer ? DeadReason::NoHealer : DeadReason::GraveDanger;
        DeadReason const otherWord = facts.graveWithoutHealer ? DeadReason::GraveDanger : DeadReason::NoHealer;
        bool const closedWait = step == DeadStep{DeadAct::Wait, waitWord};
        counterexamples += step == DeadStep{DeadAct::Wait, otherWord};
        closedWaits += closedWait;
        if (WalkFailed(facts) || pastDangerWait)
        {
            counterexamples += closedWait;
            continue;
        }
        DeadFacts open = facts;
        open.graveWithoutHealer = false;
        open.graveGround = Ground::Quiet;
        open.healerChosen = false;
        open.deathsInRow = 1;
        bool const holds = !facts.ownedByPlayer && facts.best.found && TakeableAtRise(facts.best.answer, facts.worth);
        counterexamples += closedWait != (HealerWay(NextOfDead(open).act) && !holds);
    }
    // Without a corpse on this map neither closure nor the corpse's ground changes a step, whatever the other facts
    // (the healer's way stays the ghost's only one, X1): drawn after the cases above, so their readings stay
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        DeadFacts facts = RandomDeadFacts(generator);
        facts.corpseHere = false;
        DeadFacts open = facts;
        facts.graveWithoutHealer = true;
        facts.graveGround = Ground::Deadly;
        facts.corpseGround = Ground::Deadly;
        open.graveWithoutHealer = false;
        open.graveGround = Ground::Quiet;
        open.corpseGround = Ground::Quiet;
        counterexamples += !(NextOfDead(facts) == NextOfDead(open));
    }
    std::printf("AW30b reading: P10 waited (no_healer or grave_danger) in %d cases; closures %d %d %d\n", closedWaits,
                closures[0], closures[1], closures[2]);
    Check(closedWaits > INVARIANT_CASES / 100, "P10: the generated facts give waits of a closed way to judge");
    Check(closures[0] > INVARIANT_CASES / 4 && closures[1] > INVARIANT_CASES / 4 && closures[2] > INVARIANT_CASES / 4,
          "P10: each closure judged");
    ReportDead("P10 healer-closed", INVARIANT_CASES, counterexamples, SEED);

    // P11 A stalled walk ends (AW33b): runs of one-second steps over facts drawn once per run and anew now and then (a
    // new target), the memo carried as the caller carries it, the walk's watch kept as Awareness::NextOfDead and
    // WalkStalled keep it (a walk updates it, a stall is reported as the walk's failure and the rule asked again, a
    // step that does not walk pauses it). A ghost that stands (within 2 yd) holds no walk of one kind on one draw for
    // more than WALK_PROGRESS_SECONDS plus one step; a ghost that walks at 1.5 yd/s or faster is never stalled
    counterexamples = 0;
    int stalls = 0;
    int walking = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        bool const walks = generator.Next() % 2 == 0;
        float const speed = generator.Range(1.5f, 10.0f);
        float const from = generator.Range(0.0f, 6.2832f);
        float const far = generator.Range(70.0f, 600.0f);
        float gx = far * std::cos(from);  // the ghost; the corpse at 0, 0
        float gy = far * std::sin(from);
        float const graveX = generator.Range(-600.0f, 600.0f);
        float const graveY = generator.Range(-600.0f, 600.0f);
        float const leaderX = generator.Range(-30.0f, 30.0f);
        float const leaderY = generator.Range(-30.0f, 30.0f);
        DeadFacts drawn = RandomDeadFacts(generator);
        PastLineOne(drawn);
        std::uint32_t seconds = generator.Next() % (GHOST_BOUND_SECONDS - 200);
        bool chosen = false;
        WalkWatch watch;
        WalkKind heldKind = WalkKind::None;
        std::uint32_t heldSteps = 0;
        bool ended = false;
        for (int t = 0; t < 200 && !ended; ++t, ++seconds)
        {
            std::uint32_t const nowMs = 1 + seconds * 1000;
            if (generator.Next() % 40 == 0)
            {
                drawn = RandomDeadFacts(generator);
                PastLineOne(drawn);
                heldKind = WalkKind::None;
            }
            DeadFacts facts = drawn;
            facts.ghostSeconds = seconds;
            facts.healerChosen = chosen;
            facts.corpseWalkFailed = false;
            facts.graveWalkFailed = false;
            DeadStep step = NextOfDead(facts);
            float tx = 0.0f;
            float ty = 0.0f;
            WalkKind kind = WalkKind::None;
            for (int ask = 0; ask < 3 && WalkOfDead(step.act); ++ask)
            {
                kind = step.act == DeadAct::WalkGrave ? WalkKind::Grave : WalkKind::Corpse;
                tx = step.act == DeadAct::WalkGrave                                        ? graveX
                     : step.act == DeadAct::WalkCorpse                                     ? 0.0f
                     : step.act == DeadAct::WalkPoint && step.reason == DeadReason::Leader ? leaderX
                                                                                           : facts.best.x;
                ty = step.act == DeadAct::WalkGrave                                        ? graveY
                     : step.act == DeadAct::WalkCorpse                                     ? 0.0f
                     : step.act == DeadAct::WalkPoint && step.reason == DeadReason::Leader ? leaderY
                                                                                           : facts.best.y;
                watch = WatchWalk(watch, kind, tx, ty, PlanarDistance(gx, gy, tx, ty), nowMs);
                if (!WalkStalled(watch, nowMs))
                    break;
                ++stalls;
                counterexamples += walks;  // a ghost that comes nearer is never stalled
                (kind == WalkKind::Grave ? facts.graveWalkFailed : facts.corpseWalkFailed) = true;
                step = NextOfDead(facts);
            }
            chosen = chosen || ChoosesHealer(step);
            if (!WalkOfDead(step.act))
            {
                watch = WatchPause(watch, nowMs);
                ended = Revives(step.act) || step.act == DeadAct::Rise || step.act == DeadAct::TeleportGrave;
                continue;
            }
            // The walk carried out: a standing ghost on one draw holds it at most WALK_PROGRESS_SECONDS + 1 steps
            heldSteps = kind == heldKind ? heldSteps + 1 : 1;
            heldKind = kind;
            counterexamples += !walks && heldSteps > WALK_PROGRESS_SECONDS + 1;
            float const yards = PlanarDistance(gx, gy, tx, ty);
            if (walks)
            {
                ++walking;
                float const stepYards = std::min(speed, std::max(0.0f, yards - 1.0f));
                if (yards > 0.0f)
                {
                    gx += (tx - gx) / yards * stepYards;
                    gy += (ty - gy) / yards * stepYards;
                }
            }
            else
            {
                gx += generator.Range(-1.0f, 1.0f);
                gy += generator.Range(-1.0f, 1.0f);
                gx = std::clamp(gx, far * std::cos(from) - 2.0f, far * std::cos(from) + 2.0f);
                gy = std::clamp(gy, far * std::sin(from) - 2.0f, far * std::sin(from) + 2.0f);
            }
        }
    }
    std::printf("AW33b reading: P11 reported %d stalls, %d steps walked\n", stalls, walking);
    Check(stalls > INVARIANT_CASES / 10, "P11: the standing ghosts' walks stall");
    Check(walking > INVARIANT_CASES * 10, "P11: the walking ghosts walk");
    ReportDead("P11 stalled-walk-ends", INVARIANT_CASES, counterexamples, SEED);

    // P12 The revive at the grave is at its point (AW33b): over any facts HealerRevive and ReviveGrave imply
    // atGravePoint; the same facts off the point (a ghost in sight of the grave or farther) never revive at the grave
    counterexamples = 0;
    int graveRevives = 0;
    int offPoint = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        DeadFacts facts = RandomDeadFacts(generator);
        if (generator.Next() % 2)
            PastLineOne(facts);
        DeadStep const step = NextOfDead(facts);
        bool const atGraveRevive = step.act == DeadAct::HealerRevive || step.act == DeadAct::ReviveGrave;
        graveRevives += atGraveRevive;
        counterexamples += atGraveRevive && !facts.atGravePoint;
        DeadFacts off = facts;
        off.atGravePoint = false;
        DeadStep const offStep = NextOfDead(off);
        offPoint += HealerWay(offStep.act) || offStep.act == DeadAct::TeleportGrave;
        counterexamples += offStep.act == DeadAct::HealerRevive || offStep.act == DeadAct::ReviveGrave;
    }
    std::printf("AW33b reading: P12 judged %d revives at the grave, %d steps off its point\n", graveRevives, offPoint);
    Check(graveRevives > INVARIANT_CASES / 20, "P12: the generated facts give revives at the grave to judge");
    Check(offPoint > INVARIANT_CASES / 20, "P12: the generated facts give steps off the grave's point");
    ReportDead("P12 revive-at-point", INVARIANT_CASES, counterexamples, SEED);

    // P13 No healer's rise into deadly ground (AW38a): with a corpse on this map and before the bound, a grave in
    // deadly ground gives no WalkGrave, TeleportGrave, HealerRevive or ReviveGrave, and no WaitGrave but AW30b's
    // (no_healer, for a corpse walk that could not start where the grave had no healer)
    counterexamples = 0;
    int dangerSteps = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        DeadFacts facts = RandomDeadFacts(generator);
        if (generator.Next() % 2)
            TowardRise(facts, generator);
        PastLineOne(facts);
        facts.ghostSeconds %= GHOST_BOUND_SECONDS;
        facts.corpseHere = true;
        facts.graveGround = Ground::Deadly;
        facts.dangerHealer = facts.healerChosen && generator.Next() % 2;  // AS.64: the healer kept from that end
        DeadStep const step = NextOfDead(facts);
        // AW50 (P13 restated, Addendum 3): AW30b's wait only within the reclaim's reach, but a player's bot's
        bool const aw30b = step == DeadStep{DeadAct::WaitGrave, DeadReason::NoHealer} && facts.graveWithoutHealer &&
                           WalkFailed(facts) && (facts.reclaimHere || facts.ownedByPlayer);
        // AW50 (P13 restated): no way left takes the bound's steps, to the bound's grave the caller chooses
        if (NoWayLeft(facts))
            continue;
        // AS.64 (P13 restated): a healer's step into deadly ground only with grave_danger, where the healer was taken
        // at the danger wait's end or that wait is over and the body is not chosen
        bool const danger = DangerHealerStep(facts, step);
        dangerSteps += danger;
        counterexamples += (step.act == DeadAct::WalkGrave || step.act == DeadAct::TeleportGrave ||
                            step.act == DeadAct::HealerRevive || step.act == DeadAct::ReviveGrave ||
                            (step.act == DeadAct::WaitGrave && !aw30b)) &&
                           !danger;
    }
    std::printf("AS.64 reading: P13 %d healer's steps of the danger wait's end\n", dangerSteps);
    Check(dangerSteps > INVARIANT_CASES / 100, "P13 (AS.64): healer's steps of the danger wait's end to judge");
    ReportDead("P13 no-rise-into-deadly-ground", INVARIANT_CASES, counterexamples, SEED);

    // P14 The rule is total over the grounds (AW38a): P1 (the bound is total) and P3 (the wait ends) for each of the
    // nine pairs of grounds, a ninth of the cases each; P2 drew a pair per run, and every run of every pair ended
    counterexamples = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        DeadFacts facts = RandomDeadFacts(generator);
        PastLineOne(facts);
        facts.corpseGround = static_cast<Ground>(i % 3);
        facts.graveGround = static_cast<Ground>(i / 3 % 3);
        DeadFacts bound = facts;
        bound.ghostSeconds = GHOST_BOUND_SECONDS + (generator.Next() % 4 == 0 ? 0 : generator.Next() % 3600);
        DeadStep const boundStep = NextOfDead(bound);
        bool const ends = Revives(boundStep.act) || boundStep.act == DeadAct::TeleportGrave;
        counterexamples += !ends || (bound.atGravePoint && boundStep.act == DeadAct::TeleportGrave);
        DeadFacts waited = facts;
        if (waited.best.clear)
        {
            waited.best.answer = OneMoreReaching(waited.best.answer, generator);
            waited.best.answer.inView = true;
            waited.best.clear = false;
        }
        waited.ownedByPlayer = false;
        waited.unclearSeconds = UNCLEAR_WAIT_SECONDS + (generator.Next() % 4 == 0 ? 0 : generator.Next() % 600);
        counterexamples +=
            NextOfDead(waited) == DeadStep{DeadAct::Wait, DeadReason::NoClearPoint} && !waited.winnerRises;
    }
    for (std::size_t pair = 0; pair < pairRuns.size(); ++pair)
        counterexamples += pairRuns[pair] < INVARIANT_CASES / 20 || pairUnended[pair] > 0;
    ReportDead("P14 total-over-grounds", INVARIANT_CASES, counterexamples, SEED);

    // P15 Quiet grounds change nothing (AW38a): with both grounds Quiet and no grave without a healer, every step is
    // the step of the rule before AW38a (NextOfDeadBefore38a), over generated facts, half of them toward a rise; with
    // a grave without a healer and both grounds Quiet the rule differs only where line 8's wider test on the closed
    // way applies (not a player's bot, a best point it holds at)
    counterexamples = 0;
    int widened = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        DeadFacts facts = RandomDeadFacts(generator);
        TowardRise(facts, generator);
        if (generator.Next() % 2)
            PastLineOne(facts);
        facts.corpseGround = Ground::Quiet;
        facts.graveGround = Ground::Quiet;
        facts.best.onlyPlayers = facts.best.playerReaches = false;  // WP61 came after
        DeadFacts quiet = facts;
        quiet.graveWithoutHealer = false;
        counterexamples += !(NextOfDead(quiet) == NextOfDeadBefore38a(quiet));
        DeadStep const now = NextOfDead(facts);
        DeadStep const before = NextOfDeadBefore38a(facts);
        // AW50 (after AW50e): the point's answer by the closed way's test, at the point and off it
        bool const wider = !facts.ownedByPlayer && facts.best.found &&
                           (facts.best.clear || TakeableAtRise(facts.best.answer, facts.worth));
        widened += !(now == before);
        counterexamples += !(now == before) && !(ClosedWay(facts) && wider) && !NoWayLeft(facts);
    }
    std::printf("AW38a reading: P15 the closed way's wider rise changed %d steps of a grave without a healer\n",
                widened);
    ReportDead("P15 quiet-grounds-change-nothing", INVARIANT_CASES, counterexamples, SEED);

    // P16 The corpse's ground only chooses the healer (AW38a): a worse corpseGround, all else equal, changes a step
    // only into a step of the healer's way
    counterexamples = 0;
    int chosenByGround = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        DeadFacts facts = RandomDeadFacts(generator);
        TowardRise(facts, generator);
        if (generator.Next() % 2)
            PastLineOne(facts);
        int const from = static_cast<int>(generator.Next() % 2);
        facts.corpseGround = static_cast<Ground>(from);
        DeadFacts worse = facts;
        worse.corpseGround = static_cast<Ground>(from + 1 + static_cast<int>(generator.Next() % (2 - from)));
        DeadStep const step = NextOfDead(facts);
        DeadStep const worseStep = NextOfDead(worse);
        bool const changed = !(step == worseStep);
        chosenByGround += changed;
        counterexamples += changed && !HealerWay(worseStep.act);
    }
    std::printf("AW38a reading: P16 a worse corpse ground chose the healer in %d cases\n", chosenByGround);
    Check(chosenByGround > INVARIANT_CASES / 100, "P16: the generated facts give steps the corpse's ground changes");
    ReportDead("P16 corpse-ground-only-healer", INVARIANT_CASES, counterexamples, SEED);

    // AS.64. P23 The danger wait ends: past lines 1 to 7 on a way the grave's deadly ground alone closed (the corpse
    // here, not a player's bot, no hold, no failed walk, no winnerRises, the look around made, within
    // GHOST_LOOK_YARDS), no Wait (grave_danger) at or after GRAVE_DANGER_WAIT_SECONDS on its clock. The choice is
    // total: the body (Rise at the point, else the walk to it, grave_danger) exactly when its test holds
    // (BodyChosen), else the healer's step named grave_danger
    counterexamples = 0;
    int bodies = 0;
    int healers = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        DeadFacts facts = RandomDeadFacts(generator);
        PastLineOne(facts);
        facts.ghostSeconds %= GHOST_BOUND_SECONDS;
        facts.corpseHere = true;
        facts.corpseYards = generator.Range(0.0f, GHOST_LOOK_YARDS);
        facts.graveGround = Ground::Deadly;
        facts.graveWithoutHealer = false;
        facts.ownedByPlayer = false;
        facts.leaderAtCorpse = false;
        facts.leaderDown = false;  // its wait is a named case's (dead 8 closed)
        facts.corpseWalkFailed = false;
        facts.boundTaken = false;
        facts.winnerRises = false;
        facts.dangerHealer = false;
        facts.lookedAround = true;
        // WP61: the players' wait is TestGhostBesidePlayers'
        facts.best.onlyPlayers = facts.best.playerReaches = false;
        if (facts.atBest)
            facts.reclaimHere = true;
        facts.unclearSeconds = GRAVE_DANGER_WAIT_SECONDS + (generator.Next() % 4 == 0 ? 0 : generator.Next() % 600);
        if (generator.Next() % 2)
            BesideOneAtDangerEnd(facts, generator);
        DeadStep const step = NextOfDead(facts);
        // Lines 7 and the wait's own line 8 come first (a clear point, a rise within the rise's line)
        if (step.reason == DeadReason::Clear || step.reason == DeadReason::ReachedHolds)
            continue;
        counterexamples += step == DeadStep{DeadAct::Wait, DeadReason::GraveDanger};
        bool const atPoint = facts.atBest && facts.best.found;
        DeadStep const body = DeadStep{atPoint ? DeadAct::Rise : DeadAct::WalkPoint, DeadReason::GraveDanger};
        bool const isBody = step == body;
        bool const isHealer = step == HealerWayStep(facts, DeadReason::GraveDanger);
        counterexamples += BodyChosen(facts) ? !isBody : !isHealer;
        bodies += isBody;
        healers += isHealer;
    }
    std::printf("AS.64 reading: P23 %d bodies, %d healers at the danger wait's end\n", bodies, healers);
    Check(bodies > INVARIANT_CASES / 50 && healers > INVARIANT_CASES / 50, "P23: both choices judged");
    ReportDead("P23 the-danger-wait-ends", INVARIANT_CASES, counterexamples, SEED);

    // P24 The healer kept: with dangerHealer, the corpse here and the grave's ground deadly, before the bound and with
    // a way left, only the healer's way steps named grave_danger, whatever else the facts say
    counterexamples = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        DeadFacts facts = RandomDeadFacts(generator);
        PastLineOne(facts);
        facts.ghostSeconds %= GHOST_BOUND_SECONDS;
        facts.corpseHere = true;
        facts.graveGround = Ground::Deadly;
        facts.healerChosen = true;
        facts.dangerHealer = true;
        facts.boundTaken = false;
        if (NoWayLeft(facts))
            continue;
        counterexamples += !(NextOfDead(facts) == HealerWayStep(facts, DeadReason::GraveDanger));
    }
    ReportDead("P24 the-healer-kept", INVARIANT_CASES, counterexamples, SEED);

    // AW50 (INTERFACE.md §3.4, AW50; R-AW50-design.md, Proof obligations).
    // P17 The ghost keeps its point: runs of one-second looks by the corpse (at 0 0, within GHOST_LOOK_YARDS), the
    // search's winner (a candidate within the search's radius, some candidates unseen), the kept point's answer, the
    // own place and the arrival drawn anew each look, the clock, the kept point and the look around applied as the
    // caller applies them (Addendum 3: the clock as it stands before the look, LooksAround, KeepPoint, UnclearStart on
    // the kept point, WinnerRises). Each change of the point is one MovesOn's three conditions allow (kept
    // POINT_HOLD_SECONDS, no rise at the kept point now, a rise at the winner; Addendum 3: no room term) and a kept
    // point is never lost. Line 8 walks to the corpse only while the death has not looked around,
    // never after its first step other than that walk. From that step on (its own walk not counted) every walk start
    // counts, to the corpse or to a point (a walk step whose target lies more than ARRIVE_YARDS from the last walk
    // step's): at most 1 + seconds / POINT_HOLD_SECONDS, each at most 2 (RISE_YARDS - ARRIVE_YARDS) from the last
    // target. P1 to P16 above judge any best, the kept point included
    counterexamples = 0;
    int pointChanges = 0;
    int walksAfterStart = 0;
    int lookWalks = 0;
    float const searchYards = RISE_YARDS - ARRIVE_YARDS;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        bool const closedGrave = generator.Next() % 3 == 0;
        bool const owned = generator.Next() % 8 == 0;
        std::uint32_t const baseMs = 1 + generator.Next() % 100000;
        SafePoint kept;
        std::uint32_t keptMs = 0;
        std::uint32_t unclearStartMs = 0;
        bool lookedAround = false;
        bool started = false;  // line 8 gave its first step other than its walk to the corpse
        std::uint32_t startMs = 0;
        bool targetKnown = false;  // the last walk step's target
        float targetX = 0.0f;
        float targetY = 0.0f;
        int walks = 0;
        for (std::uint32_t look = 0; look < 120; ++look)
        {
            std::uint32_t const nowMs = baseMs + look * 1000;
            SafePoint searched = RandomBest(generator);
            if (searched.found)
            {
                float const r = generator.Range(0.0f, searchYards);
                float const a = generator.Range(0.0f, 6.2831853f);
                searched.x = r * std::cos(a);
                searched.y = r * std::sin(a);
            }
            bool const afterWait =
                unclearStartMs && (nowMs - unclearStartMs) / 1000 >= UNCLEAR_WAIT_SECONDS;  // before this look
            DeadFacts facts = RandomDeadFacts(generator);
            PastLineOne(facts);
            facts.ghostSeconds = look;
            facts.corpseHere = true;
            facts.corpseYards = generator.Range(0.0f, GHOST_LOOK_YARDS);
            facts.reclaimHere = generator.Next() % 4 != 0;
            facts.deathsInRow = 1;
            facts.ownedByPlayer = owned;
            facts.leaderAtCorpse = false;
            facts.healerChosen = false;
            facts.corpseWalkFailed = false;
            facts.graveWithoutHealer = closedGrave;
            facts.graveGround = Ground::Quiet;
            facts.corpseGround = Ground::Quiet;
            lookedAround = LooksAround(lookedAround, searched, kept.found, facts.corpseYards);
            facts.lookedAround = lookedAround;
            if (kept.found)
                kept.answer = RandomAnswer(generator);
            SafePoint const before = kept;
            std::uint32_t const beforeMs = keptMs;
            SafePoint const best = KeepPoint(kept, keptMs, searched, nowMs, afterWait, facts.worth);
            bool const changed = best.found && (!before.found || best.x != before.x || best.y != before.y);
            counterexamples += before.found && !best.found;
            if (changed && before.found)
            {
                ++pointChanges;
                auto const rises = [&](PointAnswer const& answer)
                { return answer.inView && (answer.clear || (afterWait && TakeableAtRise(answer, facts.worth))); };
                bool const held = (nowMs - beforeMs) / 1000 >= POINT_HOLD_SECONDS;
                counterexamples += !held || rises(before.answer) || !rises(searched.answer);
            }
            kept = best;
            unclearStartMs = UnclearStart(unclearStartMs, best, nowMs);
            facts.unclearSeconds = unclearStartMs ? (nowMs - unclearStartMs) / 1000 : 0;
            facts.winnerRises = WinnerRises(searched, afterWait, facts.worth);
            facts.best = best;
            facts.atBest = best.found && generator.Next() % 2;
            // After AW50e a ghost at its point out of the reclaim's reach has a failed walk (line 3), which these runs
            // leave out as they leave out corpseWalkFailed: every candidate lies within the reclaim's reach
            if (facts.atBest)
                facts.reclaimHere = true;
            DeadStep const step = NextOfDead(facts);
            // In these runs lines 1 to 6 give nothing: line 7 takes a clear best and (Addendum 3) off the point an own
            // place with room (Rise, or Wait leader_down under a dead leader), line 8 every other look
            bool const ownFirst = !facts.atBest && facts.reclaimHere && facts.own.clear && facts.own.inView &&
                                  facts.own.clearance >= COMFORT_YARDS;
            bool const lineEight = !(best.found && best.clear) && !ownFirst;
            bool const lookWalk = step.act == DeadAct::WalkCorpse && step.reason == DeadReason::NoClearPoint;
            lookWalks += lookWalk;
            counterexamples += lookWalk && (lookedAround || started);
            if (step.act == DeadAct::WalkPoint || step.act == DeadAct::WalkCorpse)
            {
                float const toX = step.act == DeadAct::WalkCorpse ? 0.0f : best.x;
                float const toY = step.act == DeadAct::WalkCorpse ? 0.0f : best.y;
                if (started && (!targetKnown || PlanarDistance(targetX, targetY, toX, toY) > ARRIVE_YARDS))
                {
                    ++walks;
                    ++walksAfterStart;
                    counterexamples += targetKnown && PlanarDistance(targetX, targetY, toX, toY) > 2.0f * searchYards;
                    counterexamples += walks > static_cast<int>(1 + (nowMs - startMs) / 1000 / POINT_HOLD_SECONDS);
                }
                targetKnown = true;
                targetX = toX;
                targetY = toY;
            }
            else if (step.act == DeadAct::Wait && facts.atBest)
            {
                // The ghost waits at the best point: it stands there, as after a walk to it
                targetKnown = true;
                targetX = best.x;
                targetY = best.y;
            }
            if (!started && lineEight && !lookWalk)
            {
                started = true;
                startMs = nowMs;
            }
        }
    }
    std::printf(
        "AW50 reading: P17 %d point changes, %d walks to the corpse to look around, %d walk starts after line "
        "8's first other step\n",
        pointChanges, lookWalks, walksAfterStart);
    Check(pointChanges > INVARIANT_CASES / 10, "P17: the generated looks change the kept point");
    Check(lookWalks > INVARIANT_CASES / 10, "P17: the generated looks walk to the corpse to look around");
    Check(walksAfterStart > INVARIANT_CASES / 10, "P17: the generated looks walk after line 8's first step");
    ReportDead("P17 keeps-its-point", INVARIANT_CASES, counterexamples, SEED);

    // P20 At the point, no walk to it (AW50, after AW50e): generated facts that reach line 7 or 8 (a released ghost
    // before the bound, its corpse here within GHOST_LOOK_YARDS, no hold, no leader at the corpse, no healer chosen, no
    // bound taken, no walk failed, a first death; the open way or a closed one), at the kept point (atBest), its best
    // filled as the caller fills it (clear only while clear and in view). The step is never WalkPoint. With the reclaim
    // and RisesAt(best.answer) it is Rise (Wait leader_down under a dead leader) unless line 8 first looks from the
    // corpse; without the reclaim it is line 3's step for a failed walk (the same facts with corpseWalkFailed)
    counterexamples = 0;
    int atPointRises = 0;
    int atPointFailed = 0;
    int atPointLooks = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        DeadFacts facts = RandomDeadFacts(generator);
        PastLineOne(facts);
        facts.ghostSeconds %= GHOST_BOUND_SECONDS;
        facts.corpseHere = true;
        facts.corpseYards = generator.Range(0.0f, GHOST_LOOK_YARDS);
        facts.deathsInRow = 1;
        facts.leaderAtCorpse = false;
        facts.healerChosen = false;
        facts.boundTaken = false;
        facts.corpseWalkFailed = false;
        facts.corpseGround = Ground::Quiet;
        facts.best.found = true;
        facts.best.clear = facts.best.answer.clear && facts.best.answer.inView;
        facts.atBest = true;
        bool const afterWait = facts.unclearSeconds >= UNCLEAR_WAIT_SECONDS;
        DeadStep const step = NextOfDead(facts);
        counterexamples += step.act == DeadAct::WalkPoint;
        if (!facts.reclaimHere)
        {
            DeadFacts failed = facts;
            failed.corpseWalkFailed = true;
            failed.atBest = false;
            counterexamples += !(step == NextOfDead(failed));
            ++atPointFailed;
            continue;
        }
        if (!RisesAt(facts.best.answer, afterWait, facts.worth))
            continue;
        bool const look = step.act == DeadAct::WalkCorpse && step.reason == DeadReason::NoClearPoint &&
                          !facts.best.clear && facts.best.unseen > 0 && !facts.lookedAround;
        atPointLooks += look;
        atPointRises += !look;
        counterexamples += !look && step.act != (facts.leaderDown ? DeadAct::Wait : DeadAct::Rise);
    }
    std::printf("AW50 reading: P20 %d rises at the point, %d looks from the corpse first, %d failed walks there\n",
                atPointRises, atPointLooks, atPointFailed);
    Check(atPointRises > INVARIANT_CASES / 10, "P20: the generated facts give rises at the point to judge");
    Check(atPointFailed > INVARIANT_CASES / 10, "P20: the generated facts stand at the point out of the reclaim");
    ReportDead("P20 at-the-point-no-walk", INVARIANT_CASES, counterexamples, SEED);

    // P18 No way, no wait: before the bound, with no way left (a closure, a corpse walk that cannot start beyond
    // GHOST_LOOK_YARDS, not a player's bot; judged here from the facts) or the
    // bound taken, the step is BoundStep's with no_way, or WaitGrave (seen) for a teleport a player would see; without
    // either no step names no_way. P2's runs ended such deaths within 2 unseen steps (above)
    counterexamples = 0;
    int noWaySteps = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        DeadFacts facts = RandomDeadFacts(generator);
        PastLineOne(facts);
        facts.ghostSeconds %= GHOST_BOUND_SECONDS;
        if (generator.Next() % 2)
        {
            facts.corpseHere = true;
            facts.graveWithoutHealer = generator.Next() % 2;
            facts.graveGround = facts.graveWithoutHealer ? static_cast<Ground>(generator.Next() % 3) : Ground::Deadly;
            facts.corpseWalkFailed = generator.Next() % 8 != 0;
            facts.corpseYards = generator.Range(GHOST_LOOK_YARDS - 5.0f, 200.0f);
            facts.ownedByPlayer = generator.Next() % 8 == 0;
        }
        else
            facts.boundTaken = generator.Next() % 2;
        // AW50 (Addendum 3): out of the reclaim's reach, no longer beyond GHOST_LOOK_YARDS
        bool const noWay = facts.corpseHere && (facts.graveWithoutHealer || facts.graveGround == Ground::Deadly) &&
                           WalkFailed(facts) && !facts.reclaimHere && !facts.ownedByPlayer;
        DeadStep const step = NextOfDead(facts);
        if (noWay || facts.boundTaken)
        {
            ++noWaySteps;
            DeadStep bound = BoundStep(facts, DeadReason::NoWay);
            if (bound.act == DeadAct::TeleportGrave && facts.teleportSeen)
                bound = {DeadAct::WaitGrave, DeadReason::Seen};
            counterexamples += !(step == bound);
        }
        else
            counterexamples += step.reason == DeadReason::NoWay;
    }
    Check(noWaySteps > INVARIANT_CASES / 4, "P18: the generated facts leave no way");
    ReportDead("P18 no-way-no-wait", INVARIANT_CASES, counterexamples, SEED);

    // P19 The clock does not go back: over runs of looks (a clear winner, a winner that is not clear, nothing found, a
    // search out of tests, drawn anew each look) the unclear seconds as the caller computes them are 0 until the first
    // look without a clear point and the time since that look afterwards. AW50 (P19 restated, Addendum 3): the drawn
    // point is the kept point as the caller fills it (found and clear as kept, the search's outOfTests)
    counterexamples = 0;
    int clearAfterStart = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        std::uint32_t const baseMs = 1 + generator.Next() % 100000;
        std::uint32_t startMs = 0;
        std::int64_t firstMs = -1;
        for (std::uint32_t look = 0; look < 60; ++look)
        {
            std::uint32_t const nowMs = baseMs + look * 1000 + generator.Next() % 1000;
            SafePoint best;
            best.found = generator.Next() % 4 != 0;
            best.clear = best.found && generator.Next() % 2;
            best.outOfTests = generator.Next() % 3 == 0;
            startMs = UnclearStart(startMs, best, nowMs);
            bool const unclearLook = (best.found && !best.clear) || (!best.found && !best.outOfTests);
            if (firstMs < 0 && unclearLook)
                firstMs = nowMs;
            clearAfterStart += firstMs >= 0 && best.found && best.clear;
            std::uint32_t const unclear = startMs ? (nowMs - startMs) / 1000 : 0;
            std::uint32_t const expected = firstMs < 0 ? 0 : (nowMs - static_cast<std::uint32_t>(firstMs)) / 1000;
            counterexamples += unclear != expected;
        }
    }
    Check(clearAfterStart > INVARIANT_CASES, "P19: clear looks after the clock started");
    ReportDead("P19 clock-does-not-go-back", INVARIANT_CASES, counterexamples, SEED);

    // AW50: the kept point's fixed cases
    {
        SafePoint none;
        SafePoint keptPoint;
        keptPoint.found = true;
        keptPoint.answer.clear = false;
        keptPoint.answer.reaching = 2;
        keptPoint.answer.weight = RiseLine(WORTH_START) + 1;
        keptPoint.answer.clearance = -3.0f;
        keptPoint.answer.inView = true;
        SafePoint roomy;
        roomy.found = true;
        roomy.clear = true;
        roomy.x = 20.0f;
        roomy.answer.clearance = COMFORT_YARDS;
        roomy.answer.inView = true;
        SafePoint tight = roomy;
        tight.answer.clearance = COMFORT_YARDS - 0.5f;
        SafePoint one = roomy;
        one.clear = false;
        one.answer = OneTakeable();
        Check(MovesOn(none, roomy, 0, false, WORTH_START) && !MovesOn(keptPoint, none, 99, true, WORTH_START),
              "kept point: the first winner is taken; nothing found keeps it");
        Check(!MovesOn(keptPoint, roomy, POINT_HOLD_SECONDS - 1, false, WORTH_START) &&
                  MovesOn(keptPoint, roomy, POINT_HOLD_SECONDS, false, WORTH_START),
              "kept point: a clear point with room replaces it only after the hold");
        Check(MovesOn(keptPoint, tight, 99, false, WORTH_START) &&
                  !MovesOn(keptPoint, tight, POINT_HOLD_SECONDS - 1, false, WORTH_START),
              "kept point: a clear point without room replaces it after the hold too (Addendum 3)");
        Check(!MovesOn(roomy, keptPoint, 99, true, WORTH_START) && !MovesOn(tight, roomy, 99, false, WORTH_START),
              "kept point: a point it can rise at now is kept");
        Check(!MovesOn(keptPoint, one, 99, false, WORTH_START) && MovesOn(keptPoint, one, 99, true, WORTH_START),
              "kept point: after the wait a point beside one takeable creature replaces it");
        Check(RisesAt(one.answer, true, WORTH_START) && !RisesAt(one.answer, false, WORTH_START) &&
                  !RisesAt(keptPoint.answer, true, WORTH_START),
              "kept point: RisesAt by the rise's line after the wait (AW55: one line for both ways)");
        std::uint32_t keptMs = 5000;
        SafePoint searched = roomy;
        searched.unseen = 3;
        SafePoint const best = KeepPoint(keptPoint, keptMs, searched, 6000, false, WORTH_START);
        Check(best.x == keptPoint.x && keptMs == 5000 && best.unseen == 3 && !best.clear,
              "kept point: kept within the hold, with this look's unseen count");
        SafePoint const moved =
            KeepPoint(keptPoint, keptMs, searched, 5000 + POINT_HOLD_SECONDS * 1000, false, WORTH_START);
        Check(moved.x == roomy.x && keptMs == 5000 + POINT_HOLD_SECONDS * 1000 && moved.clear,
              "kept point: replaced after the hold, the hold restarts");
        // P20's named cases (after AW50e): at the point the point's answer. A clear point with the own place not clear
        // rises (clear) before the wait; off the point the ghost walks to it
        DeadFacts facts = QuietGhost();
        facts.own = OneTakeable();
        Check(Is(facts, DeadAct::Rise, DeadReason::Clear), "dead 7: at a clear point, its own place reached: rise");
        facts.atBest = false;
        Check(Is(facts, DeadAct::WalkPoint, DeadReason::Clear), "dead 7: off the clear point: walk to it");
        // AW50e's facts: a closed way after the wait, the point held at (one creature two levels below), the own place
        // one creature more and not held, the reclaim here: rise there (reached_holds), no walk to where it stands
        facts = QuietGhost();
        facts.graveGround = Ground::Deadly;
        facts.unclearSeconds = UNCLEAR_WAIT_SECONDS + 390;
        facts.best.clear = false;
        facts.best.answer = OneTakeable();
        facts.own = facts.best.answer;
        facts.own.reaching = 2;
        facts.own.weight = CreatureStrength(Rank::Normal, -2) + CreatureStrength(Rank::Normal, 2);
        facts.own.topLevelDiff = 2;
        Check(TakeableAtRise(facts.best.answer, facts.worth) && !TakeableAtRise(facts.own, facts.worth),
              "dead 8, AW50e's facts: the point is within the line, the own place is not (AW55: two levels below)");
        Check(Is(facts, DeadAct::Rise, DeadReason::ReachedHolds), "dead 8, AW50e's facts: rise at the point it holds");
    }

    // AW50a: the walk-start row is due at the first start, after a change of step, or when the target moved more than
    // ARRIVE_YARDS from the last start's; not for the same walk to the same target
    Check(WalkStartDue(false, false, 0.0f, 0.0f, 5.0f, 5.0f), "walk start: the first of the death");
    Check(WalkStartDue(true, true, 5.0f, 5.0f, 5.0f, 5.0f), "walk start: a change of step");
    Check(WalkStartDue(false, true, 0.0f, 0.0f, ARRIVE_YARDS + 0.01f, 0.0f), "walk start: the target moved");
    Check(!WalkStartDue(false, true, 0.0f, 0.0f, ARRIVE_YARDS, 0.0f), "walk start: the same walk goes on");

    // SR1 Every self-rise run ends (AW33b): a body's steps at drawn delays (most a tick, some up to 5 s), its place
    // drawn once and anew now and then: the run ends by Rise or Release, and the first step asked at or past its wait
    // (SELF_RISE_WAIT_SECONDS, a dungeon party's body SELF_RISE_DUNGEON_WAIT_SECONDS) ends it (within the wait and one
    // step). SR2 A Rise has its cause: a clear place in view, a battleground or a player's bot; Wait only before the
    // wait is over
    counterexamples = 0;
    int selfRises = 0;
    int selfReleases = 0;
    int allowedFails = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        std::uint32_t ms = generator.Next() % 2000;
        bool const rare = generator.Next() % 8 == 0;
        bool const dungeonParty = generator.Next() % 16 == 0;
        std::uint32_t const wait = dungeonParty ? SELF_RISE_DUNGEON_WAIT_SECONDS : SELF_RISE_WAIT_SECONDS;
        PointAnswer place = RandomAnswer(generator);  // the place, drawn anew now and then (a creature comes or goes)
        bool ended = false;
        while (!ended)
        {
            if (generator.Next() % 40 == 0)
                place = RandomAnswer(generator);
            SelfRiseFacts facts;
            facts.inBattleground = rare && generator.Next() % 8 == 0;
            facts.ownedByPlayer = rare && generator.Next() % 8 == 0;
            facts.bodySeconds = ms / 1000;
            facts.own = place;
            facts.inDungeonParty = dungeonParty;
            SelfRiseAct const act = SelfRiseStep(facts);
            bool const cause = (facts.own.clear && facts.own.inView) || facts.inBattleground || facts.ownedByPlayer;
            allowedFails +=
                (act == SelfRiseAct::Rise && !cause) || (act == SelfRiseAct::Wait && facts.bodySeconds >= wait);
            ended = act != SelfRiseAct::Wait;
            counterexamples += !ended && facts.bodySeconds >= wait;
            selfRises += act == SelfRiseAct::Rise;
            selfReleases += act == SelfRiseAct::Release;
            if (!ended && facts.bodySeconds >= wait)
                break;  // counted: a wait past the bound of the self-rise
            ms += generator.Next() % 8 == 0 ? 1 + generator.Next() % 5000 : 1 + generator.Next() % 400;
        }
    }
    std::printf("AW33b reading: SR1 %d self-rises, %d releases\n", selfRises, selfReleases);
    Check(selfRises > INVARIANT_CASES / 4 && selfReleases > INVARIANT_CASES / 20,
          "SR1: the generated bodies both rise and release");
    ReportDead("SR1 self-rise-ends", INVARIANT_CASES, counterexamples, SEED);
    ReportDead("SR2 self-rise-allowed", INVARIANT_CASES, allowedFails, SEED);
}

// AW50, Addendum 3 (INTERFACE.md §3.4, AW50, *Every way out stays open*; R-AW50-design.md, Addendum 3, its probe's
// RunVariant): P21 A ghost that can rise, rises, and P22 No way out while a rise is in reach, over runs of one-second
// looks around a corpse at 0 0, the caller's order applied as Awareness::NextOfDead applies it
constexpr std::uint32_t LIVE_SECONDS = 45;  // P21's only (tuning): the hold, a look walk, a walk to the point, 2 looks
constexpr float LIVE_GHOST_SPEED = 10.5f;
constexpr float LIVE_RECLAIM_YARDS = 39.0f;

struct LiveWorld
{
    std::vector<Seen> units;
    float view = 69.0f;  // a point is in view within it of the ghost: it stands for the picture's limit
    std::array<Walk, CANDIDATES_MAX> walkable{};
    std::array<float, CANDIDATES_MAX + 1> offX{};  // the arrival's offset per target (the corpse last)
    std::array<float, CANDIDATES_MAX + 1> offY{};
};

void PlaceLive(Generator& generator, Seen& unit, bool crowded)
{
    float const r = crowded || generator.Next() % 2 ? generator.Range(0.0f, 25.0f) : generator.Range(0.0f, 40.0f);
    float const a = generator.Range(0.0f, 6.2831853f);
    unit.x = r * std::cos(a);
    unit.y = r * std::sin(a);
}

PointAnswer LiveAnswer(Picture const& picture, LiveWorld const& world, float x, float y)
{
    PointAnswer answer = JudgePoint(picture, x, y);
    answer.inView = PlanarDistance(picture.self.x, picture.self.y, x, y) <= world.view;
    return answer;
}

// The search as FindSafePoint makes it (the rule's order, Safer; at most WALK_TESTS_MAX new walkable tests a call,
// each candidate's answer kept for the run as the game side keeps it per centre) over answers with the world's view
SafePoint LiveSearch(std::array<PointAnswer, CANDIDATES_MAX> const& answers, Spot const* spots, std::size_t count,
                     float fromX, float fromY, std::array<Walk, CANDIDATES_MAX>& known, LiveWorld const& world)
{
    SafePoint safe;
    std::vector<std::size_t> order;
    std::array<float, CANDIDATES_MAX> yards{};
    for (std::size_t i = 0; i < count; ++i)
    {
        if (!answers[i].inView)
        {
            ++safe.unseen;
            continue;
        }
        yards[i] = PlanarDistance(fromX, fromY, spots[i].x, spots[i].y);
        order.push_back(i);
    }
    std::sort(order.begin(), order.end(), [&answers, &yards](std::size_t a, std::size_t b)
              { return Safer(answers[a], yards[a], a, answers[b], yards[b], b); });
    for (std::size_t i : order)
    {
        if (known[i] == Walk::Unknown)
        {
            if (safe.tests >= WALK_TESTS_MAX)
            {
                safe.outOfTests = true;
                break;
            }
            known[i] = world.walkable[i];
            ++safe.tests;
        }
        if (known[i] == Walk::No)
            continue;
        safe.found = true;
        safe.clear = answers[i].clear;
        safe.x = spots[i].x;
        safe.y = spots[i].y;
        safe.index = static_cast<std::int16_t>(i);
        safe.answer = answers[i];
        break;
    }
    return safe;
}

void TestDeadLive()
{
    // P21 A ghost that can rise, rises: 10,000 runs, one look a second; enemy creatures, idle, at full health, reach 8
    // to 25 yd, level -8 to +3, one in four elite: in half the worlds 6 to 12 within 25 yd of the corpse, in the others
    // 0 to 8 within 25 or 40 yd; a view radius per world (69 yd or 31 to 69 yd); walkable per candidate 85 % (the
    // centre always), none in one world of ten, learnt with the search's real budget; a player's bot in one world of
    // eight, else a closed way (a grave without a healer) in one of three. The world moves for 0 to 90 s, then stands.
    // The ghost starts 35 to 59 yd from the corpse and walks straight at 10.5 yd/s to its target's arrival place (the
    // target plus a fixed offset under ARRIVE_YARDS); an order to a target within ARRIVE_YARDS does not move it. A
    // rise in reach at a look: a walkable candidate in view that RisesAt at that look's clock, or off its point its own
    // place in the reclaim's reach, clear, in view, with COMFORT_YARDS of room. No run has LIVE_SECONDS consecutive
    // looks after the world stood, each with a rise in reach, none of them Rise.
    // P22 No way out while a rise is in reach: at no look (moving or standing) a step that ChoosesHealer or a line 8
    // Wait (no_healer, grave_danger) while a rise is in reach
    Generator generator;
    generator.state = SEED + 50;
    std::array<Spot, CANDIDATES_MAX> spots{};
    std::size_t const count = RingSpots(0.0f, 0.0f, RISE_YARDS - ARRIVE_YARDS, spots.data(), spots.size());
    int p21 = 0;
    int p22 = 0;
    int rises = 0;
    int healers = 0;
    int bounded = 0;
    std::uint32_t longest = 0;  // the longest run of looks with a rise in reach before a rise
    int tightWinner = 0;        // a kept point that does not let it rise, the winner clear with too little room
    int unseenAtPoint = 0;      // the ghost at its point with candidates unseen
    int ownDiffers = 0;         // at the point the own place reached by another number of units than the point
    int ownWithoutPoint = 0;    // no point found and the own place with room
    int standingRise = 0;       // a rise in reach after the world stood
    for (int run = 0; run < INVARIANT_CASES; ++run)
    {
        LiveWorld world;
        bool const owned = generator.Next() % 8 == 0;
        bool const closed = !owned && generator.Next() % 3 == 0;
        bool const crowded = generator.Next() % 2;
        int const units = crowded ? 6 + static_cast<int>(generator.Next() % 7) : static_cast<int>(generator.Next() % 9);
        for (int u = 0; u < units; ++u)
        {
            Seen unit;
            unit.guid = 100 + static_cast<std::uint64_t>(u);
            unit.side = Side::Enemy;
            unit.type = UnitType::Creature;
            unit.busy = Busy::Idle;
            unit.reachYards = generator.Range(8.0f, 25.0f);
            unit.levelDiff = static_cast<std::int16_t>(static_cast<int>(generator.Next() % 12) - 8);
            unit.rank = generator.Next() % 4 == 0 ? Rank::Elite : Rank::Normal;
            PlaceLive(generator, unit, crowded);
            world.units.push_back(unit);
        }
        world.view = generator.Next() % 2 ? 69.0f : generator.Range(31.0f, 69.0f);
        bool const noneWalkable = generator.Next() % 10 == 0;
        for (std::size_t i = 0; i < count; ++i)
            world.walkable[i] = !noneWalkable && (i == 0 || generator.Next() % 100 < 85) ? Walk::Yes : Walk::No;
        for (std::size_t i = 0; i <= count; ++i)
        {
            float const r = generator.Range(0.0f, ARRIVE_YARDS - 0.1f);
            float const a = generator.Range(0.0f, 6.2831853f);
            world.offX[i] = r * std::cos(a);
            world.offY[i] = r * std::sin(a);
        }
        std::uint32_t const moving = generator.Next() % 91;
        float const startYards = generator.Range(35.0f, 59.0f);
        float const startAngle = generator.Range(0.0f, 6.2831853f);
        float gx = startYards * std::cos(startAngle);
        float gy = startYards * std::sin(startAngle);
        std::uint32_t const baseMs = 1 + generator.Next() % 100000;
        SafePoint kept;
        std::uint32_t keptMs = 0;
        std::uint32_t clockMs = 0;
        bool looked = false;
        std::array<Walk, CANDIDATES_MAX> known{};
        std::uint32_t window = 0;
        bool seenTight = false;
        bool seenUnseen = false;
        bool seenDiffers = false;
        bool seenOwn = false;
        bool seenStanding = false;
        bool ended = false;
        for (std::uint32_t t = 0; t < GHOST_BOUND_SECONDS && !ended; ++t)
        {
            std::uint32_t const nowMs = baseMs + t * 1000;
            if (t > 0 && t < moving)
                for (Seen& unit : world.units)
                    PlaceLive(generator, unit, crowded);
            Picture picture;
            picture.self.guid = 1;
            picture.self.x = gx;
            picture.self.y = gy;
            for (Seen const& unit : world.units)
                Admit(picture, unit);
            LinkUp(picture);
            std::array<PointAnswer, CANDIDATES_MAX> answers{};
            for (std::size_t i = 0; i < count; ++i)
                answers[i] = LiveAnswer(picture, world, spots[i].x, spots[i].y);
            DeadFacts facts;
            facts.ghostSeconds = t;
            facts.corpseHere = true;
            facts.corpseYards = PlanarDistance(gx, gy, 0.0f, 0.0f);
            facts.reclaimHere = facts.corpseYards <= LIVE_RECLAIM_YARDS;
            facts.ownedByPlayer = owned;
            facts.graveWithoutHealer = closed;
            facts.own = LiveAnswer(picture, world, gx, gy);
            // The caller's order: own, searched, afterWait from the clock before this look, LooksAround, the kept
            // point judged again, KeepPoint, UnclearStart on the kept point, winnerRises, atBest
            SafePoint const searched = LiveSearch(answers, spots.data(), count, gx, gy, known, world);
            bool const afterWait = clockMs && (nowMs - clockMs) / 1000 >= UNCLEAR_WAIT_SECONDS;
            // AX25: a ghost without a point walks to its corpse; in half of those worlds the walk ends in the reclaim's
            // reach (AfterWalkFailed)
            looked = looked || (noneWalkable && run % 2 == 0 && facts.reclaimHere);
            looked = LooksAround(looked, searched, kept.found, facts.corpseYards);
            if (kept.found)
                kept.answer = LiveAnswer(picture, world, kept.x, kept.y);
            kept = KeepPoint(kept, keptMs, searched, nowMs, afterWait, facts.worth);
            clockMs = UnclearStart(clockMs, kept, nowMs);
            facts.unclearSeconds = clockMs ? (nowMs - clockMs) / 1000 : 0;
            facts.winnerRises = WinnerRises(searched, afterWait, facts.worth);
            facts.lookedAround = looked;
            facts.best = kept;
            facts.atBest = AtBest(kept, gx, gy);
            DeadStep const step = NextOfDead(facts);
            bool const waitOver = facts.unclearSeconds >= UNCLEAR_WAIT_SECONDS;
            bool rising = facts.reclaimHere && facts.own.clear && facts.own.inView &&
                          facts.own.clearance >= COMFORT_YARDS && !facts.atBest;
            for (std::size_t i = 0; i < count && !rising; ++i)
                rising = world.walkable[i] == Walk::Yes && RisesAt(answers[i], waitOver, facts.worth);
            seenTight = seenTight || (kept.found && !RisesAt(kept.answer, waitOver, facts.worth) && searched.found &&
                                      searched.clear && searched.answer.clearance < COMFORT_YARDS);
            seenUnseen = seenUnseen || (facts.atBest && searched.unseen > 0);
            seenDiffers = seenDiffers || (facts.atBest && facts.own.reaching != kept.answer.reaching);
            seenOwn = seenOwn || (!searched.found && !searched.outOfTests && facts.reclaimHere && facts.own.clear &&
                                  facts.own.clearance >= COMFORT_YARDS);
            bool const exit = ChoosesHealer(step) ||
                              (step.act == DeadAct::Wait &&
                               (step.reason == DeadReason::NoHealer || step.reason == DeadReason::GraveDanger));
            p22 += exit && rising;
            if (step.act == DeadAct::Rise)
            {
                ++rises;
                longest = std::max(longest, window);
                ended = true;
                break;
            }
            if (ChoosesHealer(step))
            {
                ++healers;
                ended = true;
                break;
            }
            if (t >= moving && rising)
            {
                seenStanding = true;
                if (++window >= LIVE_SECONDS)
                {
                    ++p21;
                    ended = true;
                    break;
                }
            }
            else
                window = 0;
            if (step.act == DeadAct::WalkPoint || step.act == DeadAct::WalkCorpse)
            {
                bool const toCorpse = step.act == DeadAct::WalkCorpse;
                float const toX = toCorpse ? 0.0f : kept.x;
                float const toY = toCorpse ? 0.0f : kept.y;
                if (PlanarDistance(gx, gy, toX, toY) > ARRIVE_YARDS)
                {
                    std::size_t const slot = toCorpse ? count : static_cast<std::size_t>(kept.index);
                    float const ax = toX + world.offX[slot];
                    float const ay = toY + world.offY[slot];
                    float const d = PlanarDistance(gx, gy, ax, ay);
                    gx = d <= LIVE_GHOST_SPEED ? ax : gx + (ax - gx) / d * LIVE_GHOST_SPEED;
                    gy = d <= LIVE_GHOST_SPEED ? ay : gy + (ay - gy) / d * LIVE_GHOST_SPEED;
                }
            }
        }
        bounded += !ended;
        tightWinner += seenTight;
        unseenAtPoint += seenUnseen;
        ownDiffers += seenDiffers;
        ownWithoutPoint += seenOwn;
        standingRise += seenStanding;
    }
    std::printf(
        "AW50 reading: P21 %d rises, %d healers, %d bound; longest %u s with a rise in reach before a rise; "
        "coverage %d %d %d %d %d\n",
        rises, healers, bounded, longest, tightWinner, unseenAtPoint, ownDiffers, ownWithoutPoint, standingRise);
    int const often = INVARIANT_CASES / 100;
    Check(tightWinner > often, "P21: a kept point that does not let it rise, the winner clear without room");
    Check(unseenAtPoint > often, "P21: the ghost at its point with candidates unseen");
    Check(ownDiffers > often, "P21: at the point the own place reached otherwise than the point");
    Check(ownWithoutPoint > often, "P21: no point found and the own place with room");
    Check(standingRise > often, "P21: a rise in reach after the world stood");
    ReportDead("P21 a-ghost-that-can-rise-rises", INVARIANT_CASES, p21, SEED + 50);
    ReportDead("P22 no-way-out-while-a-rise-is-in-reach", INVARIANT_CASES, p22, SEED + 50);

    // The named cases (P21 and P22 meet them rarely). The review's: a kept point reached 3 s after its choice, every
    // winner clear with 5 yd of room: Rise (clear) at the first look after POINT_HOLD_SECONDS and the walk
    {
        SafePoint first;
        first.found = true;
        first.clear = true;
        first.x = 10.0f;
        first.index = 1;
        first.answer.inView = true;
        first.answer.clearance = COMFORT_YARDS;
        SafePoint tight = first;
        tight.x = -10.0f;
        tight.index = 2;
        tight.answer.clearance = 5.0f;
        SafePoint kept;
        std::uint32_t keptMs = 0;
        std::uint32_t clockMs = 0;
        std::uint32_t const baseMs = 1000;
        float gx = 25.0f;
        int walkAt = -1;
        int riseAt = -1;
        DeadReason riseWhy = DeadReason::None;
        int waits = 0;
        for (std::uint32_t t = 0; t <= 60 && riseAt < 0; ++t)
        {
            std::uint32_t const nowMs = baseMs + t * 1000;
            if (t == 3)
                gx = first.x;  // it arrives as a creature comes to the point
            SafePoint const searched = t == 0 ? first : tight;
            bool const afterWait = clockMs && (nowMs - clockMs) / 1000 >= UNCLEAR_WAIT_SECONDS;
            if (kept.found)
                kept.answer = kept.x == first.x ? (t < 3 ? first.answer : OneTakeable()) : tight.answer;
            kept = KeepPoint(kept, keptMs, searched, nowMs, afterWait, WORTH_START);
            clockMs = UnclearStart(clockMs, kept, nowMs);
            DeadFacts facts = QuietGhost();
            facts.ghostSeconds = 40 + t;
            facts.corpseYards = 10.0f;
            facts.lookedAround = true;
            facts.own = gx == tight.x ? tight.answer : OneTakeable();
            facts.unclearSeconds = clockMs ? (nowMs - clockMs) / 1000 : 0;
            facts.winnerRises = WinnerRises(searched, afterWait, WORTH_START);
            facts.best = kept;
            facts.atBest = AtBest(kept, gx, 0.0f);
            DeadStep const step = NextOfDead(facts);
            if (step.act == DeadAct::Rise)
            {
                riseAt = static_cast<int>(t);
                riseWhy = step.reason;
            }
            else if (step.act == DeadAct::WalkPoint && t >= 3)
            {
                walkAt = walkAt < 0 ? static_cast<int>(t) : walkAt;
                gx = kept.x;  // arrives at the next look
            }
            waits += step == DeadStep{DeadAct::Wait, DeadReason::NoClearPoint};
        }
        Check(walkAt == static_cast<int>(POINT_HOLD_SECONDS) && riseAt == walkAt + 1 && riseWhy == DeadReason::Clear &&
                  waits == static_cast<int>(POINT_HOLD_SECONDS) - 3,
              "dead named (Addendum 3): a reached kept point gives way after the hold to a clear point without room");
    }
    // The order: after the wait on an open way, one candidate with one elite 3 levels below, one with one ordinary
    // creature of the bot's level: the winner is the second, the ghost walks there
    {
        PointAnswer elite = OneTakeable();
        elite.topLevelDiff = -3;
        elite.topRank = Rank::Elite;
        elite.weight = CreatureStrength(Rank::Elite, -3);
        PointAnswer const ordinary = OneTakeable();
        Check(elite.weight > ordinary.weight && !TakeableAtRise(elite, WORTH_START) &&
                  TakeableAtRise(ordinary, WORTH_START),
              "dead named (Addendum 3): the elite three below outweighs the ordinary creature of the bot's level");
        Check(Safer(ordinary, 20.0f, 2, elite, 10.0f, 1) && !Safer(elite, 10.0f, 1, ordinary, 20.0f, 2),
              "dead named (Addendum 3): the search puts the lower weight first among points that are not clear");
        DeadFacts facts = QuietGhost();
        facts.corpseYards = 10.0f;
        facts.lookedAround = true;
        facts.unclearSeconds = UNCLEAR_WAIT_SECONDS + 5;
        facts.own = elite;
        facts.best.clear = false;
        facts.best.x = 20.0f;
        facts.best.answer = ordinary;
        facts.atBest = false;
        Check(Is(facts, DeadAct::WalkPoint, DeadReason::ReachedOne),
              "dead named (Addendum 3): after the wait the ghost walks to the point beside the ordinary creature");
    }
    // The hold after the wait: a point chosen 5 s ago that now has two creatures, a takeable winner: Wait
    // (no_clear_point), not the healer; at POINT_HOLD_SECONDS WalkPoint (reached_one)
    {
        PointAnswer two = OneTakeable();
        two.reaching = 2;
        two.weight = 2 * CreatureStrength(Rank::Normal, 0);
        SafePoint kept;
        kept.found = true;
        kept.x = 10.0f;
        kept.index = 1;
        kept.answer = two;
        SafePoint searched = kept;
        searched.x = -10.0f;
        searched.index = 2;
        searched.answer = OneTakeable();
        std::uint32_t keptMs = 1000;
        std::array<DeadStep, 2> steps{};
        for (std::uint32_t k = 0; k < 2; ++k)
        {
            std::uint32_t const nowMs = keptMs + (k ? POINT_HOLD_SECONDS : 5) * 1000;
            SafePoint const best = KeepPoint(kept, keptMs, searched, nowMs, true, WORTH_START);
            DeadFacts facts = QuietGhost();
            facts.corpseYards = 10.0f;
            facts.lookedAround = true;
            facts.unclearSeconds = UNCLEAR_WAIT_SECONDS + 60;
            facts.own = two;
            facts.winnerRises = WinnerRises(searched, true, WORTH_START);
            facts.best = best;
            facts.atBest = AtBest(best, kept.x, 0.0f);
            steps[k] = NextOfDead(facts);
        }
        Check(steps[0] == DeadStep{DeadAct::Wait, DeadReason::NoClearPoint} &&
                  steps[1] == DeadStep{DeadAct::WalkPoint, DeadReason::ReachedOne},
              "dead named (Addendum 3): in the hold after the wait the ghost waits, then walks to the winner");
    }
    // The own place: no point found, the own place clear with 12 yd of room, the reclaim here: Rise (clear)
    {
        DeadFacts facts = QuietGhost();
        facts.corpseYards = 10.0f;
        facts.best = SafePoint{};
        facts.atBest = false;
        facts.own.clear = true;
        facts.own.clearance = 12.0f;
        Check(Is(facts, DeadAct::Rise, DeadReason::Clear),
              "dead named (Addendum 3): no point found, a clear own place with room: rise");
    }
    // The floor: a closed way, at its point out of the reclaim's reach: the bound's step (no_way)
    {
        DeadFacts facts = QuietGhost();
        facts.corpseYards = 30.0f;
        facts.reclaimHere = false;
        facts.graveWithoutHealer = true;
        Check(Is(facts, DeadAct::TeleportGrave, DeadReason::NoWay),
              "dead named (Addendum 3): a closed way at the point out of the reclaim's reach: no_way");
    }
    // The look walk: a failed WalkCorpse (no_clear_point) is the look; the step after it is line 8's
    {
        DeadFacts facts = QuietGhost();
        facts.corpseYards = 20.0f;
        facts.atBest = false;
        facts.own = OneTakeable();
        facts.best.clear = false;
        facts.best.x = 20.0f;
        facts.best.answer = OneTakeable();
        facts.best.unseen = 3;
        DeadStep const look = NextOfDead(facts);
        DeadFacts const after = AfterWalkFailed(facts, look);
        DeadFacts const walkFailed = AfterWalkFailed(facts, DeadStep{DeadAct::WalkPoint, DeadReason::NoClearPoint});
        Check(look == DeadStep{DeadAct::WalkCorpse, DeadReason::NoClearPoint} && after.lookedAround &&
                  !after.corpseWalkFailed && Is(after, DeadAct::WalkPoint, DeadReason::NoClearPoint),
              "dead named (Addendum 3): a failed walk to look from the corpse is the look; line 8 goes on");
        Check(walkFailed.corpseWalkFailed && !walkFailed.lookedAround,
              "dead named (Addendum 3): any other failed walk has failed");
    }
    // World PvP WP61: the walk to the point beside players only ends short of it, within the reclaim's reach
    {
        DeadFacts facts = QuietGhost();
        facts.corpseYards = 26.0f;
        facts.reclaimHere = true;
        facts.lookedAround = true;
        facts.atBest = false;
        facts.own = OneTakeable();
        facts.own.players = 1;
        facts.best.clear = false;
        facts.best.x = 31.0f;
        facts.best.answer = facts.own;
        facts.best.playerReaches = facts.best.onlyPlayers = true;
        DeadStep const walk = NextOfDead(facts);
        DeadFacts const stands = StandingAtPoint(facts, 26.0f, 1.0f, 2.0f);
        Check(walk == DeadStep{DeadAct::WalkPoint, DeadReason::NoClearPoint} && WaitsWhereItStands(facts, walk) &&
                  Is(stands, DeadAct::Wait, DeadReason::Player) && AtBest(stands.best, 26.0f, 1.0f),
              "dead named (WP61): a ghost that players keep waits where its walk ended");
        DeadFacts far = facts;
        far.reclaimHere = false;
        DeadFacts creatures = facts;
        creatures.best.onlyPlayers = false;
        Check(!WaitsWhereItStands(far, walk) && !WaitsWhereItStands(creatures, walk) &&
                  !WaitsWhereItStands(facts, DeadStep{DeadAct::WalkPoint, DeadReason::Clear}),
              "dead named (WP61): out of the reclaim's reach, beside creatures or on the way to rise the walk has "
              "failed");
        DeadFacts gone = stands;
        gone.own = PointAnswer{};
        gone.own.clear = gone.own.inView = true;
        gone.own.clearance = COMFORT_YARDS;
        gone.best.answer = gone.own;
        gone.best.clear = true;
        gone.best.onlyPlayers = gone.best.playerReaches = false;
        Check(Is(gone, DeadAct::Rise, DeadReason::Clear), "dead named (WP61): and rises there once they are gone");
    }
}

// AW9: the row of deaths (§3.5, P7), the recovery (§3.6, P8), the return's memo and the `death` rows. Each generated
// invariant prints its name, cases, counterexamples and the seed
void ReportAw9(char const* name, int cases, int counterexamples, std::uint32_t seed)
{
    std::printf("AW9 invariant %s: %d cases, %d counterexamples (seed %u)\n", name, cases, counterexamples, seed);
    Check(cases >= INVARIANT_CASES && counterexamples == 0, name);
}

RowDeath InRow()
{
    RowDeath death;
    death.rose = true;
    death.sinceRiseSeconds = 60;
    death.sameMap = true;
    death.deathYards = 10.0f;
    return death;
}

bool RowIs(char const* way, char const* reason, DeadAct act, DeadReason stepReason, DeadReason healerReason)
{
    WorldTravel::GhostWayResult const row = DeathRowOf({act, stepReason}, healerReason);
    return std::strcmp(WorldTravel::GhostWayWord(row.Way), way) == 0 &&
           std::strcmp(WorldTravel::GhostReasonWord(row.Reason), reason) == 0;
}

void TestAw9Fixed()
{
    // The row (P7)
    Check(RowAfterDeath(0, RowDeath{}) == 1, "row: a first death since login is 1");
    Check(RowAfterDeath(1, InRow()) == 2 && RowAfterDeath(2, InRow()) == 3, "row: a death in a row adds 1");
    RowDeath death = InRow();
    death.sinceRiseSeconds = ROW_SECONDS - 1;
    Check(RowAfterDeath(2, death) == 3, "row: 299 s after the rise is in the row");
    death.sinceRiseSeconds = ROW_SECONDS;
    Check(RowAfterDeath(2, death) == 1, "row: 300 s after the rise starts a new row");
    death = InRow();
    death.deathYards = ROW_YARDS;
    Check(RowAfterDeath(2, death) == 3, "row: 40 yd from the last death's place is in the row");
    death.deathYards = ROW_YARDS + 0.01f;
    Check(RowAfterDeath(2, death) == 1, "row: beyond 40 yd starts a new row");
    death = InRow();
    death.sameMap = false;
    Check(RowAfterDeath(2, death) == 1, "row: another map starts a new row");
    death = InRow();
    death.rose = false;
    Check(RowAfterDeath(4, death) == 1, "row: no rise since the login starts a new row");
    Check(RowAtRise(0) == 1 && RowAtRise(1) == 1 && RowAtRise(3) == 3, "row: a rise leaves 1 at least, else the count");
    {
        // P7's named case: a kill, experience and a repair between two deaths change nothing (upstream's death count,
        // which they reset, is no input of the row); the healer's rise beside its grave keeps the row
        std::uint32_t upstreamCount = 2;
        std::uint32_t row = RowAtRise(RowAfterDeath(0, RowDeath{}));
        upstreamCount = 0;  // the kill's experience resets upstream's count, and so does a repair
        std::uint32_t const second = RowAfterDeath(row, InRow());
        row = RowAtRise(second);
        upstreamCount = 0;
        std::uint32_t const third = RowAfterDeath(row, InRow());
        Check(upstreamCount == 0 && second == 2 && third == 3 && third >= ROW_HEALER_AT,
              "P7 named: a kill, experience or a repair between two deaths changes nothing; the third takes the "
              "healer");
    }

    // The memo's functions
    Check(DeathKey(500, 0, 0) == 500 && DeathKey(500, 7, 700) == 500, "key: the death edge's stamp first");
    Check(DeathKey(0, 7, 700) == 7 && DeathKey(0, 7, 0) == 7, "key: then the memo's own");
    Check(DeathKey(0, 0, 700) == 700 && DeathKey(0, 0, 0) == 1, "key: then the corpse's ghost time, else 1");
    GhostClock clock;
    clock.sinceLogin = 10000;
    clock.corpse = true;
    clock.sinceCorpse = 120;
    clock.edge = true;
    clock.sinceEdge = 130;
    clock.sinceMemo = 5;
    Check(GhostSecondsOf(clock) == 120, "ghost seconds: from the corpse when it lies here");
    clock.corpse = false;
    Check(GhostSecondsOf(clock) == 130, "ghost seconds: from the death edge without a corpse");
    clock.edge = false;
    Check(GhostSecondsOf(clock) == 5, "ghost seconds: from the memo's first ask without either");
    clock.sinceMemo = 20000;
    Check(GhostSecondsOf(clock) == 10000, "ghost seconds: never more than since the login");
    clock.sinceMemo = -4;
    Check(GhostSecondsOf(clock) == 0, "ghost seconds: a clock that went back counts 0");
    SafePoint best;
    best.found = true;
    best.clear = true;
    Check(UnclearStart(77, best, 900) == 77 && UnclearStart(0, best, 900) == 0,
          "unclear: a clear look leaves the clock as it is (AW50: it does not go back)");
    best.clear = false;
    Check(UnclearStart(0, best, 900) == 900 && UnclearStart(0, best, 0) == 1, "unclear: the first look starts it");
    Check(UnclearStart(77, best, 900) == 77, "unclear: a later look keeps it");
    best.found = false;
    best.outOfTests = true;
    Check(UnclearStart(0, best, 900) == 0 && UnclearStart(77, best, 900) == 77,
          "unclear: a search out of tests before it found anything is no look");
    best.outOfTests = false;
    Check(UnclearStart(0, best, 900) == 900, "unclear: a full search without any point starts it");
    best.found = true;
    best.x = 10.0f;
    best.y = 0.0f;
    Check(AtBest(best, 10.0f + ARRIVE_YARDS, 0.0f) && !AtBest(best, 10.0f + ARRIVE_YARDS + 0.01f, 0.0f),
          "at best: within ARRIVE_YARDS");
    best.found = false;
    Check(!AtBest(best, 10.0f, 0.0f), "at best: no point, never at it");
    DeadStep const walk{DeadAct::WalkPoint, DeadReason::Clear};
    Check(WalkGoesOn(true, walk, walk, ARRIVE_YARDS), "walk: the same step, the point moved a little: goes on");
    Check(!WalkGoesOn(true, walk, walk, ARRIVE_YARDS + 0.01f), "walk: the point moved: a new walk");
    Check(!WalkGoesOn(false, walk, walk, 0.0f), "walk: not moving: a new walk");
    Check(!WalkGoesOn(true, walk, {DeadAct::WalkPoint, DeadReason::NoClearPoint}, 0.0f),
          "walk: another reason: a new walk");
    // AW30b: the memo's graveWithoutHealer
    Check(GraveSearchCounts(0.0f) && GraveSearchCounts(GRAVE_SEARCH_YARDS), "grave search: counts near the point");
    Check(!GraveSearchCounts(GRAVE_SEARCH_YARDS + 0.01f) && !GraveSearchCounts(100.0f),
          "grave search: one made farther off does not count (the grave comes into sight at 100 yd)");
    Check(GraveSearchCounts(ARRIVE_YARDS) && GRAVE_SEARCH_YARDS < 100.0f,
          "grave search: a ghost that walked to the grave's point stands where a search counts");
    Check(GraveWithoutHealer(false, true, true, false), "grave without healer: at it, a search counted, none found");
    Check(!GraveWithoutHealer(false, false, true, false), "grave without healer: not at the grave: not set");
    Check(!GraveWithoutHealer(false, true, false, false), "grave without healer: no search counted: not set");
    Check(!GraveWithoutHealer(false, true, true, true), "grave without healer: a healer found: not set");
    Check(!GraveWithoutHealer(false, false, false, true) && !GraveWithoutHealer(false, false, false, false),
          "grave without healer: nothing seen: not set");
    Check(GraveWithoutHealer(true, false, false, false) && GraveWithoutHealer(true, true, true, true),
          "grave without healer: once set it stays for this death, also when a healer is found later");

    // The cause and the `death` rows (today's words)
    Check(HealerCause({DeadAct::WalkGrave, DeadReason::NoPath}, DeadReason::CorpseCamped) == DeadReason::CorpseCamped,
          "cause: the memo's cause of the healer's way");
    Check(HealerCause({DeadAct::TeleportGrave, DeadReason::WaitEnded}, DeadReason::CorpseAway) == DeadReason::WaitEnded,
          "cause: the bound names itself");
    Check(HealerCause({DeadAct::TeleportGrave, DeadReason::NoWay}, DeadReason::NoPath) == DeadReason::NoWay &&
              !ChoosesHealer(DeadStep{DeadAct::TeleportGrave, DeadReason::NoWay}) &&
              !std::strcmp(RiseWord(DeadStep{DeadAct::HealerRevive, DeadReason::NoWay}, true, false), "bound") &&
              RowIs("teleport", "no_way", DeadAct::TeleportGrave, DeadReason::NoWay, DeadReason::None) &&
              !std::strcmp(Word(DeadReason::NoWay), "no_way"),
          "cause: AW50's no_way names itself, chooses no healer, rises as the bound");
    Check(HealerCause({DeadAct::HealerRevive, DeadReason::NoClearPoint}, DeadReason::None) == DeadReason::NoClearPoint,
          "cause: without a kept cause the step's reason");
    Check(RowIs("corpse_walk", "moving", DeadAct::WalkCorpse, DeadReason::None, DeadReason::None) &&
              RowIs("corpse_walk", "moving", DeadAct::WalkPoint, DeadReason::Leader, DeadReason::None),
          "death row: corpse_walk/moving");
    Check(RowIs("wait", "no_clear_point", DeadAct::Wait, DeadReason::NoClearPoint, DeadReason::None) &&
              RowIs("wait", "no_healer", DeadAct::Wait, DeadReason::NoHealer, DeadReason::CorpseRunsExhausted) &&
              RowIs("wait", "player", DeadAct::Wait, DeadReason::Player, DeadReason::None) &&
              RowIs("wait", "no_path", DeadAct::Wait, DeadReason::NoPath, DeadReason::None) &&
              RowIs("wait", "grave_danger", DeadAct::Wait, DeadReason::GraveDanger, DeadReason::None) &&
              RowIs("none", "none", DeadAct::Wait, DeadReason::LeaderDown, DeadReason::None),
          "death row: wait/no_clear_point, wait/no_healer, wait/player, wait/no_path (AW38a), wait/grave_danger "
          "(AW38a), no row for the other waits");
    Check(RowIs("corpse_walk", "reached_holds", DeadAct::WalkPoint, DeadReason::ReachedHolds, DeadReason::None) &&
              RowIs("healer_walk", "deadly_ground", DeadAct::WalkGrave, DeadReason::DeadlyGround,
                    DeadReason::DeadlyGround) &&
              RowIs("teleport", "deadly_ground", DeadAct::TeleportGrave, DeadReason::None, DeadReason::DeadlyGround) &&
              !std::strcmp(RiseWord(DeadStep{DeadAct::Rise, DeadReason::ReachedHolds}, true, true), "reached_holds") &&
              !std::strcmp(Word(DeadReason::DeadlyGround), "deadly_ground"),
          "death row (AW38a): corpse_walk/reached_holds, healer_walk and teleport deadly_ground, Rise reached_holds");
    Check(RowIs("corpse_walk", "grave_danger", DeadAct::WalkPoint, DeadReason::GraveDanger, DeadReason::None) &&
              RowIs("healer_walk", "grave_danger", DeadAct::WalkGrave, DeadReason::GraveDanger,
                    DeadReason::GraveDanger) &&
              RowIs("teleport", "grave_danger", DeadAct::TeleportGrave, DeadReason::GraveDanger,
                    DeadReason::GraveDanger) &&
              ChoosesHealer(DeadStep{DeadAct::WalkGrave, DeadReason::GraveDanger}) &&
              !std::strcmp(RiseWord(DeadStep{DeadAct::Rise, DeadReason::GraveDanger}, true, true), "grave_danger") &&
              !std::strcmp(Word(HealerCause({DeadAct::HealerRevive, DeadReason::GraveDanger}, DeadReason::GraveDanger)),
                           "grave_danger"),
          "death row (AS.64): corpse_walk, healer_walk and teleport grave_danger, Rise grave_danger, the healer's "
          "revive names grave_danger");
    Check(RowIs("healer_walk", "corpse_runs_exhausted", DeadAct::WalkGrave, DeadReason::CorpseRunsExhausted,
                DeadReason::CorpseRunsExhausted) &&
              RowIs("healer_walk", "corpse_camped", DeadAct::WalkGrave, DeadReason::None, DeadReason::CorpseCamped) &&
              RowIs("healer_walk", "corpse_away", DeadAct::WalkGrave, DeadReason::CorpseAway, DeadReason::None) &&
              RowIs("healer_walk", "no_path", DeadAct::WalkGrave, DeadReason::NoPath, DeadReason::NoPath) &&
              RowIs("healer_walk", "no_clear_point", DeadAct::WalkGrave, DeadReason::None, DeadReason::NoClearPoint),
          "death row: healer_walk/<cause>");
    Check(RowIs("healer_wait", "no_healer", DeadAct::WaitGrave, DeadReason::NoHealer, DeadReason::NoPath) &&
              RowIs("blocked", "seen", DeadAct::WaitGrave, DeadReason::Seen, DeadReason::NoPath) &&
              RowIs("none", "none", DeadAct::WaitGrave, DeadReason::NoGrave, DeadReason::NoPath),
          "death row: healer_wait/no_healer, blocked/seen, no row without a grave");
    Check(RowIs("teleport", "no_path", DeadAct::TeleportGrave, DeadReason::NoPath, DeadReason::NoPath) &&
              RowIs("teleport", "wait_ended", DeadAct::TeleportGrave, DeadReason::WaitEnded, DeadReason::NoPath),
          "death row: teleport/<cause> and teleport/wait_ended");
    Check(RowIs("none", "none", DeadAct::Rise, DeadReason::Clear, DeadReason::None) &&
              RowIs("none", "none", DeadAct::HealerRevive, DeadReason::NoPath, DeadReason::NoPath) &&
              RowIs("none", "none", DeadAct::ReviveGrave, DeadReason::WaitEnded, DeadReason::None) &&
              RowIs("none", "none", DeadAct::ReviveHere, DeadReason::WaitEnded, DeadReason::None) &&
              RowIs("none", "none", DeadAct::None, DeadReason::None, DeadReason::None),
          "death row: none for the rise, the revives and no step");

    // The recovery (P8; AS15 replaced the rise's own rule: TestAs15Begin/Ends): its readers' facts
    RecoverFacts facts;
    Check(!Recovering(facts) && RecoveryOver(facts) && !KeepsOnFoot(facts), "recover: nothing runs: done, may mount");
    facts.resting = true;
    Check(Recovering(facts) && !RecoveryOver(facts) && KeepsOnFoot(facts), "recover: resting: held on foot");
    facts.sick = true;
    Check(Recovering(facts) && !KeepsOnFoot(facts), "recover: a sick bot is not held: the sickness keeps none on foot");
    facts.resting = false;
    Check(Recovering(facts) && RecoveryOver(facts), "recover: sick past the rest's end: over, still recovering");
}

void TestAw9Generated()
{
    Generator generator;
    // P7 The row: one more inside the three limits, else 1
    int counterexamples = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        std::uint32_t const row = generator.Next() % 50;
        RowDeath death;
        death.rose = generator.Next() % 8 != 0;
        std::uint32_t const edge = generator.Next() % 4;
        death.sinceRiseSeconds =
            edge == 0 ? ROW_SECONDS - 1 + generator.Next() % 2 : generator.Next() % (3 * ROW_SECONDS);
        death.sameMap = generator.Next() % 6 != 0;
        death.deathYards =
            edge == 1 ? ROW_YARDS + (generator.Next() % 2 ? 0.0f : 0.01f) : generator.Range(0.0f, 3 * ROW_YARDS);
        bool const inside =
            death.rose && death.sinceRiseSeconds + 1 <= ROW_SECONDS && death.sameMap && !(death.deathYards > ROW_YARDS);
        counterexamples += RowAfterDeath(row, death) != (inside ? row + 1 : 1u);
    }
    ReportAw9("P7 row", INVARIANT_CASES, counterexamples, SEED);

    // P7 over a bot's events: deaths, rises (at the corpse or by the healer), kills, experience and repairs in any
    // order, some bots dead at login. Each death's count is the oracle's: 1 plus the count of the death before when it
    // comes within the limits of the rise after that death, else 1; kills, experience and repairs are no input
    counterexamples = 0;
    int deaths = 0;
    while (deaths < INVARIANT_CASES)
    {
        std::uint32_t row = 0;
        bool rose = false;
        std::uint32_t roseAt = 0;
        bool placed = false;  // AW55: the last death's place, none before the first death since the login
        std::uint32_t deathMap = 0;
        float deathX = 0.0f;
        std::uint32_t oracle = 0;
        std::uint32_t now = 0;
        bool dead = generator.Next() % 4 == 0;  // dead at login: no death edge
        for (int step = 0; step < 30; ++step)
        {
            now += generator.Next() % 200;
            std::uint32_t const map = generator.Next() % 8 == 0 ? 1 : 0;
            float const x = generator.Range(-60.0f, 60.0f);
            if (generator.Next() % 5 != 0)
                continue;  // a kill, experience, a repair: nothing of the row
            if (dead)
            {
                row = RowAtRise(row);
                oracle = oracle ? oracle : 1;
                rose = true;
                roseAt = now;
                dead = false;
                continue;
            }
            RowDeath death;
            death.rose = rose;
            death.sinceRiseSeconds = now - roseAt;
            death.sameMap = placed && deathMap == map;
            death.deathYards = std::fabs(x - deathX);
            row = RowAfterDeath(row, death);
            bool const inside =
                rose && now - roseAt < ROW_SECONDS && placed && deathMap == map && std::fabs(x - deathX) <= ROW_YARDS;
            oracle = inside ? oracle + 1 : 1;
            placed = true;
            deathMap = map;
            deathX = x;
            counterexamples += row != oracle;
            ++deaths;
            dead = true;
        }
    }
    ReportAw9("P7 row-over-events", deaths, counterexamples, SEED);

    // P8 The readers' facts (AS15): recovering whenever sick or resting; over exactly when not resting; on foot only
    // when resting and not sick
    counterexamples = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        RecoverFacts facts;
        facts.resting = generator.Next() % 2;
        facts.sick = generator.Next() % 4 == 0;
        counterexamples += Recovering(facts) != (facts.sick || facts.resting);
        counterexamples += RecoveryOver(facts) == facts.resting;
        counterexamples += KeepsOnFoot(facts) != (facts.resting && !facts.sick);
    }
    ReportAw9("P8 recovery-facts", INVARIANT_CASES, counterexamples, SEED);

    // The return's memo: the death key stays while the corpse comes onto the ghost's map or leaves it, and a new
    // death edge starts a new one
    counterexamples = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        std::uint32_t const edge = generator.Next() % 3 == 0 ? 0 : 1 + generator.Next() % 100000;
        std::uint32_t const corpseFirst = generator.Next() % 2 ? 0 : 1 + generator.Next() % 100000;
        std::uint32_t const corpseLater = generator.Next() % 2 ? 0 : 1 + generator.Next() % 100000;
        std::uint32_t const first = DeathKey(edge, 0, corpseFirst);
        counterexamples += first == 0 || DeathKey(edge, first, corpseLater) != first;
        std::uint32_t const nextEdge = edge + 1 + generator.Next() % 1000;
        counterexamples += DeathKey(nextEdge, first, corpseLater) != nextEdge;
    }
    ReportAw9("memo death-key-stable", INVARIANT_CASES, counterexamples, SEED);

    // The unclear clock, once started, keeps its start (AW50); before it a look with a clear point leaves 0, a look
    // without one starts it, never at 0; a search out of tests that found nothing changes nothing
    counterexamples = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        std::uint32_t const start = generator.Next() % 3 == 0 ? 0 : generator.Next();
        std::uint32_t const now = generator.Next() % 8 == 0 ? 0 : generator.Next();
        SafePoint best;
        best.found = generator.Next() % 3 != 0;
        best.clear = best.found && generator.Next() % 2;
        best.outOfTests = generator.Next() % 3 == 0;
        std::uint32_t const next = UnclearStart(start, best, now);
        bool const look = best.found || !best.outOfTests;
        if (start)
            counterexamples += next != start;
        else if (best.found && best.clear)
            counterexamples += next != 0;
        else if (look)
            counterexamples += next != (now ? now : 1u);
        else
            counterexamples += next != 0;
    }
    ReportAw9("memo unclear-clock", INVARIANT_CASES, counterexamples, SEED);

    // A ghost whose corpse lies on another map reaches the bound: its seconds come from the death edge or the memo's
    // clock, and past the bound the rule's step is one of the bound's (P1 at game level)
    counterexamples = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        DeadFacts facts = RandomDeadFacts(generator);
        PastLineOne(facts);
        facts.ownedByPlayer = false;
        facts.corpseHere = false;
        GhostClock clock;
        clock.edge = generator.Next() % 2;
        clock.sinceEdge = generator.Next() % (2 * GHOST_BOUND_SECONDS);
        clock.sinceMemo = generator.Next() % (2 * GHOST_BOUND_SECONDS);
        clock.sinceLogin = generator.Next() % 4 == 0 ? generator.Next() % (2 * GHOST_BOUND_SECONDS) : 100000;
        std::int64_t const since = std::min(clock.edge ? clock.sinceEdge : clock.sinceMemo, clock.sinceLogin);
        facts.ghostSeconds = static_cast<std::uint32_t>(GhostSecondsOf(clock));
        DeadStep const step = NextOfDead(facts);
        bool const bound = step.reason == DeadReason::WaitEnded &&
                           (step.act == DeadAct::HealerRevive || step.act == DeadAct::ReviveGrave ||
                            step.act == DeadAct::ReviveHere || step.act == DeadAct::TeleportGrave);
        counterexamples += facts.ghostSeconds != since;
        counterexamples += (since >= GHOST_BOUND_SECONDS) != bound;
    }
    ReportAw9("memo ghost-away-bound", INVARIANT_CASES, counterexamples, SEED);

    // Every step's `death` row, over every step, reason and kept cause: the oracle's table
    int rows = 0;
    counterexamples = 0;
    for (int a = 0; a < static_cast<int>(DeadAct::Count); ++a)
    {
        for (int r = 0; r < static_cast<int>(DeadReason::Count); ++r)
        {
            for (int h = 0; h < static_cast<int>(DeadReason::Count); ++h)
            {
                DeadStep const step{static_cast<DeadAct>(a), static_cast<DeadReason>(r)};
                DeadReason const kept = static_cast<DeadReason>(h);
                bool const bound = step.reason == DeadReason::WaitEnded || step.reason == DeadReason::NoWay;
                DeadReason const cause = bound ? step.reason : kept != DeadReason::None ? kept : step.reason;
                std::string causeWord = "none";
                for (DeadReason const c :
                     {DeadReason::CorpseAway, DeadReason::CorpseRunsExhausted, DeadReason::CorpseCamped,
                      DeadReason::NoPath, DeadReason::NoClearPoint, DeadReason::WaitEnded, DeadReason::DeadlyGround,
                      DeadReason::NoWay, DeadReason::GraveDanger})
                {
                    if (cause == c)
                        causeWord = Word(c);
                }
                std::string way = "none";
                std::string reason = "none";
                if (step.act == DeadAct::WalkCorpse || step.act == DeadAct::WalkPoint)
                    way = "corpse_walk", reason = step.reason == DeadReason::ReachedHolds  ? "reached_holds"
                                                  : step.reason == DeadReason::GraveDanger ? "grave_danger"
                                                                                           : "moving";
                else if (step.act == DeadAct::Wait && step.reason == DeadReason::NoClearPoint)
                    way = "wait", reason = "no_clear_point";
                else if (step.act == DeadAct::Wait && step.reason == DeadReason::NoHealer)
                    way = "wait", reason = "no_healer";
                else if (step.act == DeadAct::Wait && step.reason == DeadReason::Player)
                    way = "wait", reason = "player";
                else if (step.act == DeadAct::Wait && step.reason == DeadReason::NoPath)
                    way = "wait", reason = "no_path";
                else if (step.act == DeadAct::Wait && step.reason == DeadReason::GraveDanger)
                    way = "wait", reason = "grave_danger";
                else if (step.act == DeadAct::WalkGrave)
                    way = "healer_walk", reason = causeWord;
                else if (step.act == DeadAct::TeleportGrave)
                    way = "teleport", reason = causeWord;
                else if (step.act == DeadAct::WaitGrave && step.reason == DeadReason::NoHealer)
                    way = "healer_wait", reason = "no_healer";
                else if (step.act == DeadAct::WaitGrave && step.reason == DeadReason::Seen)
                    way = "blocked", reason = "seen";
                WorldTravel::GhostWayResult const row = DeathRowOf(step, kept);
                counterexamples +=
                    way != WorldTravel::GhostWayWord(row.Way) || reason != WorldTravel::GhostReasonWord(row.Reason);
                ++rows;
            }
        }
    }
    std::printf("AW9 every death row: %d steps, %d counterexamples\n", rows, counterexamples);
    Check(counterexamples == 0, "AW9 every death row as the oracle's table");
}
// AW31: the world log's hooks on the rules of DeathEdgeRules.h, as WorldLogHooks.cpp runs them for one player. A
// kill hook names the killer and writes the killer's side (QuestStatDeath, NoteTravelDeath, PvpKill) once per life;
// the edge writes the rows; a resurrect writes a still-named death's rows first, then its own; a kill hook whose
// victim a battleground's end revived first (alive, out of the redemption form) writes the rows itself
struct EdgePlayer
{
    DeathEdge::Killer life;
    std::vector<std::string> rows;  // Death:<word> PvpDeath Resurrect, in order
    int sides = 0;                  // the killer's side written

    void Kill(DeathEdge::Kind kind, std::uint32_t id, bool alive = false, bool form = false)
    {
        DeathEdge::Killer killer;
        killer.kind = kind;
        killer.id = id;
        killer.entry = id;
        killer.unit = id;
        if (!DeathEdge::Name(life, killer))
            return;
        ++sides;
        if (DeathEdge::RowsAtKillHook(alive, form))
            Write();
    }

    void Write()
    {
        DeathEdge::Killer const killer = DeathEdge::Take(life);
        rows.push_back(std::string("Death:") + DeathEdge::DeathWord(killer.kind));
        if (DeathEdge::IsPvp(killer.kind))
            rows.push_back("PvpDeath");
    }

    void Edge() { Write(); }

    void Resurrect()
    {
        if (DeathEdge::RowsAtResurrect(life))
            Write();
        rows.push_back("Resurrect");
    }
};

using Rows = std::vector<std::string>;

void TestDeathEdgeFixed()
{
    using DeathEdge::Kind;
    Check(DeathEdge::KindOf(true, true, false) == Kind::Environment, "AW31 a player's kill of itself: environment");
    Check(DeathEdge::KindOf(true, false, true) == Kind::Player, "AW31 a player's kill: player");
    Check(DeathEdge::KindOf(false, false, false) == Kind::Creature, "AW31 a creature's kill: creature");
    Check(DeathEdge::KindOf(false, false, true) == Kind::PlayerPet, "AW31 a pet's kill: player_pet");
    Check(std::strcmp(DeathEdge::DeathWord(Kind::None), "unknown") == 0, "AW31 no killer named: unknown");
    DeathEdge::Killer fell{Kind::Environment, 0, 0, 0};
    DeathEdge::Killer slain{Kind::Creature, 1, 1, 1};
    DeathEdge::Drown(fell);
    DeathEdge::Drown(slain);
    Check(fell.kind == Kind::Drowned && std::strcmp(DeathEdge::DeathWord(fell.kind), "drowned") == 0 &&
              !DeathEdge::IsPvp(fell.kind) && slain.kind == Kind::Creature,
          "WM2 drowning names a self kill drowned, no other killer");
    Check(DeathEdge::IsPvp(Kind::Player) && DeathEdge::IsPvp(Kind::PlayerPet) && !DeathEdge::IsPvp(Kind::Creature) &&
              !DeathEdge::IsPvp(Kind::Environment) && !DeathEdge::IsPvp(Kind::None),
          "AW31 PvpDeath for a player's and a pet's kill only");

    Check(DeathEdge::RowsAtKillHook(true, false) && !DeathEdge::RowsAtKillHook(true, true) &&
              !DeathEdge::RowsAtKillHook(false, false) && !DeathEdge::RowsAtKillHook(false, true),
          "AW31 a kill hook writes the rows only for a victim revived out of the redemption form");

    // The rows carry the first killer's ids (the Death row's ref, the DeathScene's entry, the unit found again at the
    // edge), and the name ends whole
    DeathEdge::Killer named;
    Check(DeathEdge::Name(named, {Kind::Creature, 11, 22, 33}) && !DeathEdge::Name(named, {Kind::Player, 44, 55, 66}) &&
              named.kind == Kind::Creature && named.id == 11 && named.entry == 22 && named.unit == 33,
          "AW31 the first killer's ids stay through a second kill hook");
    DeathEdge::Killer const taken = DeathEdge::Take(named);
    Check(taken.kind == Kind::Creature && taken.id == 11 && taken.entry == 22 && taken.unit == 33 &&
              named.kind == Kind::None && named.id == 0 && named.entry == 0 && named.unit == 0,
          "AW31 the rows take the first killer's ids and leave no name");

    // Spirit of Redemption: two Unit::Kill in one life, one edge at the form's end: the first killer, once
    EdgePlayer priest;
    priest.Kill(Kind::Creature, 525, true, true);
    priest.Kill(Kind::Player, 7);
    priest.Edge();
    priest.Resurrect();
    Check(priest.rows == Rows{"Death:creature", "Resurrect"} && priest.sides == 1,
          "AW31 Spirit of Redemption killed twice: one Death creature, the killer's side once");

    // A death no kill hook sees: unknown at the edge, no killer's side; the next life is named afresh
    EdgePlayer unseen;
    unseen.Edge();
    unseen.Resurrect();
    unseen.Kill(Kind::Player, 9);
    unseen.Edge();
    unseen.Resurrect();
    Check(
        unseen.rows == Rows{"Death:unknown", "Resurrect", "Death:player", "PvpDeath", "Resurrect"} && unseen.sides == 1,
        "AW31 an unseen death writes unknown and leaves the next life unnamed");

    // A bot revived before its edge: the resurrect writes the death's rows first; no edge follows
    EdgePlayer early;
    early.Kill(Kind::PlayerPet, 11);
    early.Resurrect();
    Check(early.rows == Rows{"Death:player_pet", "PvpDeath", "Resurrect"} && early.life.kind == Kind::None,
          "AW31 revived before the edge: Death, PvpDeath, then Resurrect, the name ended");

    // A battleground that ends at the kill revives the victim before the kill hooks: Resurrect, then the rows at the
    // hook, and no name left for the next life
    EdgePlayer arena;
    arena.Resurrect();
    arena.Kill(Kind::Player, 13, true, false);
    arena.Kill(Kind::Creature, 2);
    arena.Edge();
    Check(arena.rows == Rows{"Resurrect", "Death:player", "PvpDeath", "Death:creature"} && arena.sides == 2,
          "AW31 revived by a battleground's end: the hook writes the rows, the next life is named afresh");

    // Two players: a name stays with its own player
    EdgePlayer one;
    EdgePlayer two;
    one.Kill(Kind::Creature, 1);
    two.Edge();
    one.Edge();
    Check(two.rows == Rows{"Death:unknown"} && one.rows == Rows{"Death:creature"},
          "AW31 a killer named for one player is not another's");
}

// Generated lives: each death one of the core's paths (a kill and the edge; Spirit of Redemption killed again or
// left to the form's end; a death no hook sees; a revive before the edge), for several players interleaved. Every
// death writes one Death row before its Resurrect, with the first killer's word or unknown, PvpDeath for a player's
// or a pet's kill, and the killer's side once per named life
void TestDeathEdgeGenerated()
{
    using DeathEdge::Kind;
    constexpr int PLAYERS = 4;
    constexpr int CASES = 2000;
    enum Step : std::uint8_t
    {
        KILL,
        KILL_FORM,     // the victim stays up in the redemption form
        KILL_REVIVED,  // a battleground's end revived the victim before the hooks
        EDGE,
        RESURRECT
    };
    Generator generator;
    std::uint32_t const seed = generator.state;
    int counterexamples = 0;
    for (int c = 0; c < CASES; ++c)
    {
        std::array<EdgePlayer, PLAYERS> players;
        std::array<Rows, PLAYERS> expected;
        std::array<int, PLAYERS> sides{};
        std::array<std::vector<std::pair<Step, Kind>>, PLAYERS> events;
        for (int p = 0; p < PLAYERS; ++p)
        {
            int const deaths = 1 + static_cast<int>(generator.Next() % 5);
            for (int d = 0; d < deaths; ++d)
            {
                Kind const first = static_cast<Kind>(1 + generator.Next() % 4);
                Kind const second = static_cast<Kind>(1 + generator.Next() % 4);
                // 0 a kill and its edge, 1 killed again in the redemption form, 2 the form's end, 3 a death no hook
                // sees, 4 revived before the edge, 5 revived by a battleground's end before the kill hooks
                std::uint32_t const path = generator.Next() % 6;
                if (path == 5)
                {
                    events[p].push_back({RESURRECT, Kind::None});
                    events[p].push_back({KILL_REVIVED, first});
                    expected[p].push_back("Resurrect");
                    expected[p].push_back(std::string("Death:") + DeathEdge::DeathWord(first));
                    if (DeathEdge::IsPvp(first))
                        expected[p].push_back("PvpDeath");
                    ++sides[p];
                    continue;
                }
                if (path == 3)
                {
                    events[p].push_back({EDGE, Kind::None});
                    expected[p].push_back("Death:unknown");
                }
                else
                {
                    events[p].push_back({path == 1 || path == 2 ? KILL_FORM : KILL, first});
                    if (path == 1)
                        events[p].push_back({KILL, second});
                    if (path != 4)
                        events[p].push_back({EDGE, Kind::None});
                    expected[p].push_back(std::string("Death:") + DeathEdge::DeathWord(first));
                    if (DeathEdge::IsPvp(first))
                        expected[p].push_back("PvpDeath");
                    ++sides[p];
                }
                events[p].push_back({RESURRECT, Kind::None});
                expected[p].push_back("Resurrect");
            }
        }
        std::array<std::size_t, PLAYERS> next{};
        for (;;)
        {
            int left = 0;
            for (int p = 0; p < PLAYERS; ++p)
                left += next[p] < events[p].size() ? 1 : 0;
            if (!left)
                break;
            int p = static_cast<int>(generator.Next() % PLAYERS);
            while (next[p] >= events[p].size())
                p = (p + 1) % PLAYERS;
            auto const [step, kind] = events[p][next[p]++];
            if (step == KILL || step == KILL_FORM || step == KILL_REVIVED)
                players[p].Kill(kind, static_cast<std::uint32_t>(p + 1), step != KILL, step == KILL_FORM);
            else if (step == EDGE)
                players[p].Edge();
            else
                players[p].Resurrect();
        }
        bool bad = false;
        for (int p = 0; p < PLAYERS; ++p)
            bad = bad || players[p].rows != expected[p] || players[p].sides != sides[p] ||
                  players[p].life.kind != Kind::None;
        if (bad && ++counterexamples <= 3)
            std::printf("AW31 counterexample: case %d (seed %u)\n", c, seed);
    }
    std::printf("AW31 invariant one death one row: %d cases, %d counterexamples (seed %u)\n", CASES, counterexamples,
                seed);
    Check(counterexamples == 0, "AW31 every generated death writes its rows once");
}

// The cells of a line: every separator starts a cell, so an empty last cell (a fight with no enemy row) still counts
std::vector<std::string> Cells(std::string const& text, char separator)
{
    std::vector<std::string> cells;
    std::size_t start = 0;
    for (std::size_t at = text.find(separator); at != std::string::npos; at = text.find(separator, start))
    {
        cells.push_back(text.substr(start, at - start));
        start = at + 1;
    }
    cells.push_back(text.substr(start));
    return cells;
}

int ColumnOf(std::vector<std::string> const& head, char const* name)
{
    for (std::size_t i = 0; i < head.size(); ++i)
        if (head[i] == name)
            return static_cast<int>(i);
    return -1;
}

// AW10's fixture: the intentional fights of the boundary run with their outcome (tools/awareness/boundary.js --tsv).
// One line per fight under a header line; the columns carry what a judgement needs at the fight's start (the bot's
// level, class, item level, health and power, the group, guards and allies, the enemies' level difference, rank,
// caster, kind, unit type, reason and second in the fight as `diff:rank:caster:kind:unit:reason:secs` joined by `;`)
// and the outcome (alive: won, died: lost) with the lowest health. AW12 replays the judgement over it; here the file
// is only read and counted
void TestFightFixture(char const* file)
{
    std::ifstream in(file);
    std::string line;
    if (!in || !std::getline(in, line))
    {
        std::printf("AW10 fixture: no data (%s)\n", file);
        Check(false, "fixture: tests/data/aw-fights.tsv is read");
        return;
    }
    std::vector<std::string> const head = Cells(line, '\t');
    int const outcome = ColumnOf(head, "outcome");
    int const level = ColumnOf(head, "level");
    int const enemies = ColumnOf(head, "enemy_list");
    Check(head.size() >= 27 && outcome >= 0 && level >= 0 && enemies >= 0, "fixture: the header names its columns");
    if (outcome < 0 || level < 0 || enemies < 0)
        return;
    int fights = 0;
    int won = 0;
    int lost = 0;
    int badLines = 0;
    while (std::getline(in, line))
    {
        std::vector<std::string> const cells = Cells(line, '\t');
        if (cells.size() != head.size() || (cells[outcome] != "alive" && cells[outcome] != "died") ||
            std::atoi(cells[level].c_str()) <= 0)
        {
            ++badLines;
            continue;
        }
        ++fights;
        if (cells[outcome] == "alive")
            ++won;
        else
            ++lost;
    }
    std::printf("AW10 fixture: %d fights, %d won, %d lost\n", fights, won, lost);
    Check(fights > 0, "fixture: tests/data/aw-fights.tsv holds fights");
    Check(badLines == 0, "fixture: every line has the header's columns and an outcome");
}

// AW12 (INTERFACE.md §3.8): the strength of a side, `sides` and `target`

void ReportAw12(char const* name, int cases, int counterexamples, std::uint32_t seed)
{
    std::printf("AW12 invariant %s: %d cases, %d counterexamples (seed %u)\n", name, cases, counterexamples, seed);
    Check(cases >= INVARIANT_CASES && counterexamples == 0, name);
}

// AW53's oracle of the join on the approach (§3.9 part 3), by samples: 1 when a sampled point of the approach lies
// within the unit's reach plus the margin of its ground (§3.2: its route ahead, its home when evading, its place,
// against its estimate's disc) or of its wander disc; -1 when every sample lies farther by more than the sampling's
// error (a distance to a set changes by at most the step between two samples) or the unit does not count; 0 between
// AT1a: a unit neither the bot's place nor the approach's end sees is -1; a sample counts only within the unit's
// height band of the ground it measures from (a sample nearer the band's edge than one step's rise is the edge's:
// it can decide no join, never a join); a wanderer's disc counts only where its pace lets it come within its reach
// plus the margin of the approach on the map, sampled the same way
int SampledJoin(Seen const& unit, Approach const& approach)
{
    if (!CountsForPoint(unit) || Fights(unit) || (!unit.inSight && !unit.endSees))
        return -1;
    constexpr int SAMPLES = 2000;
    constexpr float FAR = 1.0e9f;
    double const dx = double(approach.toX) - approach.fromX;
    double const dy = double(approach.toY) - approach.fromY;
    double const dz = double(approach.toZ) - approach.fromZ;
    float const groundZ = unit.busy == Busy::Evading ? unit.homeZ : unit.z;
    float const slack = static_cast<float>(std::fabs(dz) / SAMPLES) + 0.01f;
    bool const paced = unit.wanderSpeed > 0.0f && approach.seconds > 0.0f;
    float const paceRadius = paced ? unit.estimateRadius + unit.wanderSpeed * approach.seconds : 0.0f;
    // The least over the samples inside the band (sure) and inside the band widened by the slack (edge)
    float groundSure = FAR;
    float groundEdge = FAR;
    float wanderSure = FAR;
    float wanderEdge = FAR;
    float pace = paced ? FAR : -FAR;
    for (int k = 0; k <= SAMPLES; ++k)
    {
        double const t = static_cast<double>(k) / SAMPLES;
        float const x = static_cast<float>(approach.fromX + t * dx);
        float const y = static_cast<float>(approach.fromY + t * dy);
        float const z = static_cast<float>(approach.fromZ + t * dz);
        float const planar = std::max(0.0f, GroundDistance(unit, x, y) - unit.estimateRadius);
        float const ground = std::hypot(planar, groundZ - z) - unit.reachYards;
        if (std::fabs(groundZ - z) <= unit.bandYards - slack)
            groundSure = std::min(groundSure, ground);
        if (std::fabs(groundZ - z) <= unit.bandYards + slack)
            groundEdge = std::min(groundEdge, ground);
        if (unit.wanderYards > 0.0f)
        {
            float const disc = std::max(0.0f, PlanarDistance(unit.homeX, unit.homeY, x, y) - unit.wanderYards);
            float const wander = std::hypot(disc, unit.homeZ - z) - unit.reachYards;
            if (std::fabs(unit.homeZ - z) <= unit.bandYards - slack)
                wanderSure = std::min(wanderSure, wander);
            if (std::fabs(unit.homeZ - z) <= unit.bandYards + slack)
                wanderEdge = std::min(wanderEdge, wander);
        }
        if (paced)
            pace = std::min(pace, PlanarDistance(unit.x, unit.y, x, y) - paceRadius - unit.reachYards);
    }
    float const error = static_cast<float>(std::sqrt(dx * dx + dy * dy + dz * dz) / SAMPLES) + 0.01f;
    float const in = POINT_MARGIN_YARDS - 0.01f;
    float const out = POINT_MARGIN_YARDS + error;
    if (groundSure <= in || (wanderSure <= in && pace <= in))
        return 1;
    bool const groundOut = groundEdge > out;
    bool const wanderOut = unit.wanderYards <= 0.0f || wanderEdge > out || pace > out;
    return groundOut && wanderOut ? -1 : 0;
}

// §3.8's join by reach as it stood: the target's place or the bot's, from the unit's ground
bool OldJoin(Seen const& unit, Approach const& approach)
{
    auto reaches = [&unit](float x, float y, float z)
    {
        float const planar = std::max(0.0f, GroundDistance(unit, x, y) - unit.estimateRadius);
        float const groundZ = unit.busy == Busy::Evading ? unit.homeZ : unit.z;
        return std::hypot(planar, groundZ - z) - unit.reachYards <= POINT_MARGIN_YARDS;
    };
    return CountsForPoint(unit) && !Fights(unit) &&
           (reaches(approach.toX, approach.toY, approach.toZ) ||
            reaches(approach.fromX, approach.fromY, approach.fromZ));
}

// An enemy creature of this level difference and rank at the bot's place and full health, no reach, fighting the
// unit of the guid `fights` (0: idle)
Seen Foe(std::uint64_t guid, int levelDiff = 0, std::uint64_t fights = 0, Rank rank = Rank::Normal)
{
    Seen unit = Unit(guid, Side::Enemy, fights);
    unit.levelDiff = static_cast<std::int16_t>(levelDiff);
    unit.rank = rank;
    return unit;
}

// An ally of this kind at this place, of the bot's level at full health: a player, or a creature for a guard or a
// creature. §3.8's examples weigh every player at 2.5, so a group member is worth 2.5 (WS16c: its own worth)
Seen Friend(std::uint64_t guid, Kind kind, float x = 0.0f, float y = 0.0f, std::uint64_t fights = 0)
{
    Seen unit = Unit(guid, Side::Ally, fights);
    unit.kind = kind;
    unit.worthHundredths = kind == Kind::Group ? 250 : 0;
    unit.type = kind == Kind::Guard || kind == Kind::Creature ? UnitType::Creature : UnitType::Player;
    unit.x = x;
    unit.y = y;
    return unit;
}

// The bot at 0 0 0 with this health, fighting the unit of the guid `botFights`; the units in the given order (no
// Admit), the links set
Picture Linked(std::vector<Seen> const& units, float botHealth = 100.0f, std::uint64_t botFights = 0)
{
    Picture picture;
    picture.self.guid = BOT;
    picture.self.level = 40;
    picture.self.healthPct = botHealth;
    picture.self.fightsGuid = botFights;
    // §3.8's examples weigh a bot at 2.5; the worth's start 2.0 is tested by name (AW53)
    picture.self.worth = 2.5;
    for (Seen const& unit : units)
        if (picture.count < PICTURE_SIZE)
            picture.units[picture.count++] = unit;
    LinkUp(picture);
    return picture;
}

UnitList ListOf(Picture const& picture, std::vector<std::uint64_t> const& guids)
{
    UnitList list;
    for (std::uint64_t guid : guids)
        if (list.size < PICTURE_SIZE)
            list.refs[list.size++] = SlotOf(picture, guid);
    return list;
}

// The engine's call as the game side asks it (Awareness::JoinersIn), its place part at the engine's default radius
constexpr float ASSIST_YARDS = 10.0f;

UnitList CallOf(Picture const& picture, std::int16_t target)
{
    UnitList list;
    if (target < 0 || target >= picture.count)
        return list;
    for (std::size_t i = 0; i < picture.count; ++i)
        if (WouldAssistByPlace(picture.units[i], picture.units[target], ASSIST_YARDS))
            list.refs[list.size++] = static_cast<std::int16_t>(i);
    return list;
}

// `target` for the bot at the unit of this guid, these units named by the call
TargetAnswer TargetAt(Picture const& picture, std::uint64_t target, std::vector<std::uint64_t> const& joins = {})
{
    return JudgeTarget(picture, THE_BOT, SlotOf(picture, target), ListOf(picture, joins));
}

// AW53: the part of the bot a take weighs, by the rule's own words: W x sqrt(max(0, health - reserve)), thousandths
std::uint32_t KeptBot(double worth, float health, double reserve)
{
    double const share = std::clamp(static_cast<double>(health), 0.0, 100.0) / 100.0 - reserve;
    return static_cast<std::uint32_t>(std::lround(1000.0 * worth * std::sqrt(std::max(0.0, share))));
}

bool Answered(TargetAnswer const& answer, bool take, TargetReason reason, std::uint32_t ours, std::uint32_t weight)
{
    return answer.take == take && answer.reason == reason && answer.ours == ours && answer.weight == weight;
}

// AW7's Takeable as it stood, to show that the new one holds wherever it held
bool OldTakeable(PointAnswer const& answer)
{
    return answer.inView && answer.reaching == 1 && answer.topLevelDiff <= 0 && answer.topRank == Rank::Normal;
}

// The rule's numbers and §3.8's examples (a bot alone at full health is worth 2.5), the joins, the words
void TestStrengthFixed()
{
    Check(Strength(1.0, 0, 100.0f) == 1000 && CreatureStrength(Rank::Elite, 0) == 2000 &&
              CreatureStrength(Rank::Rare, 0) == 2000 && CreatureStrength(Rank::Boss, 0) == 20000,
          "strength: an ordinary creature of the bot's level is 1000, an elite or a rare 2000, a boss 20000");
    Check(CreatureStrength(Rank::Normal, 1) == 1200 && CreatureStrength(Rank::Normal, -1) == 833 &&
              CreatureStrength(Rank::Normal, 5) == 2488 && CreatureStrength(Rank::Normal, 6) == 2986 &&
              CreatureStrength(Rank::Normal, -5) == 402,
          "strength: times 1.2 for every level above the bot, divided for every level below");
    Check(CreatureStrength(Rank::Normal, 25) == CreatureStrength(Rank::Normal, 20) &&
              CreatureStrength(Rank::Normal, -30) == CreatureStrength(Rank::Normal, -20) &&
              CreatureStrength(Rank::Normal, 20) > CreatureStrength(Rank::Normal, 19),
          "strength: the level difference is read between -20 and +20");
    Check(CreatureStrength(Rank::Normal, 0, 25.0f) == 500 && CreatureStrength(Rank::Normal, 0, 0.0f) == 0,
          "strength: the health share enters by its square root");
    Check(Self{}.worth == WORTH_START && WORTH_START == 2.0 && StrengthOf(Self{}) == 2000,
          "strength: a bot at login is worth the start, 2.0");
    Self self;
    self.worth = 2.5;
    bool bot = StrengthOf(self) == 2500;
    self.healthPct = 50.0f;
    bot = bot && StrengthOf(self) == 1768;
    self.healthPct = 30.0f;
    bot = bot && StrengthOf(self) == 1369;
    self.healthPct = 16.0f;
    bot = bot && StrengthOf(self) == 1000;
    self.healthPct = 15.9f;
    bot = bot && StrengthOf(self) < 1000;
    Check(bot, "strength: a bot worth 2.5 is 2.5 at full health, 1.77 at half, 1.37 at 30 %, under 1 under 16 %");
    Seen player = Foe(2);
    player.type = UnitType::Player;
    Seen pet = Foe(3, 0, 0, Rank::Boss);
    pet.type = UnitType::Pet;
    Check(StrengthOf(player) == 2500 && StrengthOf(pet) == 0 && StrengthOf(WithBusy(Foe(4), Busy::Dead)) == 0,
          "strength: another player is worth otherPlayer's 2.5, a pet nothing, a dead unit nothing");

    // A bot worth 2.5 alone at full health, weighed at its health less the reserve (AW53): 2.041
    // AT4a: the weight is the fight's price, the root of 1 + 2 + ... + n for n creatures of the bot's level
    Check(Answered(TargetAt(Linked({Foe(101), Foe(102, 0, BOT)}), 101), true, TargetReason::None, 2041, 1732),
          "target: two creatures of the bot's level are taken");
    Check(Answered(TargetAt(Linked({Foe(101), Foe(102, 0, BOT), Foe(103, 0, BOT)}), 101), false, TargetReason::Many,
                   2041, 2449),
          "target: three are left, many");
    Check(Answered(TargetAt(Linked({Foe(101, -1), Foe(102, -1, BOT), Foe(103, -1, BOT), Foe(104, -1, BOT)}), 101),
                   false, TargetReason::Many, 2041, 2635),
          "target: four one level below (the root of 10 over 1.2) are left, many (AT4a: three weigh as much as the bot "
          "keeps)");
    Check(Answered(TargetAt(Linked({Foe(101, 3)}), 101), true, TargetReason::None, 2041, 1728) &&
              Answered(TargetAt(Linked({Foe(101, 4)}), 101), false, TargetReason::Strong, 2041, 2074),
          "target: one creature three levels above is taken, four above is left, strong");
    Check(TargetAt(Linked({Foe(101, 0, 0, Rank::Elite)}, 98.0f), 101).take &&
              Answered(TargetAt(Linked({Foe(101, 0, 0, Rank::Elite)}, 97.0f), 101), false, TargetReason::Strong,
                       KeptBot(2.5, 97.0f, RESERVE), 2000),
          "target: an elite of the bot's level is taken from 98 % health on");
    Check(Answered(TargetAt(Linked({Foe(101, 2, 0, Rank::Elite)}), 101), false, TargetReason::Strong, 2041, 2880),
          "target: an elite two levels above is left, strong");
    Check(TargetAt(Linked({Foe(101)}, 50.0f), 101).take &&
              Answered(TargetAt(Linked({Foe(101)}, 49.0f), 101), false, TargetReason::Strong,
                       KeptBot(2.5, 49.0f, RESERVE), 1000),
          "target: one creature of the bot's level is taken down to 50 % health, left at 49 %");
    // AT4a: nine creatures weigh the root of 45, ten the root of 55
    std::vector<Seen> nine{Foe(101)};
    for (std::uint64_t guid = 102; guid < 110; ++guid)
        nine.push_back(Foe(guid, 0, BOT));
    std::vector<Seen> ten = nine;
    ten.push_back(Foe(110, 0, BOT));
    std::vector<Seen> nineHelped = nine;
    std::vector<Seen> tenHelped = ten;
    for (std::vector<Seen>* units : {&nineHelped, &tenHelped})
    {
        units->push_back(Friend(201, Kind::Group, 10.0f, 0.0f));
        units->push_back(Friend(202, Kind::Group, 0.0f, 25.0f));
    }
    Check(Answered(TargetAt(Linked(nineHelped), 101), true, TargetReason::None, 7041, 6708) &&
              Answered(TargetAt(Linked(tenHelped), 101), false, TargetReason::Many, 7041, 7416) &&
              !TargetAt(Linked(nine), 101).take,
          "target: with two members of its group within 30 yd a bot takes up to 7.04, alone it leaves 9");
    std::vector<Seen> const guarded{Foe(101),
                                    Foe(102, 0, BOT),
                                    Foe(103, 0, BOT),
                                    Friend(201, Kind::Guard, 5.0f, 0.0f),
                                    Friend(202, Kind::Player, 0.0f, 5.0f),
                                    Friend(203, Kind::Creature, 5.0f, 5.0f)};
    Check(Answered(TargetAt(Linked(guarded), 101), false, TargetReason::Many, 2041, 2449),
          "target: a guard, a player or a creature that only stands near gives no help");
    Seen far = Friend(201, Kind::Group, 25.0f, 0.0f);
    far.estimateRadius = 6.0f;
    Check(!TargetAt(Linked({Foe(101), Foe(102, 0, BOT), Foe(103, 0, BOT), far}), 101).take,
          "target: a member whose disc reaches past 30 yd does not help");

    // Unknown targets; another unit asking
    Picture const one = Linked({Foe(101), WithBusy(Foe(102), Busy::Dead), Friend(201, Kind::Group)});
    TargetAnswer const missing = TargetAt(one, 999);
    TargetAnswer const dead = TargetAt(one, 102);
    TargetAnswer const itself = JudgeTarget(one, SlotOf(one, 201), SlotOf(one, 201), UnitList{});
    Check(!missing.take && missing.reason == TargetReason::Unknown && !dead.take &&
              dead.reason == TargetReason::Unknown && !itself.take && itself.reason == TargetReason::Unknown,
          "target: a unit not in the picture, a dead one or the asking unit itself is unknown: leave");
    Check(Answered(JudgeTarget(one, SlotOf(one, 201), SlotOf(one, 101), UnitList{}), true, TargetReason::None, 2041,
                   1000),
          "target: asked for a member of the group, the member is the unit that would attack, less the reserve");

    // The joins: named by the call and in reach once; a unit that fights does not join; none for a player or a pet
    Seen caller = Foe(102);
    caller.y = 8.0f;
    caller.reachYards = 20.0f;
    Picture const call = Linked({Foe(101), caller, Foe(103, 0, 201), Friend(201, Kind::Player, 40.0f, 0.0f, 103)});
    TargetAnswer const once = TargetAt(call, 101, {102, 102, 103, 101});
    Check(Answered(once, true, TargetReason::None, 2041, 1732) && once.joins.size == 1 &&
              once.joins.refs[0] == SlotOf(call, 102),
          "target: a joiner named twice and in reach joins once; a unit that fights someone does not join");
    Seen enemyPlayer = Foe(101);
    enemyPlayer.type = UnitType::Player;
    Seen enemyPet = Foe(101);
    enemyPet.type = UnitType::Pet;
    TargetAnswer const atPlayer = TargetAt(Linked({enemyPlayer, caller}), 101, {102});
    TargetAnswer const atPet = TargetAt(Linked({enemyPet, caller}), 101, {102});
    Check(Answered(atPlayer, false, TargetReason::Strong, 2041, 2500) && !atPlayer.joins.size &&
              Answered(atPet, true, TargetReason::None, 2041, 0) && !atPet.joins.size,
          "target: asked about a player or a pet, nobody joins (nothing learned is read)");

    // Named by the call alone (no reach), a unit joins; a dead one named does not
    Picture const called = Linked({Foe(101), Foe(102), WithBusy(Foe(103), Busy::Dead)});
    TargetAnswer const byCall = TargetAt(called, 101, {102, 103});
    Check(Answered(byCall, true, TargetReason::None, 2041, 1732) && byCall.joins.size == 1 &&
              byCall.joins.refs[0] == SlotOf(called, 102) && !TargetAt(called, 101).joins.size,
          "target: a unit named by the call joins without a reach; a dead one named does not");
    // By reach at the target's place and at the bot's own; through the disc of an estimate; an evading creature from
    // its home, at its home's height
    Seen aimed = Foe(101);
    aimed.x = 60.0f;
    Seen byTarget = Foe(102);
    byTarget.x = 75.0f;
    byTarget.reachYards = 14.0f;
    Seen byBot = Foe(103);
    byBot.x = -10.0f;
    byBot.reachYards = 8.0f;
    Seen vague = Foe(104);
    vague.x = 60.0f;
    vague.y = 30.0f;
    vague.reachYards = 10.0f;
    vague.known = Known::Remembered;
    vague.estimateRadius = 18.0f;
    Seen evading = WithBusy(Foe(105), Busy::Evading);
    evading.x = 62.0f;
    evading.z = 20.0f;
    evading.homeX = 62.0f;
    evading.reachYards = 5.0f;
    TargetAnswer const byReach = TargetAt(Linked({aimed, byTarget, byBot}), 101);
    TargetAnswer const byDisc = TargetAt(Linked({aimed, vague}), 101);
    TargetAnswer const byHome = TargetAt(Linked({aimed, evading}), 101);
    Check(Answered(byReach, false, TargetReason::Many, 2041, 2449) && byReach.joins.size == 2 &&
              byDisc.joins.size == 1 && byDisc.weight == 1732 && byHome.joins.size == 1 && byHome.weight == 1732,
          "target: by reach at the target's place or the bot's, through an estimate's disc, an evading creature from "
          "its home");
    // Step 1 on the picture as it would be: the bot fights the target, an idle target the bot
    UnitList noneJoined;
    Picture const asTaken = AsTaken(Linked({Foe(101)}), THE_BOT, 0, UnitList{}, noneJoined);
    Check(asTaken.self.fightsGuid == 101 && Fights(asTaken.units[0]) && asTaken.units[0].fightsGuid == BOT &&
              !noneJoined.size,
          "target: the bot is given the target, an idle target the bot");

    // sides: a unit in no fight holds with theirs 0; an owner is not in a fight through its pet
    Seen owner = Foe(201);
    owner.type = UnitType::Player;
    Seen ownersPet = Foe(202, 0, BOT);
    ownersPet.type = UnitType::Pet;
    ownersPet.ownerGuid = 201;
    Picture const pets = Linked({owner, ownersPet});
    SidesAnswer const botSides = JudgeSides(pets, THE_BOT);
    SidesAnswer const ownerSides = JudgeSides(pets, SlotOf(pets, 201));
    Check(botSides.holds && botSides.ours == 2500 && botSides.theirs == 0 && botSides.enemies.size == 1 &&
              ownerSides.holds && ownerSides.ours == 2500 && ownerSides.theirs == 0 && !ownerSides.enemies.size,
          "sides: a pet weighs nothing and its owner is not in its fight; a unit in no fight holds");

    // Takeable reads the weight
    auto pointWith = [](std::vector<Seen> units)
    {
        for (Seen& unit : units)
        {
            unit.x = 30.0f;
            unit.reachYards = 10.0f;
        }
        return JudgePoint(Pictured(units), 30.0f, 0.0f);
    };
    PointAnswer const twoBelow = pointWith({Foe(301, -5), Foe(302, -5)});
    // AW55: at 2.5, whose rise line (1.02) keeps AW7's one creature of the bot's level
    double const at25 = STRENGTH.otherPlayer;
    Check(TakeableAtRise(twoBelow, at25) && twoBelow.weight == 2 * CreatureStrength(Rank::Normal, -5) &&
              TakeableAtRise(pointWith({Foe(301, -5, 0, Rank::Elite)}), at25) &&
              TakeableAtRise(pointWith({Foe(301)}), at25) &&
              !TakeableAtRise(pointWith({Foe(301, 0, 0, Rank::Elite)}), at25) && !TakeableAtRise(pointWith({}), at25),
          "point: two creatures or an elite five levels below are takeable, one of the bot's level too, an elite of "
          "its level or nobody not");
    PointAnswer heavier;
    heavier.weight = 1;
    PointAnswer supported;
    supported.support = 1;
    Check(!(heavier == PointAnswer{}) && !(supported == PointAnswer{}), "point: answers differ by weight and support");

    Check(AllWordsDistinct<TargetReason>() && !std::strcmp(Word(TargetReason::None), "none") &&
              !std::strcmp(Word(TargetReason::Strong), "strong") && !std::strcmp(Word(TargetReason::Many), "many") &&
              !std::strcmp(Word(TargetReason::Unknown), "unknown") && !std::strcmp(Word(TargetReason::Town), "town"),
          "target: the reason words are the plan's");
    SidesAnswer outweighed;
    outweighed.holds = false;
    TargetAnswer taken;
    taken.take = true;
    Check(!std::strcmp(Word(SidesAnswer{}), "holds") && !std::strcmp(Word(outweighed), "outweighed") &&
              !std::strcmp(Word(taken), "take") && !std::strcmp(Word(TargetAnswer{}), "leave"),
          "sides and target: the answer words are the plan's");
}

// A named case prints its name and result, so the output names each (PLAN AW12's exit)
void CheckNamed(bool ok, char const* what)
{
    std::printf("AW12 %s: %s\n", what, ok ? "passed" : "FAILED");
    Check(ok, what);
}

// PLAN AW12's four named cases, each answered from a hand-written picture alone
void TestAw12Named()
{
    // Towards allies: a hurt bot with two creatures on it, two members of its group 40 yd away, a camp beside the way
    Seen first = Foe(101, 0, BOT);
    first.x = 1.0f;
    first.reachYards = 10.0f;
    Seen second = Foe(102, 0, BOT);
    second.x = -1.0f;
    second.reachYards = 10.0f;
    std::vector<Seen> const way{first, second, Friend(201, Kind::Group, 40.0f, 0.0f),
                                Friend(202, Kind::Group, 40.0f, 3.0f)};
    std::vector<Seen> camp = way;
    for (std::uint64_t guid = 301; guid < 304; ++guid)
    {
        Seen tent = Foe(guid);
        tent.x = 18.0f + 2.0f * static_cast<float>(guid - 301);
        tent.y = 20.0f;
        tent.reachYards = 8.0f;
        camp.push_back(tent);
    }
    SidesAnswer const follows = JudgeSides(Linked(way, 40.0f, 101), THE_BOT);
    PointAnswer const byMembers = JudgePoint(Linked(way, 40.0f, 101), 38.0f, 0.0f);
    PointAnswer const cameFrom = JudgePoint(Linked(way, 40.0f, 101), -30.0f, 0.0f);
    CheckNamed(follows.theirs == 2000 && byMembers.support == 5000 && byMembers.support > follows.theirs &&
                   byMembers.clear && cameFrom.clear && cameFrom.weight == 0,
               "named, towards allies: the point by the members has a support above what follows the bot, the way back "
               "is clear");
    auto same = [](PointAnswer const& a, PointAnswer const& b)
    {
        return a.clear == b.clear && a.reaching == b.reaching && a.weight == b.weight && a.support == b.support &&
               a.inView == b.inView;
    };
    CheckNamed(same(JudgePoint(Linked(camp, 40.0f, 101), 38.0f, 0.0f), byMembers) &&
                   same(JudgePoint(Linked(camp, 40.0f, 101), -30.0f, 0.0f), cameFrom) &&
                   JudgeSides(Linked(camp, 40.0f, 101), THE_BOT).theirs == follows.theirs,
               "named, towards allies: the camp beside the way changes neither answer");
    std::vector<Seen> guards = way;
    for (std::size_t i : {std::size_t(2), std::size_t(3)})
    {
        guards[i].kind = Kind::Guard;
        guards[i].type = UnitType::Creature;
    }
    CheckNamed(JudgePoint(Linked(guards, 40.0f, 101), 38.0f, 0.0f).support == 0,
               "named, towards allies: a guard standing in the members' place gives no support");

    // An ally outnumbered: one member of a group of three with four creatures on it, the other with one
    std::vector<Seen> group{Friend(201, Kind::Group, 10.0f, 0.0f, 301), Friend(202, Kind::Group, -10.0f, 0.0f, 305)};
    for (std::uint64_t guid = 301; guid < 305; ++guid)
        group.push_back(Foe(guid, 0, 201));
    group.push_back(Foe(305, 0, 202));
    Picture const members = Linked(group);
    SidesAnswer const four = JudgeSides(members, SlotOf(members, 201));
    SidesAnswer const lone = JudgeSides(members, SlotOf(members, 202));
    CheckNamed(!four.holds && four.ours == 2500 && four.theirs == 4000 && lone.holds && lone.ours == 2500 &&
                   lone.theirs == 1000 && !std::strcmp(Word(four), "outweighed") && !std::strcmp(Word(lone), "holds"),
               "named, an ally outnumbered: four creatures on a member outweigh it, one does not");

    // Players on both sides: three players against two, with a creature among them
    Seen enemyOne = Foe(301, 0, 201);
    enemyOne.type = UnitType::Player;
    Seen enemyTwo = Foe(302, 0, 201);
    enemyTwo.type = UnitType::Player;
    Picture const players =
        Linked({Friend(201, Kind::Player, 0.0f, 0.0f, 301), Friend(202, Kind::Player, 0.0f, 0.0f, 301),
                Friend(203, Kind::Player, 0.0f, 0.0f, 302), enemyOne, enemyTwo, Foe(303, 0, 202)});
    SidesAnswer const ally = JudgeSides(players, SlotOf(players, 201));
    SidesAnswer const enemy = JudgeSides(players, SlotOf(players, 301));
    SidesAnswer const allyThree = JudgeSides(players, SlotOf(players, 203));
    SidesAnswer const enemyTwoSides = JudgeSides(players, SlotOf(players, 302));
    CheckNamed(ally.ours == 7500 && ally.theirs == 6000 && enemy.ours == ally.theirs && enemy.theirs == ally.ours &&
                   allyThree.ours == ally.ours && allyThree.theirs == ally.theirs && enemyTwoSides.ours == enemy.ours &&
                   enemyTwoSides.theirs == enemy.theirs && ally.holds && !enemy.holds,
               "named, players on both sides: the same two strengths asked from either side");

    // An enemy known and not seen: remembered within 15 yd of its last place
    Seen remembered = Foe(401);
    remembered.x = 40.0f;
    remembered.reachYards = 10.0f;
    remembered.known = Known::Remembered;
    remembered.estimateRadius = 15.0f;
    Seen lastSeen = remembered;
    lastSeen.known = Known::Seen;
    lastSeen.estimateRadius = 0.0f;
    PointAnswer const known = JudgePoint(Linked({remembered}), 20.0f, 0.0f);
    PointAnswer const atLastPlace = JudgePoint(Linked({lastSeen}), 20.0f, 0.0f);
    CheckNamed(
        !known.clear && known.weight == 1000 && atLastPlace.clear && atLastPlace.weight == 0,
        "named, an enemy known and not seen: its disc of 15 yd reaches a point its last place alone leaves clear");

    // The join in three dimensions: a neighbour 6 yd from the target and 12 yd above, its reach 8
    Seen aim = Foe(1);
    aim.x = 60.0f;
    Seen above = Foe(2);
    above.x = 66.0f;
    above.z = 12.0f;
    above.reachYards = 8.0f;
    Picture const slope = Linked({aim, above});
    Seen level = above;
    level.z = 0.0f;
    Picture const flat = Linked({aim, level});
    TargetAnswer const fromSlope = JudgeTarget(slope, THE_BOT, 0, CallOf(slope, 0));
    TargetAnswer const fromFlat = JudgeTarget(flat, THE_BOT, 0, CallOf(flat, 0));
    CheckNamed(
        !fromSlope.joins.size && fromSlope.weight == 1000 && fromFlat.joins.size == 1 && fromFlat.weight == 1732,
        "named, a slope: a neighbour above the target out of the radius and its reach in three dimensions does not "
        "join");
}

// A generated fight (AW12): the bot at 0 0 0 at 10 to 100 % health; one to three fights, the first the bot's, each
// other one an ally's; 1 to 12 enemies and 0 to 6 more allies, 5 levels below to 8 above, every rank, kind, type and
// busy state, health 10 to 100 %, half of them known within an estimate of up to 20 yd. Links run only between the
// enemies and the bot's side, so no fight holds a ring of an odd number of units and in every fight an enemy is
// against the bot and an ally beside it
struct FightCase
{
    float botHealth = 100.0f;
    std::uint64_t botFights = 0;
    std::vector<Seen> units;
    std::uint64_t target = 0;
    double worth = 2.5;    // AW53: the bot's worth
    bool careful = false;  // AW53: target's careful mode

    Picture Built() const
    {
        Picture picture = Linked(units, botHealth, botFights);
        picture.self.worth = worth;
        return picture;
    }

    TargetAnswer Target() const
    {
        Picture const picture = Built();
        std::int16_t const slot = SlotOf(picture, target);
        return JudgeTarget(picture, THE_BOT, slot, CallOf(picture, slot), careful);
    }

    SidesAnswer Sides() const { return JudgeSides(Built(), THE_BOT); }
};

Seen RandomFighter(Generator& generator, std::uint64_t guid, Side side)
{
    Seen unit;
    unit.guid = guid;
    unit.side = side;
    unit.levelDiff = static_cast<std::int16_t>(static_cast<int>(generator.Next() % 14) - 5);
    unit.rank = generator.Next() % 4 == 0 ? static_cast<Rank>(1 + generator.Next() % 3) : Rank::Normal;
    unit.healthPct = generator.Range(10.0f, 100.0f);
    unit.estimateRadius = generator.Next() % 2 ? 0.0f : generator.Range(0.0f, 20.0f);
    unit.known = unit.estimateRadius > 0.0f ? Known::Remembered : Known::Seen;
    unit.x = generator.Range(-40.0f, 40.0f);
    unit.y = generator.Range(-40.0f, 40.0f);
    unit.z = generator.Range(-10.0f, 10.0f);
    unit.homeX = unit.x + generator.Range(-20.0f, 20.0f);
    unit.homeY = unit.y + generator.Range(-20.0f, 20.0f);
    unit.homeZ = unit.z + generator.Range(-5.0f, 5.0f);
    // Idle, on a path, evading or dead; a link makes it fight
    unit.busy = static_cast<Busy>(generator.Next() % 4);
    if (unit.busy == Busy::OnPath && generator.Next() % 2)
    {
        unit.moveX = generator.Range(-4.0f, 4.0f);
        unit.moveY = generator.Range(-4.0f, 4.0f);
    }
    if (side == Side::Enemy)
    {
        std::uint32_t const roll = generator.Next() % 16;
        unit.type = roll == 0 ? UnitType::Player : roll == 1 ? UnitType::Pet : UnitType::Creature;
        bool const reaches = unit.type == UnitType::Creature && generator.Next() % 8 != 0;
        unit.reachYards = reaches ? generator.Range(5.0f, 30.0f) : 0.0f;
    }
    else
    {
        unit.kind = static_cast<Kind>(1 + generator.Next() % 4);
        unit.type = unit.kind == Kind::Guard || unit.kind == Kind::Creature ? UnitType::Creature : UnitType::Player;
        // WS16c: a group member at a worth of its own (1.25 to 4.0) or not known (0, the prior), drawn from its guid so
        // the generator's stream stays as it was
        if (unit.kind == Kind::Group)
            unit.worthHundredths = guid % 4 == 0 ? 0 : static_cast<std::uint32_t>(125 + guid * 37 % 276);
    }
    return unit;
}

void Engage(Seen& unit, std::uint64_t opponent)
{
    unit.busy = Busy::Fighting;
    unit.fightsGuid = opponent;
}

// A random unit of this side, -1 for none
int AnyOf(FightCase const& c, Side side, Generator& generator)
{
    std::vector<int> found;
    for (std::size_t i = 0; i < c.units.size(); ++i)
        if (c.units[i].side == side)
            found.push_back(static_cast<int>(i));
    return found.empty() ? -1 : found[generator.Next() % found.size()];
}

FightCase RandomFight(Generator& generator, std::uint64_t& guid)
{
    FightCase c;
    c.botHealth = generator.Range(10.0f, 100.0f);
    std::vector<std::uint64_t> defenders{BOT};
    int const fights = 1 + static_cast<int>(generator.Next() % 3);
    for (int f = 1; f < fights; ++f)
    {
        c.units.push_back(RandomFighter(generator, guid++, Side::Ally));
        defenders.push_back(c.units.back().guid);
    }
    int const enemies = 1 + static_cast<int>(generator.Next() % 12);
    int const allies = static_cast<int>(generator.Next() % 7);
    std::vector<std::uint64_t> foes;
    for (int i = 0; i < enemies; ++i)
    {
        Seen unit = RandomFighter(generator, guid++, Side::Enemy);
        if (generator.Next() % 10 < 6)
            Engage(unit, defenders[generator.Next() % defenders.size()]);
        foes.push_back(unit.guid);
        c.units.push_back(unit);
    }
    for (int i = 0; i < allies; ++i)
    {
        Seen unit = RandomFighter(generator, guid++, Side::Ally);
        if (generator.Next() % 10 < 4)
            Engage(unit, foes[generator.Next() % foes.size()]);
        c.units.push_back(unit);
    }
    for (int f = 1; f < fights; ++f)
        Engage(c.units[static_cast<std::size_t>(f - 1)], foes[generator.Next() % foes.size()]);
    if (generator.Next() % 2)
        c.botFights = foes[generator.Next() % foes.size()];
    Seen& target = c.units[static_cast<std::size_t>(fights - 1) + generator.Next() % enemies];
    if (target.busy == Busy::Dead)
        target.busy = Busy::Idle;
    c.target = target.guid;
    return c;
}

// The second case answers bolder than the first: outweighed turned holds, or leave turned take
bool Bolder(FightCase const& before, FightCase const& after)
{
    return (!before.Sides().holds && after.Sides().holds) || (!before.Target().take && after.Target().take);
}

bool SameAnswers(FightCase const& a, FightCase const& b)
{
    SidesAnswer const sa = a.Sides();
    SidesAnswer const sb = b.Sides();
    TargetAnswer const ta = a.Target();
    TargetAnswer const tb = b.Target();
    return sa.holds == sb.holds && sa.ours == sb.ours && sa.theirs == sb.theirs && ta.take == tb.take &&
           ta.reason == tb.reason && ta.ours == tb.ours && ta.weight == tb.weight;
}

// Groups-guilds WS16c (WS.43): a group member counts at its own learned worth (MemberWorth), at the login prior when
// it is not known; every other player stays at otherPlayer. A member at the prior differs from today's numbers (a
// member at otherPlayer) by the prior's difference, otherPlayer - WORTH_START = 0.5 of base per member at its health
// and level: 500 thousandths for a whole member of the bot's level, 1 more at most for the rounding
void TestWs16cMember()
{
    Seen member = Friend(2, Kind::Group);
    member.worthHundredths = 0;
    Seen weak = member;
    weak.worthHundredths = 125;
    Seen strong = member;
    strong.worthHundredths = 400;
    Seen enemy = Foe(4);
    enemy.type = UnitType::Player;
    Seen pet = strong;
    pet.type = UnitType::Pet;
    Check(StrengthOf(member) == 2000 && StrengthOf(Friend(3, Kind::Player)) == 2500 && StrengthOf(enemy) == 2500 &&
              StrengthOf(pet) == 0,
          "WS16c: a member of unknown worth counts at the prior 2.0, another ally and an enemy player at 2.5, a pet 0");
    Check(StrengthOf(weak) == 1250 && StrengthOf(strong) == 4000,
          "WS16c: a weak member (worth 1.25) counts less than the prior, a strong one (4.0) more");
    Seen hurt = strong;
    hurt.healthPct = 25.0f;
    hurt.levelDiff = 2;
    Check(StrengthOf(hurt) == 2880 && WeighMember(400, 2, 0.25).whole == 2880,
          "WS16c: a member's worth at its health and level as any unit's: 4.0 x 1.44 x sqrt(0.25) = 2.88");

    // An elite three levels up (3.456) against the bot worth 2.5, kept 2.041, and one member fighting it: a weak
    // member leaves it, the prior and a strong member take it; today's member (otherPlayer) was 0.5 more
    auto with = [](Seen unit)
    {
        unit.busy = Busy::Fighting;
        unit.fightsGuid = 10;
        return TargetAt(Linked({Foe(10, 3, 0, Rank::Elite), unit}), 10);
    };
    Check(Answered(with(weak), false, TargetReason::Strong, 2041 + 1250, 3456) &&
              Answered(with(member), true, TargetReason::None, 2041 + 2000, 3456) &&
              Answered(with(strong), true, TargetReason::None, 2041 + 4000, 3456) &&
              Answered(with(Friend(3, Kind::Player)), true, TargetReason::None, 2041 + 2500, 3456),
          "WS16c: an elite 3 up, a weak member leaves it, the prior and a strong one take it, an outsider 2.5");
    // The member's own view: its worth less the reserve, the bot whole beside it
    Seen fighting = strong;
    fighting.busy = Busy::Fighting;
    fighting.fightsGuid = 10;
    Picture const pair = Linked({Foe(10, 3, 0, Rank::Elite), fighting}, 100.0f, 10);
    Check(JudgeTarget(pair, 1, 0, UnitList{}).ours == WeighMember(400, 0, 1.0).kept + 2500,
          "WS16c: from the member's view, its worth less the reserve (3.266) and the bot whole");

    constexpr std::uint32_t seed = SEED + 316;
    Generator generator;
    generator.state = seed;
    int bad = 0;
    int bolder = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        std::vector<Seen> units{Foe(10, static_cast<int>(generator.Next() % 9) - 3, 0,
                                    static_cast<Rank>(generator.Next() % static_cast<std::uint32_t>(Rank::Count)))};
        std::uint32_t const members = 1 + generator.Next() % 4;
        std::uint32_t today = 0;
        std::uint32_t bound = 0;
        for (std::uint32_t m = 0; m < members; ++m)
        {
            Seen unit = Friend(20 + m, Kind::Group, 0.0f, 0.0f, 10);
            unit.worthHundredths = 0;
            unit.levelDiff = static_cast<std::int16_t>(static_cast<int>(generator.Next() % 11) - 5);
            unit.healthPct = generator.Range(1.0f, 100.0f);
            today += Strength(STRENGTH.otherPlayer, unit.levelDiff, unit.healthPct);
            bound += Strength(STRENGTH.otherPlayer - WORTH_START, unit.levelDiff, unit.healthPct) + 1;
            units.push_back(unit);
        }
        Picture const picture = Linked(units, generator.Range(10.0f, 100.0f), 10);
        std::uint32_t const atPrior = JudgeSides(picture, THE_BOT).ours - StrengthAt(picture, THE_BOT);
        TargetAnswer const answer = TargetAt(picture, 10);
        bad += atPrior > today || today - atPrior > bound ||
               answer.ours != StrengthKeptAt(picture, THE_BOT, RESERVE) + atPrior;
        // One member's worth raised: never less ours, never a take lost
        std::size_t const one = 1 + generator.Next() % members;
        std::vector<Seen> weaker = units;
        std::vector<Seen> stronger = units;
        weaker[one].worthHundredths = 125 + generator.Next() % 276;
        stronger[one].worthHundredths =
            weaker[one].worthHundredths + generator.Next() % (401 - weaker[one].worthHundredths);
        TargetAnswer const low = TargetAt(Linked(weaker, picture.self.healthPct, 10), 10);
        TargetAnswer const high = TargetAt(Linked(stronger, picture.self.healthPct, 10), 10);
        bolder += high.ours < low.ours || (low.take && !high.take);
    }
    ReportAw12("WS16c: members at the prior against today's otherPlayer, within the prior's difference",
               INVARIANT_CASES, bad, seed);
    ReportAw12("WS16c: a member's worth more never lowers ours nor loses a take", INVARIANT_CASES, bolder, seed);
}

// Groups-guilds WS18b (WS.61): a fight is helped by a group member or an ally in the scene, not by a group far away;
// on an instance's map a group of more than one still counts (AW.50). A member alone judges, flees and learns its
// worth as a solo bot (it fought alone)
void TestWs18bBeside()
{
    Seen const target = Foe(101, 0, BOT);
    SceneCounts const alone = CountScene(Build({target}, 101), 101);
    SceneCounts const member = CountScene(Build({target, Friend(110, Kind::Group, 3.0f, 3.0f)}, 101), 101);
    SceneCounts const ally = CountScene(Build({target, Friend(112, Kind::Player, 6.0f, 1.0f, 101)}, 101), 101);
    SceneCounts const guard = CountScene(Build({target, Friend(111, Kind::Guard, 50.0f, 0.0f)}, 101), 101);
    Check(!FightBeside(alone, false) && FightBeside(member, false) && FightBeside(ally, false) && guard.guards == 1 &&
              !FightBeside(guard, false),
          "WS18b: outside an instance a member or an ally that fights the bot's enemy in the scene is beside the "
          "bot; nobody in it, or a guard alone, is not");
    Check(FightBeside(alone, true) && FightBeside(guard, true),
          "WS18b: on an instance's map a group of more than one is beside the bot with nobody in the scene");

    FightInput fight;
    fight.worth = 2.0;
    fight.playerClass = 1;
    fight.level = 24;
    fight.count = 3;
    for (std::uint8_t i = 0; i < fight.count; ++i)
    {
        fight.units[i].guid = 7 + i;
        fight.units[i].levelDiff = 2;
    }
    FightInput solo = fight;
    fight.helped = FightBeside(alone, false);
    FightAnswer const lone = JudgeFight(fight);
    FightAnswer const single = JudgeFight(solo);
    Check(lone.scope == FightScope::Judged && lone.verdict == FightVerdict::Leave && single.scope == lone.scope &&
              single.verdict == lone.verdict,
          "WS18b: a member alone in the world, three creatures 2 levels above: judged and left, as a solo bot");
    fight.helped = FightBeside(member, false);
    Check(JudgeFight(fight).scope == FightScope::Helped && JudgeFight(fight).verdict == FightVerdict::Stay,
          "WS18b: the same fight with its mate in the scene: helped, it stays");
    fight.helped = FightBeside(alone, true);
    fight.instanced = true;
    Check(JudgeFight(fight).scope == FightScope::Helped && JudgeFight(fight).verdict == FightVerdict::Stay,
          "WS18b: the same fight of a group on an instance's map, nobody in the scene: helped as before");

    FightLesson lesson;
    lesson.closed = true;
    lesson.lowestPct = 40.0f;
    lesson.enemies = 3;
    lesson.beside = FightBeside(alone, false);
    FightLesson helped = lesson;
    helped.beside = FightBeside(member, false);
    Check(LearnsFrom(lesson) && std::string(LessonWord(lesson, false, false, false)) == "learned" &&
              !LearnsFrom(helped) && std::string(LessonWord(helped, false, false, false)) == "beside",
          "WS18b: a member alone in the world learns its worth from the fight; with its mate in the scene the "
          "lesson word is beside");
}

void TestAw12Generated()
{
    constexpr std::uint32_t seed = SEED + 12;
    Generator generator;
    generator.state = seed;
    std::uint64_t guid = 1000;

    // One more unit against, or a higher level, a higher rank or more health of an enemy: never bolder
    int bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightCase const c = RandomFight(generator, guid);
        FightCase more = c;
        Seen& unit = more.units[static_cast<std::size_t>(AnyOf(c, Side::Enemy, generator))];
        std::uint32_t const roll = generator.Next() % 4;
        if (roll == 0)
        {
            Seen extra = RandomFighter(generator, guid++, Side::Enemy);
            int const ally = AnyOf(c, Side::Ally, generator);
            Engage(extra, ally >= 0 && generator.Next() % 2 ? c.units[static_cast<std::size_t>(ally)].guid : BOT);
            more.units.push_back(extra);
        }
        else if (roll == 1)
            unit.levelDiff = static_cast<std::int16_t>(unit.levelDiff + 1 + static_cast<int>(generator.Next() % 3));
        else if (roll == 2)
            unit.rank = static_cast<Rank>(std::min(3, static_cast<int>(unit.rank) + 1));
        else
            unit.healthPct = generator.Range(unit.healthPct, 100.0f);
        bad += Bolder(c, more);
    }
    ReportAw12("more-against never bolder", INVARIANT_CASES, bad, seed);

    // Less health of the bot or of a unit beside it: never bolder; one more helper or more health of one: never less
    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightCase const c = RandomFight(generator, guid);
        int const ally = AnyOf(c, Side::Ally, generator);
        FightCase weaker = c;
        if (ally < 0 || generator.Next() % 3 == 0)
            weaker.botHealth = generator.Range(0.0f, c.botHealth);
        else
        {
            Seen& unit = weaker.units[static_cast<std::size_t>(ally)];
            unit.healthPct = generator.Range(0.0f, unit.healthPct);
        }
        FightCase stronger = c;
        std::uint32_t const roll = generator.Next() % 3;
        if (roll == 0 || ally < 0)
        {
            Seen helper = RandomFighter(generator, guid++, Side::Ally);
            if (generator.Next() % 2)
            {
                // A member of the group near the bot, fighting nobody: it helps against the target
                helper.kind = Kind::Group;
                helper.type = UnitType::Player;
                helper.busy = Busy::Idle;
                float const yards = generator.Range(0.0f, STRENGTH.helpYards - helper.estimateRadius - 0.01f);
                float const angle = generator.Range(0.0f, 6.28f);
                helper.x = yards * std::cos(angle);
                helper.y = yards * std::sin(angle);
            }
            else
                Engage(helper, c.units[static_cast<std::size_t>(AnyOf(c, Side::Enemy, generator))].guid);
            stronger.units.push_back(helper);
        }
        else if (roll == 1)
        {
            Seen& unit = stronger.units[static_cast<std::size_t>(ally)];
            unit.healthPct = generator.Range(unit.healthPct, 100.0f);
        }
        else
            stronger.botHealth = generator.Range(c.botHealth, 100.0f);
        bad += Bolder(c, weaker) || Bolder(stronger, c);
    }
    ReportAw12("less-ours never bolder, more-help never less bold", INVARIANT_CASES, bad, seed);

    // An ally that does not help changes no answer: dead, beyond helpYards, of a kind standsBy does not name, or busy
    // with a fight that shares no link with the bot's; a pet changes no strength
    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightCase const c = RandomFight(generator, guid);
        FightCase other = c;
        Seen ally = RandomFighter(generator, guid++, Side::Ally);
        std::uint32_t const roll = generator.Next() % 5;
        if (roll <= 1)
        {
            ally.kind = Kind::Group;
            ally.type = UnitType::Player;
            float const nearest = roll == 0 ? 0.0f : STRENGTH.helpYards - ally.estimateRadius + 0.01f;
            float const yards = generator.Range(std::max(0.0f, nearest), 60.0f);
            float const angle = generator.Range(0.0f, 6.28f);
            ally.x = yards * std::cos(angle);
            ally.y = yards * std::sin(angle);
            ally.busy = roll == 0 ? Busy::Dead : Busy::Idle;
            if (roll == 0 && generator.Next() % 2)
                ally.fightsGuid = c.units[static_cast<std::size_t>(AnyOf(c, Side::Enemy, generator))].guid;
        }
        else if (roll == 2)
        {
            ally.kind = static_cast<Kind>(2 + generator.Next() % 3);
            ally.type = ally.kind == Kind::Player ? UnitType::Player : UnitType::Creature;
            ally.busy = Busy::Idle;
            ally.x = generator.Range(-10.0f, 10.0f);
            ally.y = generator.Range(-10.0f, 10.0f);
        }
        else if (roll == 3)
        {
            Seen foe = RandomFighter(generator, guid++, Side::Enemy);
            Engage(foe, ally.guid);
            Engage(ally, foe.guid);
            other.units.push_back(foe);
        }
        else
        {
            ally.type = UnitType::Pet;
            ally.side = generator.Next() % 2 ? Side::Enemy : Side::Ally;
            ally.kind = ally.side == Side::Ally ? Kind::Group : Kind::None;
            std::size_t const at = generator.Next() % (c.units.size() + 1);
            Engage(ally, at < c.units.size() ? c.units[at].guid : BOT);
        }
        other.units.push_back(ally);
        bad += !SameAnswers(c, other);
    }
    ReportAw12("an ally that does not help, or a pet, changes no answer", INVARIANT_CASES, bad, seed);

    // sides swaps between a unit and the one it fights (no odd ring); and a unit's strength is the same in every
    // answer of one picture: around every member, ours and theirs add up to its fight's total, and so do target's
    int pairs = 0;
    int swaps = 0;
    int asks = 0;
    int differ = 0;
    while (pairs < INVARIANT_CASES || asks < INVARIANT_CASES)
    {
        Picture picture = RandomPicture(generator);
        for (int u = 0; u < picture.count; ++u)
        {
            Seen& unit = picture.units[u];
            unit.levelDiff = static_cast<std::int16_t>(static_cast<int>(generator.Next() % 14) - 5);
            unit.rank = static_cast<Rank>(generator.Next() % 4);
            unit.healthPct = generator.Range(10.0f, 100.0f);
        }
        picture.self.healthPct = generator.Range(10.0f, 100.0f);
        Graph const graph = GraphOf(picture);
        std::array<std::uint32_t, PICTURE_SIZE + 1> total{};
        for (int u = 0; u < graph.nodes; ++u)
            if (graph.member[u])
                total[graph.component[u]] += StrengthAt(picture, RefOfNode(picture, u));
        for (int x = 0; x < graph.nodes; ++x)
        {
            if (!graph.member[x])
                continue;
            SidesAnswer const around = JudgeSides(picture, RefOfNode(picture, x));
            ++asks;
            differ += around.ours + around.theirs != total[graph.component[x]];
            int const y = graph.to[x];
            if (y < 0 || graph.oddRing[graph.component[x]])
                continue;
            SidesAnswer const opposite = JudgeSides(picture, RefOfNode(picture, y));
            ++pairs;
            swaps += around.ours != opposite.theirs || around.theirs != opposite.ours;
        }
    }
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightCase const c = RandomFight(generator, guid);
        Picture const picture = c.Built();
        std::int16_t const slot = SlotOf(picture, c.target);
        UnitList joined;
        Picture const taken = AsTaken(picture, THE_BOT, slot, CallOf(picture, slot), joined);
        Graph const graph = GraphOf(taken);
        std::uint32_t total = 0;
        for (int u = 0; u < graph.nodes; ++u)
            if (graph.member[u] && graph.component[u] == graph.component[taken.count])
                total += StrengthAt(picture, RefOfNode(picture, u));
        TargetAnswer const answer = c.Target();
        ++asks;
        // AW53: target weighs the bot at its health less the reserve; AT4a: its weight is the price of the units
        // `sides` sums
        UnitList const against = SidesAround(taken, THE_BOT).against;
        differ += answer.ours + StrengthOf(taken, against) + StrengthAt(picture, THE_BOT) !=
                      total + KeptBot(c.worth, c.botHealth, RESERVE) ||
                  answer.weight != PriceOf(taken, against);
    }
    ReportAw12("sides swaps between a unit and the one it fights", pairs, swaps, seed);
    ReportAw12("a unit's strength is the same in every answer", asks, differ, seed);

    // target of a target that already fights the bot, with no joiner and no member near: the strengths of sides
    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightCase c = RandomFight(generator, guid);
        for (Seen& unit : c.units)
        {
            if (unit.guid == c.target || unit.busy == Busy::Dead || unit.busy == Busy::Fighting)
                continue;
            if (unit.side == Side::Enemy)
                Engage(unit, BOT);
            else if (StandsBy(unit, 0.0f, 0.0f))
                Engage(unit, c.target);
        }
        for (Seen& unit : c.units)
            if (unit.guid == c.target)
                Engage(unit, BOT);
        c.botFights = generator.Next() % 2 ? c.target : 0;
        TargetAnswer const answer = c.Target();
        SidesAnswer const sides = c.Sides();
        // AW53: ours is sides' with the bot's part at its health less the reserve
        bad += answer.joins.size != 0 || answer.weight != PriceOf(c.Built(), sides.enemies) ||
               answer.ours + StrengthAt(c.Built(), THE_BOT) != sides.ours + KeptBot(c.worth, c.botHealth, RESERVE);
    }
    ReportAw12("target of a target in the fight is sides", INVARIANT_CASES, bad, seed);

    // take exactly when ours >= weight; strong exactly when the target alone is above ours; none exactly when take;
    // a dead target is unknown, leave
    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightCase const c = RandomFight(generator, guid);
        Picture const picture = c.Built();
        TargetAnswer const answer = c.Target();
        std::uint32_t const alone = StrengthAt(picture, SlotOf(picture, c.target));
        bool ok = answer.take == (answer.ours >= answer.weight) &&
                  (answer.reason == TargetReason::None) == answer.take &&
                  (answer.reason == TargetReason::Strong) == (!answer.take && alone > answer.ours) &&
                  (answer.reason == TargetReason::Many) == (!answer.take && alone <= answer.ours);
        FightCase gone = c;
        for (Seen& unit : gone.units)
            if (unit.guid == c.target)
                unit.busy = Busy::Dead;
        TargetAnswer const dead = gone.Target();
        ok = ok && !dead.take && dead.reason == TargetReason::Unknown;
        bad += !ok;
    }
    ReportAw12("take, strong and none by the sums", INVARIANT_CASES, bad, seed);

    // A joiner named by the call and in reach counts once; a unit that fights someone does not join
    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightCase const c = RandomFight(generator, guid);
        Picture const picture = c.Built();
        std::int16_t const slot = SlotOf(picture, c.target);
        UnitList const call = CallOf(picture, slot);
        TargetAnswer const once = JudgeTarget(picture, THE_BOT, slot, call);
        UnitList named = once.joins;
        for (std::uint8_t k = 0; k < call.size && named.size < PICTURE_SIZE; ++k)
            named.refs[named.size++] = call.refs[k];
        for (std::size_t k = 0; k < picture.count && named.size < PICTURE_SIZE; ++k)
            if (Fights(picture.units[k]))
                named.refs[named.size++] = static_cast<std::int16_t>(k);
        TargetAnswer const again = JudgeTarget(picture, THE_BOT, slot, named);
        std::vector<std::uint64_t> const joined = Guids(picture, again.joins);
        bool ok = again.take == once.take && again.reason == once.reason && again.ours == once.ours &&
                  again.weight == once.weight && joined == Guids(picture, once.joins) &&
                  std::adjacent_find(joined.begin(), joined.end()) == joined.end();
        for (std::uint8_t k = 0; k < again.joins.size; ++k)
            ok = ok && !Fights(picture.units[static_cast<std::size_t>(again.joins.refs[k])]);
        // AT2a: the first joiners are named with their entry and clause, `call` exactly for the call's units
        ok = ok && once.others >= once.joins.size;
        for (std::uint8_t k = 0; k < JOINERS_NAMED; ++k)
        {
            Joiner const& joiner = once.named[k];
            if (k >= once.joins.size)
            {
                ok = ok && joiner.clause == JoinClause::None;
                continue;
            }
            std::int16_t const ref = once.joins.refs[k];
            bool called = false;
            for (std::uint8_t j = 0; j < call.size; ++j)
                called = called || call.refs[j] == ref;
            ok = ok && joiner.entry == picture.units[static_cast<std::size_t>(ref)].entry &&
                 joiner.clause != JoinClause::None && (joiner.clause == JoinClause::Call) == called;
        }
        bad += !ok;
    }
    ReportAw12("a joiner counts once, a unit that fights does not join", INVARIANT_CASES, bad, seed);

    // An enemy or an ally known less exactly never turns leave into take; sides reads no place
    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightCase const c = RandomFight(generator, guid);
        FightCase vague = c;
        int which = AnyOf(c, generator.Next() % 2 ? Side::Enemy : Side::Ally, generator);
        if (which < 0)
            which = AnyOf(c, Side::Enemy, generator);
        vague.units[static_cast<std::size_t>(which)].estimateRadius += generator.Range(0.1f, 15.0f);
        SidesAnswer const before = c.Sides();
        SidesAnswer const after = vague.Sides();
        bool const ok = (c.Target().take || !vague.Target().take) && before.holds == after.holds &&
                        before.ours == after.ours && before.theirs == after.theirs;
        bad += !ok;
    }
    ReportAw12("known less exactly never bolder", INVARIANT_CASES, bad, seed);

    // No answer depends on the order of the units
    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightCase const c = RandomFight(generator, guid);
        FightCase shuffled = c;
        Shuffle(shuffled.units, generator);
        TargetAnswer const a = c.Target();
        TargetAnswer const b = shuffled.Target();
        bad += !SameAnswers(c, shuffled) || Guids(c.Built(), a.joins) != Guids(shuffled.Built(), b.joins);
    }
    ReportAw12("no answer depends on the order of the units", INVARIANT_CASES, bad, seed);

    // A bot at full health alone with one ordinary creature at or below its level takes it; under 16 % health it
    // leaves one of its level
    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        Seen creature = RandomFighter(generator, guid++, Side::Enemy);
        creature.type = UnitType::Creature;
        creature.rank = Rank::Normal;
        creature.levelDiff = static_cast<std::int16_t>(-static_cast<int>(generator.Next() % 21));
        creature.x = generator.Range(-60.0f, 60.0f);
        creature.y = generator.Range(-60.0f, 60.0f);
        creature.z = generator.Range(-20.0f, 20.0f);
        if (creature.busy == Busy::Dead)
            creature.busy = Busy::Idle;
        if (generator.Next() % 4 == 0)
            Engage(creature, BOT);
        FightCase c;
        c.units = {creature};
        c.target = creature.guid;
        c.botFights = generator.Next() % 2 ? creature.guid : 0;
        FightCase low = c;
        low.units[0].levelDiff = 0;
        low.units[0].healthPct = 100.0f;
        low.botHealth = generator.Range(0.0f, 15.9f);
        bad += !c.Target().take || low.Target().take;
    }
    ReportAw12("alone with one creature at or below its level: take", INVARIANT_CASES, bad, seed);

    // The point: weight of a clear point is 0, support changes no other field and is the strength of the members of
    // the group within helpYards, where AW7's Takeable held the new one holds, an empty picture is clear everywhere
    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        PointCase c = RandomPointCase(generator, guid);
        for (Seen& unit : c.units)
            unit.healthPct = generator.Range(10.0f, 100.0f);
        PointAnswer const plain = c.Judge();
        PointCase helped = c;
        std::uint32_t expected = 0;
        int const allies = static_cast<int>(generator.Next() % 5);
        for (int k = 0; k < allies; ++k)
        {
            Seen ally = RandomFighter(generator, guid++, Side::Ally);
            ally.x = c.x + generator.Range(-40.0f, 40.0f);
            ally.y = c.y + generator.Range(-40.0f, 40.0f);
            bool const stands = ally.kind == Kind::Group && ally.busy != Busy::Dead &&
                                PlanarDistance(ally.x, ally.y, c.x, c.y) + ally.estimateRadius <= 30.0f;
            expected += stands ? StrengthOf(ally) : 0;
            helped.units.push_back(ally);
        }
        PointAnswer got = helped.Judge();
        bool ok = got.support == expected;
        got.support = plain.support;
        ok = ok && got == plain && (!plain.clear || plain.weight == 0) &&
             (!OldTakeable(plain) || TakeableAtRise(plain, STRENGTH.otherPlayer));
        PointAnswer const empty = JudgePoint(Pictured({}), c.x, c.y);
        ok = ok && empty.clear && !empty.reaching && !empty.weight && !empty.support;
        bad += !ok;
    }
    ReportAw12("point: clear weighs 0, support alone, AW7's takeable kept, empty is clear", INVARIANT_CASES, bad, seed);

    // The join in three dimensions: a neighbour above or below the target, inside the radius and its own reach on
    // the map and outside both in three dimensions, does not join; at the target's height it joins once. The place
    // test never names a unit the planar test would not, is it at one height, and a wider estimate keeps a joiner
    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        Seen target = Foe(1);
        target.x = generator.Range(60.0f, 90.0f);
        target.y = generator.Range(-20.0f, 20.0f);
        target.z = generator.Range(-20.0f, 20.0f);
        Seen neighbour = Foe(2);
        neighbour.busy = generator.Next() % 2 ? Busy::Idle : Busy::OnPath;
        neighbour.reachYards = generator.Range(3.0f, 20.0f);
        neighbour.estimateRadius = generator.Next() % 2 ? 0.0f : generator.Range(0.0f, 5.0f);
        float const reach = neighbour.reachYards + POINT_MARGIN_YARDS;
        float const outer = std::max(ASSIST_YARDS, reach);
        float const yards = generator.Range(0.0f, std::min(ASSIST_YARDS, reach) + neighbour.estimateRadius - 0.01f);
        float const angle = generator.Range(0.0f, 6.28f);
        neighbour.x = target.x + yards * std::cos(angle);
        neighbour.y = target.y + yards * std::sin(angle);
        float const gap =
            std::max(0.0f, PlanarDistance(neighbour.x, neighbour.y, target.x, target.y) - neighbour.estimateRadius);
        float const rise = std::sqrt(std::max(0.0f, outer * outer - gap * gap)) + generator.Range(0.05f, 10.0f);
        neighbour.z = target.z + (generator.Next() % 2 ? rise : -rise);
        Seen flat = neighbour;
        flat.z = target.z;
        Picture const sloped = Linked({target, neighbour});
        Picture const level = Linked({target, flat});
        TargetAnswer const fromSlope = JudgeTarget(sloped, THE_BOT, 0, CallOf(sloped, 0));
        TargetAnswer const fromLevel = JudgeTarget(level, THE_BOT, 0, CallOf(level, 0));
        // AT4a: the two units' price when it joins
        auto both = [](Picture const& picture)
        {
            UnitList two;
            two.refs[0] = 0;
            two.refs[1] = 1;
            two.size = 2;
            return PriceOf(picture, two);
        };
        // AW53: no joiner only when it is out of the radius and of its reach at every point of the approach
        int const onWay = SampledJoin(neighbour, Approach{0.0f, 0.0f, 0.0f, target.x, target.y, target.z});
        bool ok = !WouldAssistByPlace(neighbour, target, ASSIST_YARDS) &&
                  (onWay == 0 || (fromSlope.joins.size == 1) == (onWay > 0)) &&
                  fromSlope.weight == (fromSlope.joins.size ? both(sloped) : StrengthOf(target)) &&
                  WouldAssistByPlace(flat, target, ASSIST_YARDS) && fromLevel.joins.size == 1 &&
                  fromLevel.weight == both(level);
        // The place test against the planar one
        Seen centre = Hostile(1, generator.Range(-30.0f, 30.0f), generator.Range(-30.0f, 30.0f));
        Seen other =
            Hostile(2, generator.Range(-30.0f, 30.0f), generator.Range(-30.0f, 30.0f), generator.Range(0.0f, 10.0f));
        centre.z = generator.Next() % 2 ? 0.0f : generator.Range(-20.0f, 20.0f);
        float const radius = generator.Range(0.5f, 20.0f);
        Seen wider = other;
        wider.estimateRadius += generator.Range(0.0f, 10.0f);
        bool const joins = WouldAssistByPlace(other, centre, radius);
        ok = ok && (!joins || Within(other, centre, radius)) &&
             (centre.z != other.z || joins == Within(other, centre, radius)) &&
             (!joins || WouldAssistByPlace(wider, centre, radius));
        bad += !ok;
    }
    ReportAw12("join in three dimensions", INVARIANT_CASES, bad, seed);
}

// AW12's replay (INTERFACE.md §3.8, The replay): each fight of AW10's fixture becomes a picture and `target` answers
// it, printed as the won and lost fights by the answer. The bot with the row's health; the enemy rows of the first
// 3.5 s (the first with reason `target` is the target, the others fight the bot); further units like the target, as
// many as 1 + nearby exceeds those rows, named by the call; the scene's group members at the bot's place, of its level
// at full health, fighting nobody. An enemy row is a creature by its rank, a player or a pet, at full health. Asserts
// only that every fight is answered. The lines for other worths of a bot (AW.18) are the same sums with the worth as
// a parameter, for creature-only fights, at the pull and over the whole fight
constexpr float PULL_SECONDS = 3.5f;

struct ReplayEnemy
{
    int diff = 0;
    Rank rank = Rank::Normal;
    UnitType type = UnitType::Creature;
    bool target = false;
    float secs = 0.0f;
};

// AU5b: two take answers alike in every number and joiner
bool SameAnswer(TargetAnswer const& a, TargetAnswer const& b)
{
    bool same = a.take == b.take && a.reason == b.reason && a.ours == b.ours && a.weight == b.weight &&
                a.others == b.others && a.joins.size == b.joins.size && a.joins.formation == b.joins.formation;
    for (std::uint8_t i = 0; same && i < a.joins.size; ++i)
        same = a.joins.refs[i] == b.joins.refs[i];
    return same;
}

void TestReplay(char const* file)
{
    std::ifstream in(file);
    std::string line;
    if (!in || !std::getline(in, line))
    {
        std::printf("AW12 replay: no data (%s)\n", file);
        Check(false, "replay: tests/data/aw-fights.tsv is read");
        return;
    }
    std::vector<std::string> const head = Cells(line, '\t');
    int const outcome = ColumnOf(head, "outcome");
    int const hp = ColumnOf(head, "hp");
    int const sceneGroup = ColumnOf(head, "scene_group");
    int const nearby = ColumnOf(head, "nearby");
    int const players = ColumnOf(head, "players");
    int const enemyList = ColumnOf(head, "enemy_list");
    if (outcome < 0 || hp < 0 || sceneGroup < 0 || nearby < 0 || players < 0 || enemyList < 0)
    {
        Check(false, "replay: the fixture names the columns the replay reads");
        return;
    }
    // [creature-only, all][take, many, strong][won, lost]
    int table[2][3][2] = {};
    int fights[2][2] = {};
    constexpr std::array<double, 4> WORTHS{2.0, 2.5, 3.0, 3.5};
    // [worth][whole fight, at the pull][lost left, won refused]
    int lines[4][2][2] = {};
    int rows = 0;
    int answered = 0;
    int capped = 0;
    int chainLone = 0;
    int chainDiffers = 0;
    while (std::getline(in, line))
    {
        std::vector<std::string> const cells = Cells(line, '\t');
        if (cells.size() != head.size())
            continue;
        ++rows;
        int const lost = cells[static_cast<std::size_t>(outcome)] == "died" ? 1 : 0;
        bool const creatures = std::atoi(cells[static_cast<std::size_t>(players)].c_str()) == 0;
        float const health = std::max(0.0f, static_cast<float>(std::atof(cells[static_cast<std::size_t>(hp)].c_str())));
        int const members = std::atoi(cells[static_cast<std::size_t>(sceneGroup)].c_str());
        int const inReach = std::atoi(cells[static_cast<std::size_t>(nearby)].c_str());
        std::vector<ReplayEnemy> enemies;
        for (std::string const& cell : Cells(cells[static_cast<std::size_t>(enemyList)], ';'))
        {
            std::vector<std::string> const field = Cells(cell, ':');
            if (field.size() != 7)
                continue;
            ReplayEnemy enemy;
            enemy.diff = std::atoi(field[0].c_str());
            enemy.rank = static_cast<Rank>(std::clamp(std::atoi(field[1].c_str()), 0, 3));
            enemy.type = static_cast<UnitType>(std::clamp(std::atoi(field[4].c_str()), 0, 2));
            enemy.target = field[5] == "target";
            enemy.secs = static_cast<float>(std::atof(field[6].c_str()));
            enemies.push_back(enemy);
        }
        if (enemies.empty())
            continue;
        std::vector<ReplayEnemy> early;
        for (ReplayEnemy const& enemy : enemies)
            if (enemy.secs <= PULL_SECONDS)
                early.push_back(enemy);
        std::size_t aim = early.size();
        for (std::size_t k = 0; k < early.size() && aim == early.size(); ++k)
            if (early[k].target)
                aim = k;
        ReplayEnemy const target = aim < early.size() ? early[aim] : enemies[0];
        int const extra = std::max(0, 1 + inReach - static_cast<int>(early.size()));
        auto unitOf = [](ReplayEnemy const& enemy, std::uint64_t guid, std::uint64_t fights)
        {
            Seen unit = Foe(guid, enemy.diff, fights, enemy.rank);
            unit.type = enemy.type;
            return unit;
        };
        std::uint64_t guid = 10;
        std::vector<Seen> units{unitOf(target, guid++, 0)};
        for (std::size_t k = 0; k < early.size(); ++k)
            if (k != aim)
                units.push_back(unitOf(early[k], guid++, BOT));
        std::vector<std::uint64_t> joins;
        for (int k = 0; k < extra; ++k)
        {
            joins.push_back(guid);
            units.push_back(unitOf(target, guid++, 0));
        }
        for (int k = 0; k < members; ++k)
            units.push_back(Friend(guid++, Kind::Group));
        capped += units.size() > PICTURE_SIZE;
        Picture const replayed = Linked(units, health);
        TargetAnswer const answer = TargetAt(replayed, 10, joins);
        // AU5b: the take's chain, every engine answer yes and the bot opening from range, prices as the one hop
        std::int16_t const aimSlot = SlotOf(replayed, 10);
        auto anyone = [](std::int16_t, std::int16_t, bool) { return true; };
        UnitList const hopJoins = CallOf(replayed, aimSlot);
        chainLone += hopJoins.size == 0;
        chainDiffers +=
            !SameAnswer(JudgeTarget(replayed, THE_BOT, aimSlot, hopJoins),
                        JudgeTarget(replayed, THE_BOT, aimSlot,
                                    CallChain(replayed, aimSlot, ASSIST_YARDS, CallReach::Chain, true, anyone)));
        if (answer.reason == TargetReason::Unknown)
            continue;
        ++answered;
        int const row = answer.take ? 0 : answer.reason == TargetReason::Many ? 1 : 2;
        for (int set = creatures ? 0 : 1; set < 2; ++set)
        {
            ++table[set][row][lost];
            ++fights[set][lost];
        }
        if (!creatures)
            continue;
        for (std::size_t w = 0; w < WORTHS.size(); ++w)
        {
            double const worth = WORTHS[w];
            auto weigh = [worth](ReplayEnemy const& enemy)
            {
                double const base = enemy.type == UnitType::Player ? worth
                                    : enemy.type == UnitType::Pet  ? STRENGTH.pet
                                                                  : STRENGTH.rank[static_cast<std::size_t>(enemy.rank)];
                return Strength(base, enemy.diff, 100.0f);
            };
            std::uint32_t const ours =
                Strength(worth, 0, health) + static_cast<std::uint32_t>(members) * Strength(worth, 0, 100.0f);
            std::uint32_t whole = 0;
            for (ReplayEnemy const& enemy : enemies)
                whole += weigh(enemy);
            std::uint32_t pull = static_cast<std::uint32_t>(extra) * weigh(target);
            for (ReplayEnemy const& enemy : early)
                pull += weigh(enemy);
            if (aim == early.size())
                pull += weigh(target);
            for (int form = 0; form < 2; ++form)
                if ((form ? pull : whole) > ours)
                    ++lines[w][form][lost ? 0 : 1];
        }
    }
    char const* const sets[2] = {"creature-only", "all"};
    char const* const answers[3] = {"take", "leave many", "leave strong"};
    std::printf("AW12 replay: %d fights, %d answered, %d pictures over %zu units\n", rows, answered, capped,
                PICTURE_SIZE);
    for (int set = 0; set < 2; ++set)
    {
        int const won = fights[set][0];
        int const lostAll = fights[set][1];
        std::printf("AW12 replay %s: %d fights (%d won, %d lost)\n", sets[set], won + lostAll, won, lostAll);
        for (int row = 0; row < 3; ++row)
            std::printf("AW12 replay %s %-12s won %5d (%4.1f %%), lost %3d (%4.1f %%)\n", sets[set], answers[row],
                        table[set][row][0], 100.0 * table[set][row][0] / std::max(1, won), table[set][row][1],
                        100.0 * table[set][row][1] / std::max(1, lostAll));
    }
    for (std::size_t w = 0; w < WORTHS.size(); ++w)
        std::printf(
            "AW12 replay line, a bot worth %.1f (creature-only, lost fights left against won refused): whole "
            "fight %d against %d, at the pull %d against %d\n",
            WORTHS[w], lines[w][0][0], lines[w][0][1], lines[w][1][0], lines[w][1][1]);
    Check(rows > 0 && answered == rows, "replay: every fight of the fixture is answered");
    std::printf(
        "AU5b replay: %d fights, %d with no creature in the target's radius, %d priced otherwise by the chain\n", rows,
        chainLone, chainDiffers);
    Check(rows > 0 && chainLone > 0 && chainDiffers == 0,
          "AU5b replay: the chain prices every recorded fight as today");
}

// AW53 (INTERFACE.md §3.9): taking a fight. The worth, the reserve, who joins on the approach, the pick, its wait and
// the careful stretch; invariants over INVARIANT_CASES generated cases each, on seeds of their own
void ReportAw53(char const* name, int cases, int counterexamples, std::uint32_t seed)
{
    std::printf("AW53 invariant %s: %d cases, %d counterexamples (seed %u)\n", name, cases, counterexamples, seed);
    Check(cases >= INVARIANT_CASES && counterexamples == 0, name);
}

void CheckAw53(bool ok, char const* what)
{
    std::printf("AW53 %s: %s\n", what, ok ? "passed" : "FAILED");
    Check(ok, what);
}

// A creature fight as it closed, alone
FightLesson Lesson(std::uint32_t strength, float startPct, float lowestPct, bool died = false)
{
    FightLesson fight;
    fight.closed = true;
    fight.died = died;
    fight.startPct = startPct;
    fight.lowestPct = lowestPct;
    fight.enemies = 1;
    fight.strength = strength;
    return fight;
}

// The bot at 0 0 0, worth `worth`, health `health`; the units linked
Picture Worthy(std::vector<Seen> const& units, double worth, float health = 100.0f, std::uint64_t botFights = 0)
{
    Picture picture = Linked(units, health, botFights);
    picture.self.worth = worth;
    return picture;
}

void TestAw53Named()
{
    // The worth: the start, what it learns from
    Worth const login;
    CheckAw53(WorthOf(login) == WORTH_START && WORTH_START == 2.0 && WORTH_PRIOR == 0.5 && WORTH_DECAY == 0.9 &&
                  WORTH_FLOOR == 1.25 && WORTH_TOP == 4.0 && RESERVE == 1.0 / 3.0 && CARE_RESERVE == 0.5 &&
                  STRENGTH.otherPlayer == 2.5,
              "named, the worth at login is the start 2.0; the numbers are §3.9's");
    // Two creatures of its level (F 2) for 25 % of its health, where (2 / 2)^2 = 100 % was expected: it learns upward
    Worth const cheap = Learned(login, Lesson(2000, 100.0f, 75.0f));
    Worth const dear = Learned(login, Lesson(1000, 100.0f, 20.0f));
    Worth const lost = Learned(login, Lesson(3000, 100.0f, 0.0f, true));
    CheckAw53(WorthOf(cheap) > 2.0 && WorthOf(dear) < 2.0 && WorthOf(lost) <= 2.0 + 1e-12 &&
                  std::fabs(WorthOf(cheap) - std::sqrt((0.9 * 2.0 + 4.0) / (0.9 * 0.5 + 0.25))) < 1e-12,
              "named, the worth: a fight cheaper than (F / W)^2 raises it, a dearer one lowers it, a lost one does not "
              "raise it");
    FightLesson hurt = Lesson(2000, 89.0f, 75.0f);
    FightLesson split = Lesson(2000, 100.0f, 75.0f);
    split.closed = false;
    FightLesson helped = Lesson(2000, 100.0f, 75.0f);
    helped.beside = true;
    FightLesson player = Lesson(2000, 100.0f, 75.0f);
    player.creaturesOnly = false;
    FightLesson unknownLow = Lesson(2000, 100.0f, -1.0f);
    FightLesson none = Lesson(0, 100.0f, 100.0f);
    none.enemies = 0;
    bool unchanged = true;
    for (FightLesson const& fight : {hurt, split, helped, player, unknownLow, none})
    {
        Worth const after = Learned(login, fight);
        unchanged = unchanged && !LearnsFrom(fight) && after.beaten == login.beaten && after.spent == login.spent;
    }
    CheckAw53(
        unchanged && LearnsFrom(Lesson(2000, 90.0f, 75.0f)) && LearnsFrom(Lesson(2000, 100.0f, -1.0f, true)) &&
            LearnsFrom(Lesson(2000, 89.0f, 0.0f, true)),
        "named, the worth learns not from a won fight begun under 90 %, split, helped, with a player, without its "
        "lowest health or without enemies; a death needs no lowest health and no 90 % (AU.8)");

    // The reserve on a lone creature of the bot's level: the true edges
    auto lone = [](double worth, float health, bool careful)
    {
        Picture const picture = Worthy({Foe(101)}, worth, health);
        return JudgeTarget(picture, THE_BOT, 0, UnitList{}, careful);
    };
    CheckAw53(lone(2.5, 50.0f, false).take && !lone(2.5, 49.0f, false).take && lone(2.0, 59.0f, false).take &&
                  !lone(2.0, 58.0f, false).take && lone(2.5, 66.0f, true).take && !lone(2.5, 65.0f, true).take &&
                  lone(2.5, 65.0f, true).reason == TargetReason::Strong,
              "named, a lone creature of its level: taken at 50 % and left at 49 % at worth 2.5 (was 16 %), 59 and "
              "58 % at 2.0, careful at 2.5 66 and 65 %");
    // AT4a: nine creatures (the root of 45 = 6.708) where seven summed to 7
    std::vector<Seen> nineHelped{Foe(101)};
    for (std::uint64_t guid = 102; guid < 110; ++guid)
        nineHelped.push_back(Foe(guid, 0, BOT));
    nineHelped.push_back(Friend(201, Kind::Group, 10.0f, 0.0f));
    nineHelped.push_back(Friend(202, Kind::Group, 0.0f, 25.0f));
    Picture const at25 = Worthy(nineHelped, 2.5);
    Picture const at20 = Worthy(nineHelped, 2.0);
    CheckAw53(JudgeTarget(at25, THE_BOT, 0, UnitList{}).ours == 7041 &&
                  JudgeTarget(at20, THE_BOT, 0, UnitList{}).ours == 6633 &&
                  JudgeTarget(at25, THE_BOT, 0, UnitList{}).take && !JudgeTarget(at20, THE_BOT, 0, UnitList{}).take,
              "named, two members within 30 yd: ours 7.041 at worth 2.5 (was 7.5), 6.633 at 2.0");
    CheckAw53(lone(WORTH_FLOOR, 100.0f, false).take && lone(WORTH_FLOOR, 100.0f, false).ours == 1021,
              "named, at the floor a full bot alone takes one creature of its level (1.021)");

    // Who joins: beside the middle of the approach; a wanderer's disc; a route ahead across the approach
    Seen aim = Foe(1);
    aim.x = 60.0f;
    Seen middle = Foe(2);
    middle.x = 30.0f;
    middle.y = 12.0f;
    middle.reachYards = 10.0f;
    Seen wanderer = Foe(3);
    wanderer.x = 30.0f;
    wanderer.y = 45.0f;
    wanderer.homeX = 30.0f;
    wanderer.homeY = 30.0f;
    wanderer.reachYards = 10.0f;
    wanderer.wanderYards = 20.0f;
    Seen homebody = wanderer;
    homebody.wanderYards = 15.0f;
    Seen walker = Foe(4);
    walker.x = 30.0f;
    walker.y = 40.0f;
    walker.reachYards = 5.0f;
    walker.busy = Busy::OnPath;
    walker.aheadCount = 1;
    walker.aheadX[0] = 30.0f;
    walker.aheadY[0] = -40.0f;
    Seen standing = walker;
    standing.busy = Busy::Idle;
    standing.aheadCount = 0;
    auto joins = [&aim](Seen const& unit)
    {
        Picture const picture = Worthy({aim, unit}, 2.5);
        return JudgeTarget(picture, THE_BOT, 0, UnitList{}).joins.size;
    };
    CheckAw53(joins(middle) == 1 && !OldJoin(middle, Approach{0.0f, 0.0f, 0.0f, 60.0f, 0.0f, 0.0f}),
              "named, a creature beside the middle of the approach joins (the two ends alone missed it)");
    CheckAw53(joins(wanderer) == 1 && joins(homebody) == 0,
              "named, a wanderer joins when its disc grown by its reach meets the approach, not with a smaller disc");
    CheckAw53(joins(walker) == 1 && joins(standing) == 0,
              "named, a creature whose route ahead crosses the approach joins; standing at its place it does not");
    Seen high = middle;
    high.z = 15.0f;
    CheckAw53(joins(high) == 0, "named, a slope: beside the middle of the approach but 15 yd above, it does not join");

    // Target already fighting the bot, nobody else: weight is the price of sides' enemies (AT4a), ours sides' with
    // the bot's part kept
    Picture const fighting = Worthy({Foe(101, 0, BOT), Foe(102, 0, BOT)}, 2.5, 80.0f, 101);
    TargetAnswer const onIt = JudgeTarget(fighting, THE_BOT, 0, UnitList{});
    SidesAnswer const itsSides = JudgeSides(fighting, THE_BOT);
    CheckAw53(onIt.weight == PriceOf(fighting, itsSides.enemies) && onIt.weight == 1732 &&
                  onIt.ours == itsSides.ours - StrengthOf(fighting.self) + KeptBot(2.5, 80.0f, RESERVE) &&
                  onIt.ours == 1708 && !onIt.take,
              "named, a target that already fights the bot: the price of sides' enemies, sides' ours with the bot less "
              "the reserve");

    // Careful: the target alone with the larger reserve; a second enemy, by the call or already on the bot, breaks it
    Picture const weakPair = Worthy({Foe(101, -5), Foe(102, -5, BOT)}, 2.5);
    TargetAnswer const pairCareful = JudgeTarget(weakPair, THE_BOT, 0, UnitList{}, true);
    Picture const called = Worthy({Foe(101), Foe(102)}, 2.5);
    TargetAnswer const calledCareful = JudgeTarget(called, THE_BOT, 0, ListOf(called, {102}), true);
    CheckAw53(JudgeTarget(weakPair, THE_BOT, 0, UnitList{}).take && !pairCareful.take &&
                  pairCareful.reason == TargetReason::Many && pairCareful.ours == 1768 && !calledCareful.take &&
                  calledCareful.reason == TargetReason::Many && JudgeTarget(called, THE_BOT, 0, UnitList{}, true).take,
              "named, careful: a second enemy on the bot or named by the call leaves the fight, many; the target alone "
              "is taken");

    // awareness-supervised AV7b: a creature 14 yd before two of its kind is `many` at its own place, and one alone
    // where the bot draws it to. Noticed at 14 yd, fought at 16, 10 yd outside the others' circles
    Seen drawn = Foe(101);
    drawn.x = 30.0f;
    drawn.reachYards = 15.0f;
    Seen behind = Foe(102);
    behind.x = 44.0f;
    behind.reachYards = 20.0f;
    Seen beside = behind;
    beside.guid = 103;
    beside.y = 1.0f;
    Picture const camp = Worthy({drawn, behind, beside}, 2.5);
    std::array<Approach, 2> const drawnBack{
        {{0.0f, 0.0f, 0.0f, 16.0f, 0.0f, 0.0f, 2.3f}, {16.0f, 0.0f, 0.0f, 14.0f, 0.0f, 0.0f, 6.0f}}};
    PullWay const pull{drawnBack.data(), drawnBack.size()};
    TargetAnswer const plainCamp = JudgeTarget(camp, THE_BOT, 0, UnitList{});
    TargetAnswer const drawnOut = JudgeTarget(camp, THE_BOT, 0, UnitList{}, false, 0, pull);
    TargetAnswer const calledThere = JudgeTarget(camp, THE_BOT, 0, ListOf(camp, {102, 103}), false, 0, pull);
    CheckAw53(!plainCamp.take && plainCamp.reason == TargetReason::Many && plainCamp.joins.size == 2 && drawnOut.take &&
                  drawnOut.weight == 1000 && !drawnOut.joins.size && !calledThere.take &&
                  calledThere.reason == TargetReason::Many && calledThere.joins.size == 2,
              "named, a pull: judged where the bot draws it to the creature is alone, where they stand it is many; who "
              "answers its call counts there too");
    // Each piece counts, and the sight of a creature the bot does not see only at the last one's end
    std::array<Approach, 3> around{{{0.0f, 0.0f, 0.0f, 30.0f, 0.0f, 0.0f, 4.3f}, drawnBack[1], drawnBack[1]}};
    Seen unseen = behind;
    unseen.inSight = false;
    Picture const hiddenCamp = Worthy({drawn, unseen}, 2.5);
    std::array<Approach, 1> const intoIt{{{0.0f, 0.0f, 0.0f, 30.0f, 0.0f, 0.0f, 4.3f}}};
    CheckAw53(JudgeTarget(camp, THE_BOT, 0, UnitList{}, false, 0, {around.data(), around.size()}).joins.size == 2 &&
                  !JudgeTarget(hiddenCamp, THE_BOT, 0, UnitList{}, false, 0, {around.data(), 2}).joins.size &&
                  JudgeTarget(hiddenCamp, THE_BOT, 0, UnitList{}, false, 0, {intoIt.data(), 1}).joins.size == 1,
              "named, a pull: whoever notices the bot on any piece of its way joins; one it does not see only from the "
              "way's end");
    // Whoever stands beside the bot there helps it; the plain judgement counts who stands beside it here
    Picture const flanked = Worthy({drawn, behind, beside, Friend(201, Kind::Group, 40.0f, 0.0f)}, 2.5);
    CheckAw53(JudgeTarget(flanked, THE_BOT, 0, UnitList{}).mates == 0 &&
                  JudgeTarget(flanked, THE_BOT, 0, UnitList{}, false, 0, pull).mates == 1,
              "named, a pull: the mates are those beside the stand point");
    Seen own = Friend(202, Kind::Group, 40.0f, 0.0f);
    own.type = UnitType::Pet;
    own.ownerGuid = 77;
    Picture petted = Worthy({drawn, behind, beside, own}, 2.5);
    petted.self.guid = 77;
    Picture strangers = petted;
    strangers.units[3].ownerGuid = 78;
    CheckAw53(JudgeTarget(petted, THE_BOT, 0, UnitList{}, false, 0, pull).mates == 0 &&
                  JudgeTarget(strangers, THE_BOT, 0, UnitList{}, false, 0, pull).mates == 1,
              "named, a pull: the bot's own pet is no mate, another's is");
    TargetAnswer word;
    word.pull = true;
    bool words = std::string(Word(word)) == "pull";
    word.take = true;
    words = words && std::string(Word(word)) == "take" && std::string(Word(TargetAnswer{})) == "leave";
    CheckAw53(words, "named, a pull has a word of its own");

    // The pick: the best class first, the smallest fight in it
    Picture const field = Worthy({Foe(101, 1), Foe(102, -3), Foe(103, 0, 0, Rank::Boss)}, 2.5);
    std::array<PickCandidate, 3> candidates{};
    candidates[0].slot = 0;
    candidates[0].tier = 0;
    candidates[1].slot = 1;
    candidates[1].tier = 1;
    candidates[2].slot = 2;
    candidates[2].tier = 0;
    auto noPoint = [](float, float, float) { return SafePoint{}; };
    PickAnswer const best = PickTarget(field, candidates.data(), candidates.size(), false, WaitClock{}, 100, noPoint);
    candidates[0].tier = 1;
    PickAnswer const smaller =
        PickTarget(field, candidates.data(), candidates.size(), false, WaitClock{}, 100, noPoint);
    CheckAw53(best.act == PickAct::Take && best.index == 0 && smaller.act == PickAct::Take && smaller.index == 1 &&
                  !std::strcmp(Word(PickAct::Take), "take") && !std::strcmp(Word(PickAct::Wait), "wait") &&
                  !std::strcmp(Word(PickAct::Crowded), "crowded") && AllWordsDistinct<PickAct>(),
              "named, the pick: a takeable candidate of the best class, the quickest among one class; the words");
    // AV8: the least time wins in a class, a pull is one the bot can take, and one not answered yet is asked first
    // while it could be quicker
    Picture pair = Worthy({Foe(101, 1), Foe(102, -3)}, 2.5);
    pair.self.speed = 7.0f;
    pair.units[0].x = pair.self.x + 14.0f;
    pair.units[1].x = pair.self.x + 140.0f;
    std::array<PickCandidate, 2> two{};
    two[0].slot = 0;
    two[1].slot = 1;
    PickCosts const costs{10.0f, 0.1f};
    PickAnswer const nearer = PickTarget(pair, two.data(), 2, false, WaitClock{}, 100, noPoint, costs);
    CheckAw53(nearer.act == PickAct::Take && nearer.index == 0,
              "named, the pick: the nearer of a class before the smaller fight far off");
    // The second is left as `many`: drawn out of its group, not asked about yet, or without a pull
    pair.units[1].x = pair.self.x + 40.0f;
    auto const choose = [&](TargetAnswer const& second, float firstYards)
    {
        pair.units[0].x = pair.self.x + firstYards;
        PickAnswer answer = PickTarget(pair, two.data(), 2, false, WaitClock{}, 100, noPoint, costs);
        answer.answers[1] = second;
        answer.clock = WaitClock{};
        ChoosePick(pair, two.data(), 100, noPoint, costs, answer);
        return answer;
    };
    TargetAnswer pulls;
    pulls.reason = TargetReason::Many;
    pulls.pull = pulls.planned = true;
    pulls.points.openX = pair.self.x + 25.0f;
    pulls.points.standX = pair.self.x + 20.0f;
    pulls.points.openY = pulls.points.standY = pair.self.y;
    pulls.points.openZ = pulls.points.standZ = pair.self.z;
    pulls.points.healthLost = 0.05f;
    TargetAnswer unasked;
    unasked.asks = true;
    PickAnswer const pulled = choose(pulls, 200.0f);
    PickAnswer const plain = choose(pulls, 14.0f);
    PickAnswer const ahead = choose(unasked, 200.0f);
    pair.units[1].x = pair.self.x + 200.0f;
    PickAnswer const slower = choose(unasked, 7.0f);
    pair.units[1].x = pair.self.x + 40.0f;
    PickAnswer const many = choose(TargetAnswer{}, 200.0f);
    CheckAw53(pulled.act == PickAct::Take && pulled.index == 1 && plain.act == PickAct::Take && plain.index == 0 &&
                  many.act == PickAct::Take && many.index == 0,
              "named, the pick: a pull is taken when it is the quicker fight");
    CheckAw53(ahead.act == PickAct::Ask && ahead.ask == 1 && ahead.index == -1 && slower.act == PickAct::Take &&
                  slower.index == 0 && slower.ask == -1 && !std::strcmp(Word(PickAct::Ask), "ask"),
              "named, the pick: one not answered is asked first only while it could be quicker");
    PickCandidate alone;
    alone.slot = 0;
    PickAnswer open =
        PickTarget(Worthy({Foe(101, 0, 0, Rank::Boss)}, 2.5), &alone, 1, false, WaitClock{}, 100, noPoint);
    open.answers[0] = unasked;
    open.clock = WaitClock{};
    ChoosePick(pair, &alone, 100, noPoint, costs, open);
    CheckAw53(open.act == PickAct::Ask && open.ask == 0 && !open.clock.set,
              "named, the pick: with nothing to take but one not answered, no wait and no clock");
    // Nothing takeable: wait at a clear point, then crowded at the bound
    Picture const bosses = Worthy({Foe(101, 0, 0, Rank::Boss)}, 2.5);
    PickCandidate boss;
    boss.slot = 0;
    auto clearAt = [](float x, float y, float)
    {
        SafePoint point;
        point.found = true;
        point.clear = true;
        point.x = x + 20.0f;
        point.y = y;
        return point;
    };
    PickAnswer const first = PickTarget(bosses, &boss, 1, false, WaitClock{}, 1000, clearAt);
    PickAnswer const later = PickTarget(bosses, &boss, 1, false, first.clock, 1029, clearAt);
    PickAnswer const bound = PickTarget(bosses, &boss, 1, false, first.clock, 1030, clearAt);
    CheckAw53(first.act == PickAct::Wait && first.clock.set && first.clock.since == 1000 && first.x == 20.0f &&
                  later.act == PickAct::Wait && later.clock.since == 1000 && bound.act == PickAct::Crowded &&
                  bound.clock.set && bound.clock.since == 1000,
              "named, nothing takeable: wait at the clear point from the first wait on, crowded at 30 s, the clock "
              "kept");
    CareFacts care;
    care.rose = true;
    care.sameMap = true;
    care.sinceRiseSeconds = ROW_SECONDS - 1;
    care.deathYards = ROW_YARDS;
    CareFacts late = care;
    late.sinceRiseSeconds = ROW_SECONDS;
    CareFacts far = care;
    far.deathYards = ROW_YARDS + 0.01f;
    CheckAw53(InCareStretch(care) && !InCareStretch(late) && !InCareStretch(far) && !InCareStretch(CareFacts{}),
              "named, the careful stretch: within 300 s of the rise and 40 yd of the death's place");
}

FightLesson RandomLesson(Generator& generator)
{
    FightLesson fight;
    fight.closed = generator.Next() % 8 != 0;
    fight.died = generator.Next() % 6 == 0;
    fight.startPct = generator.Next() % 4 ? generator.Range(90.0f, 100.0f) : generator.Range(1.0f, 100.0f);
    fight.lowestPct = generator.Next() % 10 == 0 ? -1.0f : generator.Range(0.0f, fight.startPct);
    fight.beside = generator.Next() % 8 == 0;
    fight.enemies = static_cast<std::uint8_t>(generator.Next() % 10 == 0 ? 0 : 1 + generator.Next() % 5);
    fight.creaturesOnly = generator.Next() % 8 != 0;
    fight.strength = generator.Next() % 7000;
    fight.fled = generator.Next() % 5 == 0;
    fight.takePct = generator.Next() % 10 == 0 ? -1.0f : generator.Range(0.0f, fight.startPct);
    fight.still = generator.Next() % 3 ? generator.Next() % (fight.strength + 1) : generator.Next() % 7000;
    return fight;
}

// AU3c: the worth's rule before it (AW53, AW54, AW17), I6's reference: wins and deaths begun at LEARN_FROM_PCT or
// more, a death's beaten min(F^2, W^2 start); a fight with a flight taught nothing (OnFightClose skipped it)
Worth OldLearned(Worth const& worth, FightLesson const& fight)
{
    bool const learns = fight.closed && !fight.fled && fight.startPct >= LEARN_FROM_PCT && !fight.beside &&
                        fight.enemies > 0 && fight.creaturesOnly && (fight.died || fight.lowestPct >= 0.0f);
    if (!learns)
        return worth;
    double const w = WorthOf(worth);
    double const f = static_cast<double>(fight.strength) / 1000.0;
    double const start = std::clamp(static_cast<double>(fight.startPct), 0.0, 100.0) / 100.0;
    double const lowest = std::clamp(static_cast<double>(fight.lowestPct), 0.0, 100.0) / 100.0;
    double const cost = fight.died ? start : std::max(0.0, start - lowest);
    double const beaten = fight.died ? std::min(f * f, w * w * cost) : f * f;
    Worth next;
    next.beaten = WORTH_DECAY * worth.beaten + beaten;
    next.spent = WORTH_DECAY * worth.spent + cost;
    return next;
}

// And the fight time's: won fights against one creature only
bool OldTimesFight(FightLesson const& fight)
{
    return fight.closed && !fight.died && !fight.fled && fight.enemies == 1 && fight.creaturesOnly;
}

bool SameWorth(Worth const& a, Worth const& b) { return a.beaten == b.beaten && a.spent == b.spent; }

// Invariant 1: the worth
void TestAw53Worth()
{
    constexpr std::uint32_t seed = SEED + 53;
    Generator generator;
    generator.state = seed;
    int bounds = 0;
    int direction = 0;
    int still = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        Worth worth;
        bool inBounds = WorthOf(worth) == WORTH_START;
        bool rightWay = true;
        bool nothing = true;
        int const fights = static_cast<int>(generator.Next() % 40);
        for (int k = 0; k < fights; ++k)
        {
            FightLesson const fight = RandomLesson(generator);
            double const before = WorthOf(worth);
            Worth const after = Learned(worth, fight);
            double const now = WorthOf(after);
            inBounds = inBounds && now >= WORTH_FLOOR && now <= WORTH_TOP;
            if (!LearnsFrom(fight))
                nothing = nothing && after.beaten == worth.beaten && after.spent == worth.spent;
            else
            {
                double const f = fight.strength / 1000.0;
                double const start = fight.startPct / 100.0;
                double const cost = std::max(0.0, start - std::max(0.0f, fight.lowestPct) / 100.0);
                double const expected = (f / before) * (f / before);
                if (Lost(fight))
                    rightWay = rightWay && now <= before + 1e-12;
                else if (cost < expected * (1.0 - 1e-9))
                    rightWay = rightWay && now >= before - 1e-12;
                else if (cost > expected * (1.0 + 1e-9))
                    rightWay = rightWay && now <= before + 1e-12;
            }
            worth = after;
        }
        // The decay alone, and a fight that beat nothing and cost nothing
        Worth decayed = worth;
        decayed.beaten *= WORTH_DECAY;
        decayed.spent *= WORTH_DECAY;
        nothing = nothing && std::fabs(WorthOf(decayed) - WorthOf(worth)) < 1e-12 &&
                  std::fabs(WorthOf(Learned(worth, Lesson(0, 100.0f, 100.0f))) - WorthOf(worth)) < 1e-12;
        bounds += !inBounds;
        direction += !rightWay;
        still += !nothing;
    }
    ReportAw53("worth within the floor and the top after any fights, the start at login", INVARIANT_CASES, bounds,
               seed);
    ReportAw53("worth: cheaper than (F / W)^2 never lowers, dearer never raises, lost never raises", INVARIANT_CASES,
               direction, seed);
    ReportAw53("worth: the decay alone and a fight not learned from change nothing", INVARIANT_CASES, still, seed);
}

// AU3c (AU.8, PLAN §3.3): a lost fight teaches the worth an upper bound. A loss: a death or a flight alone against
// creatures, beaten min(F^2 - T^2, W^2 cost) with the cost to the death or the take. I1 to I5 and I7 over generated
// states and losses; W is read clamped (WorthOf), so I1 and I5 allow its flat ends (equal is never a counterexample)
FightLesson RandomLoss(Generator& generator)
{
    FightLesson fight;
    fight.closed = true;
    fight.enemies = static_cast<std::uint8_t>(1 + generator.Next() % 4);
    fight.fled = generator.Next() % 3 != 0;
    fight.died = !fight.fled || generator.Next() % 4 == 0;
    fight.startPct = generator.Next() % 3 ? generator.Range(90.0f, 100.0f) : generator.Range(1.0f, 100.0f);
    fight.lowestPct = 0.0f;
    fight.takePct = generator.Range(0.0f, fight.startPct);
    fight.strength = 1 + generator.Next() % 8000;
    fight.still = generator.Next() % 4 ? generator.Next() % (fight.strength + 1) : generator.Next() % 8000;
    return fight;
}

// A state of the sums: the login's after up to 30 fights, won and lost
Worth RandomState(Generator& generator)
{
    Worth worth;
    int const fights = static_cast<int>(generator.Next() % 31);
    for (int k = 0; k < fights; ++k)
        worth = Learned(worth, generator.Next() % 3 ? RandomLesson(generator) : RandomLoss(generator));
    return worth;
}

void TestAu3cLoss()
{
    constexpr std::uint32_t seed = SEED + 303;
    Generator generator;
    generator.state = seed;
    constexpr double EPS = 1e-12;
    int raises = 0;
    int predicted = 0;
    int stepped = 0;
    int cheap = 0;
    int monotone = 0;
    int bounds = 0;
    double deepest = 1.0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        Worth const state = RandomState(generator);
        double const w = WorthOf(state);
        FightLesson const loss = RandomLoss(generator);
        Worth const after = Learned(state, loss);
        double const now = WorthOf(after);
        // I1: a loss never raises W
        raises += now > w + EPS;
        // I3: one loss lowers W by a bounded step: W' >= W sqrt(0.9 S / (0.9 S + c)), from beaten >= 0 (checked here,
        // not trusted); a loss not learned from (cost under LOSS_COST_MIN) leaves the sums as they were
        double const cost = LossCost(loss);
        if (LearnsFrom(loss))
        {
            double const floorStep = std::sqrt(WORTH_DECAY * state.spent / (WORTH_DECAY * state.spent + cost));
            stepped += now < w * floorStep - EPS;
            deepest = std::min(deepest, now / w);
        }
        else
            stepped += !SameWorth(after, state);
        // I2: spent exactly as W predicts, F^2 - T^2 = W^2 cost (F rounded up to the next thousandth, so the bound
        // binds): W unchanged
        FightLesson exact = loss;
        exact.died = false;
        exact.fled = true;
        exact.startPct = generator.Range(10.0f, 100.0f);
        exact.takePct = generator.Range(0.0f, exact.startPct - 6.0f);
        double const exactCost = LossCost(exact);
        double const t = exact.still / 1000.0;
        exact.strength = static_cast<std::uint32_t>(std::ceil(1000.0 * std::sqrt(w * w * exactCost + t * t)));
        predicted += std::fabs(WorthOf(Learned(state, exact)) - w) > 1e-9;
        // I4: a run of leaves that cost less than LOSS_COST_MIN leaves the sums unchanged
        Worth run = state;
        int const leaves = 1 + static_cast<int>(generator.Next() % 20);
        for (int k = 0; k < leaves; ++k)
        {
            FightLesson free = RandomLoss(generator);
            free.fled = true;
            free.takePct = std::max(0.0f, free.startPct - generator.Range(0.0f, 4.99f));
            run = Learned(run, free);
        }
        cheap += !SameWorth(run, state);
        // I5: more spent never raises W (a lower take, a higher start at a death), more beaten never lowers it (a
        // higher F, a lower T)
        FightLesson dearer = loss;
        if (loss.fled)
            dearer.takePct = generator.Range(0.0f, loss.takePct);
        else
            dearer.startPct = generator.Range(loss.startPct, 100.0f);
        FightLesson stronger = loss;
        stronger.strength = loss.strength + generator.Next() % 3000;
        stronger.still = static_cast<std::uint32_t>(generator.Next() % (loss.still + 1));
        monotone += WorthOf(Learned(state, dearer)) > now + EPS;
        monotone += WorthOf(Learned(state, stronger)) < now - EPS;
        // I7: W stays in [WORTH_FLOOR, WORTH_TOP] over a sequence of wins and losses
        Worth sequence = state;
        bool inside = w >= WORTH_FLOOR && w <= WORTH_TOP;
        for (int k = 0; k < 20; ++k)
        {
            sequence = Learned(sequence, generator.Next() % 2 ? RandomLesson(generator) : RandomLoss(generator));
            double const x = WorthOf(sequence);
            inside = inside && x >= WORTH_FLOOR && x <= WORTH_TOP && sequence.spent > 0.0 && std::isfinite(x);
        }
        bounds += !inside;
    }
    std::printf("AU3c the deepest one-loss step: W' / W >= %.3f\n", deepest);
    ReportAw53("AU3c I1: a loss never raises the worth", INVARIANT_CASES, raises, seed);
    ReportAw53("AU3c I2: a loss spent exactly as W predicts leaves it unchanged", INVARIANT_CASES, predicted, seed);
    ReportAw53("AU3c I3: one loss lowers W by at most sqrt(0.9 S / (0.9 S + c)); one under C_MIN not at all",
               INVARIANT_CASES, stepped, seed);
    ReportAw53("AU3c I4: a run of leaves each costing under C_MIN leaves the worth unchanged", INVARIANT_CASES, cheap,
               seed);
    ReportAw53("AU3c I5: more spent never raises the worth, more beaten never lowers it", INVARIANT_CASES, monotone,
               seed);
    ReportAw53("AU3c I7: the worth stays within [1.25, 4] over wins and losses", INVARIANT_CASES, bounds, seed);

    // Named, one per word a loss can write; each from the login (W 2.0, beaten 2.0, spent 0.5)
    Worth const login;
    auto worthAfter = [&login](FightLesson const& fight) { return WorthOf(Learned(login, fight)); };
    auto word = [](FightLesson const& fight, bool many = false)
    { return std::string(LessonWord(fight, many, false, false)); };
    // A death begun at 89 %, F 1.5: beaten 2.25 (under W^2 0.89 = 3.56), W sqrt((1.8 + 2.25) / (0.45 + 0.89))
    FightLesson const died89 = Lesson(1500, 89.0f, 0.0f, true);
    // A flight from 100 % taken at 30 %, F 1.5, T 0.5: beaten F^2 - T^2 = 2.0 (under W^2 0.7 = 2.8)
    FightLesson flight = Lesson(1500, 100.0f, 30.0f);
    flight.fled = true;
    flight.takePct = 30.0f;
    flight.still = 500;
    // The same flight dying later: still the take's lesson
    FightLesson flightDied = flight;
    flightDied.died = true;
    flightDied.lowestPct = 0.0f;
    // A death to what W said is stronger (F 3: F^2 9 above W^2 1.0 = 4): exactly as predicted, W unchanged
    FightLesson const strongDeath = Lesson(3000, 100.0f, 0.0f, true);
    FightLesson cheapLeave = flight;
    cheapLeave.takePct = 96.0f;
    FightLesson unknownTake = flight;
    unknownTake.takePct = -1.0f;
    FightLesson besideLeave = flight;
    besideLeave.beside = true;
    FightLesson besideDeath = strongDeath;
    besideDeath.beside = true;
    FightLesson const lowDeath = Lesson(1000, 4.0f, 0.0f, true);
    bool const lostOk =
        word(died89) == "lost" && std::fabs(worthAfter(died89) - std::sqrt((1.8 + 2.25) / (0.45 + 0.89))) < 1e-9 &&
        word(flight) == "lost" && std::fabs(worthAfter(flight) - std::sqrt((1.8 + 2.0) / (0.45 + 0.7))) < 1e-9 &&
        word(flightDied) == "lost" && worthAfter(flightDied) == worthAfter(flight) && word(strongDeath) == "lost" &&
        std::fabs(worthAfter(strongDeath) - WORTH_START) < 1e-12;
    CheckAw53(lostOk,
              "AU3c named, lost: a death at 89 % and a flight taken at 30 % lower W by F^2 - T^2 against "
              "W^2 cost; a flight that died later teaches its take; a death as W predicted leaves W 2.0");
    bool const blockedOk = word(cheapLeave) == "fled" && word(unknownTake) == "fled" && word(besideLeave) == "fled" &&
                           word(flight, true) == "fled" && word(strongDeath, true) == "many" &&
                           word(besideDeath) == "beside" && word(lowDeath) == "hurt" &&
                           word(Lesson(2000, 89.0f, 75.0f)) == "hurt" && word(Lesson(2000, 100.0f, 75.0f)) == "learned";
    bool blockedSame = true;
    for (FightLesson const& fight : {cheapLeave, unknownTake, besideLeave, besideDeath, lowDeath})
        blockedSame = blockedSame && SameWorth(Learned(login, fight), login);
    CheckAw53(
        blockedOk && blockedSame,
        "AU3c named, the gates keep their words: a leave under C_MIN, one with no take health, one beside, a "
        "many fight's flight fled; a death beside beside, one from 4 % hurt; a win from 89 % hurt; nothing learned");
    // The lone bot: a won fight gives the same next as before AU3c, and its seconds count as before; red on the old
    // rule: the loss cases above would not have moved W (a flight and a death under 90 % taught nothing)
    bool lone = true;
    for (FightLesson const& won : {Lesson(2000, 100.0f, 75.0f), Lesson(1000, 95.0f, 20.0f), Lesson(4000, 90.0f, 1.0f)})
        lone = lone && SameWorth(Learned(login, won), OldLearned(login, won)) && TimesFight(won) == OldTimesFight(won);
    bool const oldRed = SameWorth(OldLearned(login, died89), login) && SameWorth(OldLearned(login, flight), login);
    CheckAw53(lone && oldRed,
              "AU3c named, a won fight learns and is timed as before; the old rule leaves the losses "
              "untaught (the named lost case is red on it)");
}

// AU5b (AU.15): the take's call follows every creature the engine's calls can reach (CallChain). The engine's answer
// is a generated table per caller and callee; the place part is the rule's own (WouldAssistByPlace)
struct CallTable
{
    std::array<std::uint32_t, PICTURE_SIZE> answers{};  // per caller slot, the callee slots that answer its call
    std::uint32_t atBot = 0;                            // the callees that answer the target at the bot's place
    int asked = 0;

    bool operator()(std::int16_t caller, std::int16_t callee, bool fromBot)
    {
        ++asked;
        std::uint32_t const bit = UnitBit(static_cast<std::size_t>(callee));
        return ((fromBot ? atBot : answers[static_cast<std::size_t>(caller)]) & bit) != 0;
    }
};

std::uint32_t MaskOf(UnitList const& list)
{
    std::uint32_t mask = 0;
    for (std::uint8_t i = 0; i < list.size; ++i)
        mask |= UnitBit(static_cast<std::size_t>(list.refs[i]));
    return mask;
}

int Bits(std::uint32_t mask)
{
    int bits = 0;
    for (; mask; mask &= mask - 1)
        ++bits;
    return bits;
}

// The target standing at the bot's place, as CallChain asks from there
Seen AimAtBot(Picture const& picture, std::int16_t target)
{
    Seen aim = picture.units[target];
    aim.x = picture.self.x;
    aim.y = picture.self.y;
    aim.z = picture.self.z;
    return aim;
}

// The calls' reach by a search of its own: every pair asked again until a round adds nobody
std::uint32_t ReachedByAllPairs(Picture const& picture, std::int16_t target, bool fromBot, CallTable const& table,
                                int& rounds)
{
    Seen const& aim = picture.units[target];
    Seen const atBot = AimAtBot(picture, target);
    std::uint32_t reached = 0;
    rounds = 0;
    for (bool changed = true; changed; ++rounds)
    {
        changed = false;
        for (std::size_t i = 0; i < picture.count; ++i)
        {
            std::uint32_t const bit = UnitBit(i);
            if ((reached & bit) || i == static_cast<std::size_t>(target))
                continue;
            Seen const& unit = picture.units[i];
            bool joins = (WouldAssistByPlace(unit, aim, ASSIST_YARDS) &&
                          (table.answers[static_cast<std::size_t>(target)] & bit)) ||
                         (fromBot && WouldAssistByPlace(unit, atBot, ASSIST_YARDS) && (table.atBot & bit));
            for (std::size_t c = 0; c < picture.count && !joins; ++c)
                joins = (reached & UnitBit(c)) && WouldAssistByPlace(unit, picture.units[c], ASSIST_YARDS) &&
                        (table.answers[c] & bit);
            if (joins)
            {
                reached |= bit;
                changed = true;
            }
        }
    }
    return reached;
}

void ReportAu5b(char const* name, int cases, int counterexamples)
{
    std::printf("AU5b invariant %s: %d cases, %d counterexamples (seed %u)\n", name, cases, counterexamples,
                SEED + 505);
    Check(cases >= INVARIANT_CASES && counterexamples == 0, name);
}

// Invariants over generated pictures (dense to sparse, creatures busy or free, players and allies among them, the bot
// of every role): the chain holds the one hop (monotone); each creature enters once and never the target; it is
// exactly what the search over all pairs reaches (a fixed point, nothing beyond it), within count + 1 rounds and
// fewer than count x count asked pairs; a take whose call reaches no one beyond the target's own hop is the one hop
// and prices as it; the formation clause marks the same members. Red on the old rule: the one-hop mutant misses the
// search's reach (generated) and the named line
void TestAu5bChain()
{
    Generator generator;
    generator.state = SEED + 505;
    int monotone = 0;
    int once = 0;
    int closure = 0;
    int bounded = 0;
    int lone = 0;
    int loneCases = 0;
    int formation = 0;
    int mutantMisses = 0;
    int mostAsked = 0;
    int mostRounds = 0;
    for (int n = 0; n < INVARIANT_CASES; ++n)
    {
        Picture picture;
        picture.self.guid = BOT;
        picture.self.level = 40;
        picture.self.x = generator.Range(-25.0f, 25.0f);
        picture.self.y = generator.Range(-25.0f, 25.0f);
        picture.self.z = generator.Range(-2.0f, 2.0f);
        picture.self.role = static_cast<Role>(generator.Next() % static_cast<std::uint32_t>(Role::Count));
        std::size_t const count = 1 + generator.Next() % PICTURE_SIZE;
        float const box = generator.Range(6.0f, 40.0f);
        for (std::size_t k = 0; k < count; ++k)
        {
            Seen unit =
                Hostile(100 + k, generator.Range(-box, box), generator.Range(-box, box), generator.Range(0.0f, 1.5f));
            unit.z = generator.Range(-4.0f, 4.0f);
            std::uint32_t const busy = generator.Next() % 10;
            unit.busy = busy < 6    ? Busy::Idle
                        : busy == 6 ? Busy::OnPath
                        : busy == 7 ? Busy::Fighting
                        : busy == 8 ? Busy::Dead
                                    : Busy::Evading;
            if (generator.Next() % 10 == 0)
                unit.side = Side::Ally;
            if (generator.Next() % 12 == 0)
                unit.type = UnitType::Player;
            picture.units[picture.count++] = unit;
        }
        std::int16_t const target = static_cast<std::int16_t>(generator.Next() % count);
        std::uint32_t const all = count >= 32 ? ~std::uint32_t(0) : (std::uint32_t(1) << count) - 1;
        CallTable table;
        for (std::size_t c = 0; c < count; ++c)
            table.answers[c] = (generator.Next() | generator.Next()) & all;
        table.atBot = (generator.Next() | generator.Next()) & all;
        bool const fromBot = OpensFromRange(picture.self.role);
        CallTable hopAsks = table;
        CallTable chainAsks = table;
        UnitList const hop = CallChain(picture, target, ASSIST_YARDS, CallReach::OneHop, fromBot, hopAsks);
        UnitList const chain = CallChain(picture, target, ASSIST_YARDS, CallReach::Chain, fromBot, chainAsks);
        std::uint32_t const hopMask = MaskOf(hop);
        std::uint32_t const chainMask = MaskOf(chain);
        monotone += (hopMask & ~chainMask) != 0;
        once += Bits(chainMask) != chain.size || (chainMask & UnitBit(static_cast<std::size_t>(target))) != 0;
        int rounds = 0;
        std::uint32_t const reached = ReachedByAllPairs(picture, target, fromBot, table, rounds);
        closure += reached != chainMask;
        bounded += rounds > static_cast<int>(count) + 1 || chainAsks.asked >= static_cast<int>(count * count);
        mostAsked = std::max(mostAsked, chainAsks.asked);
        mostRounds = std::max(mostRounds, rounds);
        // Lone: nobody free within the radius of the bot's place (when it counts) or of a one-hop joiner beyond the
        // hop; with no joiner at all this is the target with no creature within the radius
        Seen const atBot = AimAtBot(picture, target);
        bool alone = true;
        for (std::size_t i = 0; i < count && alone; ++i)
        {
            if (i == static_cast<std::size_t>(target) || (hopMask & UnitBit(i)))
                continue;
            alone = !(fromBot && WouldAssistByPlace(picture.units[i], atBot, ASSIST_YARDS));
            for (std::uint8_t j = 0; j < hop.size && alone; ++j)
                alone = !WouldAssistByPlace(picture.units[i], picture.units[hop.refs[j]], ASSIST_YARDS);
        }
        if (alone)
        {
            ++loneCases;
            bool same = chain.size == hop.size;
            for (std::uint8_t j = 0; same && j < hop.size; ++j)
                same = chain.refs[j] == hop.refs[j];
            lone += !same || !SameAnswer(JudgeTarget(picture, THE_BOT, target, hop),
                                         JudgeTarget(picture, THE_BOT, target, chain));
        }
        // The formation clause after the call (JoinersIn): the same members marked whichever call came first
        UnitList members;
        for (std::size_t i = 0; i < count; ++i)
            if (i != static_cast<std::size_t>(target) && generator.Next() % 3 == 0)
                members.refs[members.size++] = static_cast<std::int16_t>(i);
        std::uint16_t const groupAI = static_cast<std::uint16_t>(generator.Next() % 4);
        bool const leads = generator.Next() % 2 == 0;
        UnitList hopFormed = hop;
        UnitList chainFormed = chain;
        JoinFormation(picture, target, hopFormed, members, groupAI, leads);
        JoinFormation(picture, target, chainFormed, members, groupAI, leads);
        formation += hopFormed.formation != chainFormed.formation || (MaskOf(hopFormed) & ~MaskOf(chainFormed)) != 0;
        flightMutant = FlightMutant::CallOneHop;
        CallTable mutantAsks = table;
        mutantMisses +=
            MaskOf(CallChain(picture, target, ASSIST_YARDS, CallReach::Chain, fromBot, mutantAsks)) != reached;
        flightMutant = FlightMutant::None;
    }
    ReportAu5b("AU5b chain, the one hop is kept (monotone)", INVARIANT_CASES, monotone);
    ReportAu5b("AU5b chain, each creature once and never the target", INVARIANT_CASES, once);
    ReportAu5b("AU5b chain, exactly the search's reach (a fixed point)", INVARIANT_CASES, closure);
    ReportAu5b("AU5b chain, within count + 1 rounds and under count x count asks", INVARIANT_CASES, bounded);
    ReportAu5b("AU5b chain, the formation clause marks the same members", INVARIANT_CASES, formation);
    std::printf("AU5b lone takes: %d of %d cases\n", loneCases, INVARIANT_CASES);
    Check(loneCases > INVARIANT_CASES / 20, "AU5b generated cases hold lone takes");
    ReportAu5b("AU5b chain, a take that reaches no one beyond its hop prices as the one hop", INVARIANT_CASES, lone);
    std::printf("AU5b mutant one hop: %d of %d cases miss the search's reach; most asks %d, most rounds %d\n",
                mutantMisses, INVARIANT_CASES, mostAsked, mostRounds);
    CheckAw53(mutantMisses > 0, "AU5b the one-hop mutant is caught on generated pictures (red on the old rule)");

    // Named: creatures in a line 9 yd apart, the aim at one end (AU9's F4 chain), one more 6 yd beside the bot 35 yd
    // away: the one hop brings the first, the chain the line; the bot's place counts only for an opener from range
    Picture line = Linked({Hostile(10, 0.0f, 0.0f), Hostile(11, 9.0f, 0.0f), Hostile(12, 18.0f, 0.0f),
                           Hostile(13, 27.0f, 0.0f), Hostile(14, 0.0f, 41.0f)});
    line.self.y = 35.0f;
    auto anyone = [](std::int16_t, std::int16_t, bool) { return true; };
    UnitList const lineHop = CallChain(line, 0, ASSIST_YARDS, CallReach::OneHop, true, anyone);
    UnitList const lineMelee = CallChain(line, 0, ASSIST_YARDS, CallReach::Chain, false, anyone);
    UnitList const lineRanged = CallChain(line, 0, ASSIST_YARDS, CallReach::Chain, true, anyone);
    flightMutant = FlightMutant::CallOneHop;
    UnitList const lineMutant = CallChain(line, 0, ASSIST_YARDS, CallReach::Chain, false, anyone);
    flightMutant = FlightMutant::None;
    std::uint32_t const theLine = UnitBit(1) | UnitBit(2) | UnitBit(3);
    CheckAw53(MaskOf(lineHop) == UnitBit(1) && MaskOf(lineMelee) == theLine &&
                  MaskOf(lineRanged) == (theLine | UnitBit(4)) && lineMutant.size == 1,
              "AU5b named, the line: one hop 1, the chain 3, from range 4 with the one beside the bot; the "
              "one-hop mutant stops at 1");
    TargetAnswer const lineOld = JudgeTarget(line, THE_BOT, 0, lineHop);
    TargetAnswer const lineNew = JudgeTarget(line, THE_BOT, 0, lineMelee);
    CheckAw53(lineNew.weight > lineOld.weight && lineNew.joins.size == lineOld.joins.size + 2,
              "AU5b named, the line's chain is priced in full: the weight rises by the two creatures beyond the hop");
    CheckAw53(OpensFromRange(Role::Ranged) && OpensFromRange(Role::Healer) && OpensFromRange(Role::Other) &&
                  !OpensFromRange(Role::Melee) && !OpensFromRange(Role::Tank),
              "AU5b named, melee and tanks open beside the target, every other role from range");

    // The engine's calls on the densest picture: 32 creatures within 3 yd, each answering only the next one's call,
    // so every caller asks every creature not yet counted
    std::vector<Seen> dense;
    for (std::uint64_t k = 0; k < PICTURE_SIZE; ++k)
        dense.push_back(Hostile(200 + k, 0.1f * static_cast<float>(k % 6), 0.1f * static_cast<float>(k / 6)));
    Picture packed = Linked(dense);
    CallTable path;
    for (std::size_t c = 0; c + 1 < PICTURE_SIZE; ++c)
        path.answers[c] = UnitBit(c + 1);
    UnitList const walked = CallChain(packed, 0, ASSIST_YARDS, CallReach::Chain, false, path);
    std::printf("AU5b engine calls on 32 packed creatures, a path of single answers: %d pairs asked, %u reached\n",
                path.asked, walked.size);
    CheckAw53(walked.size == PICTURE_SIZE - 1 && path.asked == 31 * 32 / 2,
              "AU5b named, the densest picture asks 496 pairs (fewer than 32 x 32) and reaches all 31");
}

// The engine's assist test as written in Creature::CanAssistTo (its faction branch): each clause an early return, in
// its order, so the pure rule's one expression is checked against the engine's own shape
bool EngineAssists(AssistClauses const& c)
{
    if (!c.aggressive || !c.alive || c.evading || c.enemyEvading || c.civilian || c.unselectable || c.engaged)
        return false;
    if (c.owned || c.ignoresCalls || !c.answersFaction || !c.hostile)
        return false;
    return c.sees;
}

// AU5c (AU.15): every combination of the clause values (the engine can see a bot unhidden whenever it sees it, so
// `sees` without `seesUnhidden` is left out): the engine's answer is the engine's; as if seen it differs only for a
// hidden bot (not seen, seen unhidden) whose every other clause holds, and only by adding the helper; a bot the
// callee cannot see unhidden counts no helper. Mutants: AU5b's rule (the hidden bot asked by the engine's sight) and
// the sight clause dropped whole
void TestAu5cSeen()
{
    int combos = 0;
    int engine = 0;
    int seen = 0;
    int monotone = 0;
    int onlyHidden = 0;
    int unseen = 0;
    int hiddenAdds = 0;
    int engineMutant = 0;
    int sightMutant = 0;
    for (std::uint32_t bits = 0; bits < (1u << 13); ++bits)
    {
        auto bit = [bits](int i) { return (bits >> i & 1u) != 0; };
        AssistClauses c;
        c.aggressive = bit(0);
        c.alive = bit(1);
        c.evading = bit(2);
        c.enemyEvading = bit(3);
        c.civilian = bit(4);
        c.unselectable = bit(5);
        c.engaged = bit(6);
        c.owned = bit(7);
        c.ignoresCalls = bit(8);
        c.answersFaction = bit(9);
        c.hostile = bit(10);
        c.sees = bit(11);
        c.seesUnhidden = bit(12);
        if (c.sees && !c.seesUnhidden)
            continue;
        ++combos;
        bool const asEngine = AnswersAsSeen(c, false);
        bool const asSeen = AnswersAsSeen(c, true);
        AssistClauses unhidden = c;
        unhidden.sees = c.seesUnhidden;
        bool const hidden = !c.sees && c.seesUnhidden;
        engine += asEngine != EngineAssists(c);
        seen += asSeen != EngineAssists(unhidden);
        monotone += asEngine && !asSeen;
        onlyHidden += asSeen != asEngine && !hidden;
        unseen += !c.seesUnhidden && asSeen;
        hiddenAdds += hidden && asSeen && !asEngine;
        flightMutant = FlightMutant::HiddenAsEngine;
        engineMutant += AnswersAsSeen(c, true) != EngineAssists(unhidden);
        flightMutant = FlightMutant::SightIgnored;
        sightMutant += AnswersAsSeen(c, true) != EngineAssists(unhidden);
        flightMutant = FlightMutant::None;
    }
    std::printf("AU5c assist clauses: %d combinations; a hidden bot's helper added in %d\n", combos, hiddenAdds);
    std::printf("AU5c mutants: AU5b's rule wrong in %d, sight dropped wrong in %d\n", engineMutant, sightMutant);
    Check(combos == 6144, "AU5c every consistent combination of the 13 clauses is asked");
    Check(engine == 0, "AU5c the engine's answer equals CanAssistTo's clauses in its order");
    Check(seen == 0, "AU5c as if seen equals the engine's answer for the bot unhidden");
    Check(monotone == 0, "AU5c as if seen never loses a helper the engine counts");
    Check(onlyHidden == 0, "AU5c as if seen differs from the engine only for a hidden bot");
    Check(unseen == 0, "AU5c a bot the callee cannot see unhidden counts no helper");
    Check(hiddenAdds == 1, "AU5c the hidden bot's helper is added where every other clause holds (one combination)");
    CheckAw53(engineMutant > 0, "AU5c AU5b's rule (the hidden bot asked by the engine's sight) is caught");
    CheckAw53(sightMutant > 0, "AU5c the sight clause dropped whole is caught");
}

// AZ10: a creature neutral to the bot at this place, idle, that joins a friend's fight within `joins` yards
Seen Neutral(std::uint64_t guid, float x, float y, float joins)
{
    Seen unit = Hostile(guid, x, y);
    unit.side = Side::Neither;
    unit.neutral = true;
    unit.sightJoinYards = joins;
    unit.bandYards = 5.0f;
    return unit;
}

// AZ10 (AZ.3): who helps a neutral target. The pack is the one bots died to (creature 7997: 12 within 8 yd, their aggro
// range 18 yd); the engine's part is the rule's own clauses, `friends` the units friendly to the target
void TestAz10Neutral()
{
    constexpr float SIGHT_JOIN = 18.0f;
    auto judged = [](Picture const& picture, std::uint32_t friends, bool fromBot = false)
    {
        auto asks = [&](std::int16_t, std::int16_t callee, bool)
        {
            if (picture.units[callee].side == Side::Enemy)
                return true;
            SightJoinClauses clauses;
            clauses.friendly = (friends & UnitBit(static_cast<std::size_t>(callee))) != 0;
            clauses.free = clauses.sees = true;
            return JoinsBySight(clauses);
        };
        return JudgeTarget(picture, THE_BOT, 0, CallChain(picture, 0, ASSIST_YARDS, CallReach::Chain, fromBot, asks));
    };
    auto many = [](TargetAnswer const& a, std::uint8_t joins)
    { return !a.take && a.reason == TargetReason::Many && a.joins.size == joins; };
    auto alone = [](TargetAnswer const& a) { return a.take && !a.joins.size; };

    std::vector<Seen> units{Neutral(100, 30.0f, 0.0f, SIGHT_JOIN)};
    for (std::uint64_t k = 1; k < 12; ++k)
        units.push_back(
            Neutral(100 + k, 30.0f + static_cast<float>(k % 4) * 2.0f, static_cast<float>(k / 4) * 3.0f, SIGHT_JOIN));
    Picture const pack = Linked(units);
    std::uint32_t const everyone = 0xFFEu;
    CheckAw53(many(judged(pack, everyone), 11), "AZ10 a neutral target with 11 of its own: left, many, 11 joiners");
    CheckAw53(alone(judged(pack, 0)), "AZ10 a neutral target with 11 of another neutral faction: alone");

    std::vector<Seen> mixed = units;
    mixed[0] = Hostile(100, 30.0f, 0.0f);
    Picture const hostileTarget = Linked(mixed);
    CheckAw53(alone(judged(hostileTarget, everyone)), "AZ10 a hostile target with neutral neighbours: alone");

    // How near: its own reach of the fight's place, the call's radius no part of it, within its height band
    auto pair = [&](Seen const& other) { return Linked({Neutral(100, 30.0f, 0.0f, SIGHT_JOIN), other}); };
    auto joinsAt = [&](Seen const& other, bool fromBot = false)
    { return judged(pair(other), UnitBit(1), fromBot).joins.size == 1; };
    CheckAw53(joinsAt(Neutral(101, 30.0f, 17.9f, SIGHT_JOIN)) && !joinsAt(Neutral(101, 30.0f, 18.1f, SIGHT_JOIN)),
              "AZ10 a neutral helper comes from its aggro range, beyond the call's 10 yd");
    CheckAw53(joinsAt(Neutral(101, 30.0f, 4.9f, 5.0f)) && !joinsAt(Neutral(101, 30.0f, 5.1f, 5.0f)),
              "AZ10 a creature the engine asks only within 5 yd joins only there");
    CheckAw53(!joinsAt(Neutral(101, 30.0f, 1.0f, 0.0f)), "AZ10 one that starts no attack never joins");
    Seen above = Neutral(101, 30.0f, 3.0f, SIGHT_JOIN);
    above.z = 5.1f;
    CheckAw53(!joinsAt(above), "AZ10 one above its height band does not join");
    Seen const besideBot = Neutral(101, 0.0f, 10.0f, SIGHT_JOIN);
    CheckAw53(joinsAt(besideBot, true) && !joinsAt(besideBot, false),
              "AZ10 one beside the bot joins when the bot opens from range");
    Picture fought = Linked({Neutral(100, 5.0f, 0.0f, SIGHT_JOIN), Neutral(101, 5.0f, 9.0f, SIGHT_JOIN)});
    fought.units[0].side = Side::Enemy;
    CheckAw53(judged(fought, UnitBit(1)).joins.size == 1,
              "AZ10 a neutral that already fights the bot keeps its helpers");
    Seen const onceMore = Neutral(102, 30.0f, 30.0f, SIGHT_JOIN);
    Picture const row =
        Linked({Neutral(100, 30.0f, 0.0f, SIGHT_JOIN), Neutral(101, 30.0f, 15.0f, SIGHT_JOIN), onceMore});
    CheckAw53(judged(row, UnitBit(1) | UnitBit(2)).joins.size == 1,
              "AZ10 one that joined brings nobody: the next stands 30 yd from the fight");
    CheckAw53(!HasReach(units[1]) && !Covers(units[1], units[1].x, units[1].y, 5.0f),
              "AZ10 a neutral creature has no circle for the walk");

    int clauses = 0;
    for (std::uint32_t bits = 0; bits < 16; ++bits)
        clauses += JoinsBySight({(bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0, (bits & 8) != 0}) != (bits == 11);
    Check(!clauses, "AZ10 a friend of the target, free, not owned and seeing the bot joins, no other");

    neutralMutant = NeutralMutant::TargetIgnored;
    bool const ignored = alone(judged(hostileTarget, everyone));
    neutralMutant = NeutralMutant::EveryNeutral;
    bool const every = alone(judged(pack, 0));
    neutralMutant = NeutralMutant::JoinerCalls;
    bool const calls = judged(row, UnitBit(1) | UnitBit(2)).joins.size == 1;
    neutralMutant = NeutralMutant::None;
    CheckAw53(!ignored, "AZ10 mutant: the target's side ignored is caught");
    CheckAw53(!every, "AZ10 mutant: every neutral counted is caught");
    CheckAw53(!calls, "AZ10 mutant: a joiner that brings the neutrals near itself is caught");
}

// AZ11 (AZ.4): the other side's people. A creature is described by what the fill reads off it; the rows are named
// creatures of the world with their faction template's own mask (1 players, 2 Alliance, 4 Horde, 8 monsters)
void TestAz11Town()
{
    constexpr std::uint32_t ALLIANCE = 2;
    constexpr std::uint32_t HORDE = 4;
    struct Folk
    {
        bool hostile = true;
        std::uint32_t groups = 0;
        std::uint32_t otherSide = 0;
        bool battle = false;
        bool asked = false;
    };
    // A creature ten levels below the bot, so its strength alone would always be taken
    auto described = [](Folk const& folk, std::uint64_t fights = 0)
    {
        Seen unit = Hostile(100, 20.0f, 0.0f);
        unit.levelDiff = -10;
        unit.fightsGuid = fights;
        unit.busy = fights ? Busy::Fighting : Busy::Idle;
        unit.enemyFolk =
            EnemyFolk(folk.hostile, folk.groups, folk.otherSide, folk.battle, [&folk] { return folk.asked; });
        return unit;
    };
    auto judged = [&](Seen const& unit) { return JudgeTarget(Linked({unit}), THE_BOT, 0, {}); };
    auto town = [](TargetAnswer const& a)
    { return !a.take && !a.pull && !a.asks && a.reason == TargetReason::Town && a.weight > 0; };

    Folk const theirGuard{true, 3, ALLIANCE};      // 2512, seen by the Horde
    Folk const theirGuardToo{true, 5, HORDE};      // 3501, seen by the Alliance
    Folk const theirsUnflagged{true, 4, HORDE};    // 3338: no player's bit
    Folk const ownGuard{false, 5, ALLIANCE};       // 3501, seen by the Horde
    Folk const wild{true, 8, ALLIANCE};            // 1270, and any wild creature beside a town
    Folk const theirsAtPeace{false, 2, ALLIANCE};  // 7997: hostile to nobody
    Folk const ownAngry{true, 5, ALLIANCE};        // the bot's own side, hostile through a lost reputation
    Folk const inBattle{true, 3, ALLIANCE, true};  // a battleground's guard
    Folk const quests{true, 3, ALLIANCE, false, true};
    CheckAw53(town(judged(described(theirGuard))), "AZ11 a guard of the enemy is left as town, though weak");
    CheckAw53(town(judged(described(theirGuardToo))) && town(judged(described(theirsUnflagged))),
              "AZ11 so are the other side's people seen by the Alliance, with a player's bit or without");
    auto stays = [&](Folk const& folk)
    {
        TargetAnswer const answer = judged(described(folk));
        return answer.take && answer.reason == TargetReason::None;
    };
    CheckAw53(stays(ownGuard), "AZ11 a guard of the bot's side is never left as town");
    CheckAw53(stays(wild), "AZ11 a wild creature beside the town is judged by its strength");
    CheckAw53(stays(theirsAtPeace) && stays(ownAngry), "AZ11 so are one hostile to nobody and an angry one of its own");
    CheckAw53(stays(inBattle), "AZ11 a battleground's guard is judged by its strength");
    CheckAw53(stays(quests), "AZ11 a quest's target in the town is judged by its strength");

    // The quests are read only for one that passed the rest
    int asks = 0;
    auto const count = [&asks]
    {
        ++asks;
        return false;
    };
    EnemyFolk(false, 3, ALLIANCE, false, count);
    EnemyFolk(true, 8, ALLIANCE, false, count);
    EnemyFolk(true, 3, ALLIANCE, true, count);
    CheckAw53(asks == 0 && EnemyFolk(true, 3, ALLIANCE, false, count) && asks == 1,
              "AZ11 the quests are read only for a creature the rest covers");

    // A fight already begun is judged as any: with the bot, a group member or the group's pet, not with a stranger
    auto fighting = [&](std::uint64_t whom)
    {
        Seen const unit = described(theirGuard, whom);
        return JudgeTarget(
            Linked({unit, Friend(201, Kind::Group, 20.0f, 3.0f), Friend(202, Kind::Player, 20.0f, 4.0f)}), THE_BOT, 0,
            {});
    };
    CheckAw53(fighting(BOT).take && fighting(201).take, "AZ11 one that fights the bot or its group is no town's");
    CheckAw53(town(fighting(202)) && town(fighting(999)), "AZ11 one that fights a stranger is left still");

    // A generated crowd: town exactly for the units the two clauses name, every other answer as without the mark
    constexpr std::uint32_t seed = SEED + 711;
    Generator generator;
    generator.state = seed;
    int wrong = 0;
    int towns = 0;
    for (int run = 0; run < 2000; ++run)
    {
        std::vector<Seen> units;
        int const count8 = 1 + static_cast<int>(generator.Next() % 8);
        for (int i = 0; i < count8; ++i)
        {
            Seen unit = generator.Next() % 4 ? Hostile(100 + i, static_cast<float>(generator.Next() % 40),
                                                       static_cast<float>(generator.Next() % 40))
                                             : Friend(100 + i, Kind::Group);
            unit.levelDiff = static_cast<std::int16_t>(static_cast<int>(generator.Next() % 16) - 8);
            std::uint32_t const whom = generator.Next() % 4;
            unit.fightsGuid = whom == 0 ? BOT : whom == 1 ? 100 + generator.Next() % 8 : 0;
            unit.busy = unit.fightsGuid ? Busy::Fighting : Busy::Idle;
            unit.enemyFolk = unit.side == Side::Enemy && generator.Next() % 2;
            units.push_back(unit);
        }
        Picture const marked = Linked(units);
        for (Seen& unit : units)
            unit.enemyFolk = false;
        Picture const plain = Linked(units);
        for (std::int16_t slot = 0; slot < count8; ++slot)
        {
            TargetAnswer const with = JudgeTarget(marked, THE_BOT, slot, {});
            TargetAnswer const without = JudgeTarget(plain, THE_BOT, slot, {});
            Seen const& unit = marked.units[slot];
            bool ours = unit.fightsGuid == BOT;
            for (std::size_t k = 0; k < marked.count; ++k)
                ours = ours || (unit.fightsGuid == marked.units[k].guid && marked.units[k].kind == Kind::Group);
            bool const expected = unit.enemyFolk && !ours;
            towns += expected;
            wrong += expected ? !town(with) || with.weight != without.weight
                              : with.take != without.take || with.reason != without.reason;
        }
    }
    std::printf("AZ11 generated: seed %u, 2000 pictures, %d left as town, %d wrong\n", seed, towns, wrong);
    Check(!wrong && towns > 1000,
          "AZ11 generated: town exactly for the other side's people in no fight with the bot's");

    townMutant = TownMutant::AnySide;
    bool const own = stays(ownGuard);
    townMutant = TownMutant::QuestNamed;
    bool const quest = stays(quests);
    townMutant = TownMutant::Defence;
    bool const defence = fighting(BOT).take;
    townMutant = TownMutant::None;
    CheckAw53(!own, "AZ11 mutant: the bot's own guards shut a way is caught");
    CheckAw53(!quest, "AZ11 mutant: a quest's target left is caught");
    CheckAw53(!defence, "AZ11 mutant: one that fights the bot left is caught");
}

// Invariants 2 and 3, and care: the take
void TestAw53Take()
{
    constexpr std::uint32_t seed = SEED + 54;
    Generator generator;
    generator.state = seed;
    std::uint64_t guid = 100000;
    Generator asking;
    asking.state = seed + 1000;
    int askedBySlot = 0;
    int exact = 0;
    int bolder = 0;
    int holds = 0;
    int careful = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightCase c = RandomFight(generator, guid);
        c.worth = generator.Range(static_cast<float>(WORTH_FLOOR), static_cast<float>(WORTH_TOP));
        Picture const picture = c.Built();
        std::int16_t const slot = SlotOf(picture, c.target);
        UnitList const call = CallOf(picture, slot);
        UnitList joined;
        Picture const taken = AsTaken(picture, THE_BOT, slot, call, joined);
        SidesAnswer const around = JudgeSides(taken, THE_BOT);
        std::uint32_t const helpers = around.ours - StrengthAt(taken, THE_BOT);
        // AT4a: `sides` sums the enemies, `target` weighs their price
        std::uint32_t const weight = PriceOf(taken, around.enemies);
        TargetAnswer const answer = JudgeTarget(picture, THE_BOT, slot, call);
        TargetAnswer const care = JudgeTarget(picture, THE_BOT, slot, call, true);
        std::uint32_t const kept = KeptBot(c.worth, c.botHealth, RESERVE);
        std::uint32_t const careKept = KeptBot(c.worth, c.botHealth, CARE_RESERVE);
        bool const alone = around.enemies.size == 1 && around.enemies.refs[0] == slot;
        exact += answer.take != (kept + helpers >= weight) || answer.ours != kept + helpers ||
                 answer.weight != weight || care.take != (careKept + helpers >= weight && alone);
        // A slot asking: the same reserve on that unit's own part, at its own base (a group member's worth, the
        // prior when unknown, WS16c; another player's otherPlayer, a creature's rank, a pet's); drawn by a generator
        // of its own so the other cases stay as they were
        std::int16_t const asker = static_cast<std::int16_t>(asking.Next() % picture.count);
        Seen const& by = picture.units[asker];
        if (asker != slot && by.busy != Busy::Dead)
        {
            double const member = by.worthHundredths ? by.worthHundredths / 100.0 : WORTH_START;
            double const base =
                by.type == UnitType::Player ? (by.kind == Kind::Group ? member : STRENGTH.otherPlayer)
                : by.type == UnitType::Pet
                    ? STRENGTH.pet
                    : STRENGTH.rank[std::min(static_cast<std::size_t>(by.rank), STRENGTH.rank.size() - 1)];
            int const diff = std::clamp(static_cast<int>(by.levelDiff), -STRENGTH.levelSpan, +STRENGTH.levelSpan);
            auto keptOf = [&](double reserve)
            {
                double const share = std::clamp(static_cast<double>(by.healthPct), 0.0, 100.0) / 100.0 - reserve;
                return static_cast<std::uint32_t>(
                    std::lround(1000.0 * base * std::pow(STRENGTH.levelStep, diff) * std::sqrt(std::max(0.0, share))));
            };
            UnitList byJoined;
            Picture const byTaken = AsTaken(picture, asker, slot, call, byJoined);
            SidesAnswer const byAround = JudgeSides(byTaken, asker);
            std::uint32_t const byHelpers = byAround.ours - StrengthAt(byTaken, asker);
            std::uint32_t const byWeight = PriceOf(byTaken, byAround.enemies);
            bool const byAlone = byAround.enemies.size == 1 && byAround.enemies.refs[0] == slot;
            TargetAnswer const byAnswer = JudgeTarget(picture, asker, slot, call);
            TargetAnswer const byCare = JudgeTarget(picture, asker, slot, call, true);
            exact += byAnswer.take != (keptOf(RESERVE) + byHelpers >= byWeight) ||
                     byAnswer.ours != keptOf(RESERVE) + byHelpers || byAnswer.weight != byWeight ||
                     byCare.take != (keptOf(CARE_RESERVE) + byHelpers >= byWeight && byAlone);
            ++askedBySlot;
        }
        holds += answer.take && around.ours < weight;
        careful += care.take && !answer.take;
        FightCase more = c;
        if (generator.Next() % 2)
            more.worth = generator.Range(static_cast<float>(c.worth), static_cast<float>(WORTH_TOP));
        else
            more.botHealth = generator.Range(c.botHealth, 100.0f);
        more.careful = c.careful = generator.Next() % 2 == 0;
        bolder += c.Target().take && !more.Target().take;
    }
    std::printf("AW53 take: %d of the cases also asked by a slot\n", askedBySlot);
    ReportAw53("take exactly when W sqrt(max(0, h - r)) + helpers holds the weight; careful also alone",
               INVARIANT_CASES, exact, seed);
    ReportAw53("more worth or more health never turns take into leave", INVARIANT_CASES, bolder, seed);
    ReportAw53("where target takes, sides' ours around the bot on the same picture holds the enemies' price",
               INVARIANT_CASES, holds, seed);
    ReportAw53("care: nothing taken inside the stretch that is not taken outside", INVARIANT_CASES, careful, seed);

    // Invariant 3: the floor
    int floor = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        Seen creature = RandomFighter(generator, guid++, Side::Enemy);
        creature.type = UnitType::Creature;
        creature.rank = Rank::Normal;
        creature.healthPct = 100.0f;
        creature.levelDiff = static_cast<std::int16_t>(-static_cast<int>(generator.Next() % 21));
        if (creature.busy == Busy::Dead)
            creature.busy = Busy::Idle;
        if (generator.Next() % 4 == 0)
            Engage(creature, BOT);
        FightCase c;
        c.units = {creature};
        c.target = creature.guid;
        c.botFights = generator.Next() % 2 ? creature.guid : 0;
        c.worth = generator.Next() % 4 == 0
                      ? WORTH_FLOOR
                      : generator.Range(static_cast<float>(WORTH_FLOOR), static_cast<float>(WORTH_TOP));
        floor += !c.Target().take;
    }
    ReportAw53("floor: a full bot alone takes one ordinary creature at or below its level at any worth",
               INVARIANT_CASES, floor, seed);

    // Care: the stretch ends by time and by yards
    int stretch = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        CareFacts facts;
        facts.rose = generator.Next() % 8 != 0;
        facts.sameMap = generator.Next() % 8 != 0;
        facts.sinceRiseSeconds = generator.Next() % (2 * ROW_SECONDS);
        facts.deathYards = generator.Range(0.0f, 2.0f * ROW_YARDS);
        bool const outside =
            !facts.rose || !facts.sameMap || facts.sinceRiseSeconds >= ROW_SECONDS || facts.deathYards > ROW_YARDS;
        stretch += InCareStretch(facts) == outside;
    }
    ReportAw53("care: past ROW_SECONDS or beyond ROW_YARDS from the death's place is outside", INVARIANT_CASES, stretch,
               seed);
}

// A unit near the approach from the bot to the target: every ground the picture knows (a place, a home when evading,
// a route ahead, a velocity, a wander disc), every busy state
Seen RandomNeighbour(Generator& generator, std::uint64_t guid, Seen const& target)
{
    Seen unit = Foe(guid);
    float const along = generator.Range(-0.2f, 1.2f);
    unit.x = along * target.x + generator.Range(-30.0f, 30.0f);
    unit.y = along * target.y + generator.Range(-30.0f, 30.0f);
    unit.z = generator.Range(-15.0f, 15.0f);
    unit.homeX = unit.x + generator.Range(-15.0f, 15.0f);
    unit.homeY = unit.y + generator.Range(-15.0f, 15.0f);
    unit.homeZ = unit.z + generator.Range(-5.0f, 5.0f);
    unit.reachYards = generator.Next() % 8 ? generator.Range(3.0f, 25.0f) : 0.0f;
    unit.estimateRadius = generator.Next() % 2 ? 0.0f : generator.Range(0.0f, 8.0f);
    unit.known = unit.estimateRadius > 0.0f ? Known::Remembered : Known::Seen;
    unit.wanderYards = generator.Next() % 3 == 0 ? generator.Range(3.0f, 25.0f) : 0.0f;
    unit.type = generator.Next() % 12 == 0 ? UnitType::Player : UnitType::Creature;
    // One the bot does not keep away from; the others join nothing either (pvp-threat-selftest)
    if (unit.type == UnitType::Player)
        unit.reachYards = 0.0f;
    std::uint32_t const roll = generator.Next() % 6;
    if (roll == 1)
    {
        unit.busy = Busy::OnPath;
        unit.aheadCount = static_cast<std::uint8_t>(1 + generator.Next() % PATH_AHEAD_POINTS);
        float x = unit.x;
        float y = unit.y;
        for (std::size_t k = 0; k < unit.aheadCount; ++k)
        {
            x += generator.Range(-15.0f, 15.0f);
            y += generator.Range(-15.0f, 15.0f);
            unit.aheadX[k] = x;
            unit.aheadY[k] = y;
        }
    }
    else if (roll == 2)
    {
        unit.busy = Busy::OnPath;
        unit.moveX = generator.Range(-3.0f, 3.0f);
        unit.moveY = generator.Range(-3.0f, 3.0f);
    }
    else if (roll == 3)
        unit.busy = Busy::Evading;
    else if (roll == 4)
        Engage(unit, generator.Next() % 2 ? BOT : 999);
    else if (roll == 5)
        unit.busy = generator.Next() % 2 ? Busy::Dead : Busy::Idle;
    return unit;
}

// Invariant 4: who joins
void TestAw53Joins()
{
    constexpr std::uint32_t seed = SEED + 55;
    Generator generator;
    generator.state = seed;
    std::uint64_t guid = 200000;
    int sampled = 0;
    int undecided = 0;
    int twoEnds = 0;
    int fighting = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        Seen target = Foe(1);
        target.x = generator.Range(-80.0f, 80.0f);
        target.y = generator.Range(-80.0f, 80.0f);
        target.z = generator.Range(-15.0f, 15.0f);
        Seen const unit = RandomNeighbour(generator, 2, target);
        Picture picture = Worthy({target, unit}, 2.5);
        picture.self.z = generator.Range(-15.0f, 15.0f);
        Approach const approach{0.0f, 0.0f, picture.self.z, target.x, target.y, target.z};
        bool const joins = JudgeTarget(picture, THE_BOT, 0, UnitList{}).joins.size == 1;
        int const oracle = SampledJoin(picture.units[1], approach);
        undecided += oracle == 0;
        sampled += oracle != 0 && joins != (oracle > 0);
        twoEnds += OldJoin(picture.units[1], approach) && !joins;
        fighting += Fights(picture.units[1]) && joins;
    }
    std::printf("AW53 join oracle: %d of %d cases within the sampling's error, not decided\n", undecided,
                INVARIANT_CASES);
    ReportAw53("joins: reach anywhere on the approach, the wander disc grown by reach, the route ahead; nothing else",
               INVARIANT_CASES, sampled, seed);
    ReportAw53("joins: every joiner of the two-end rule still joins", INVARIANT_CASES, twoEnds, seed);
    ReportAw53("joins: a unit that fights someone never joins", INVARIANT_CASES, fighting, seed);

    int added = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightCase c = RandomFight(generator, guid);
        c.careful = generator.Next() % 3 == 0;
        Seen target;
        for (Seen const& unit : c.units)
            if (unit.guid == c.target)
                target = unit;
        FightCase more = c;
        more.units.push_back(RandomNeighbour(generator, guid++, target));
        if (more.units.back().busy == Busy::Fighting)
            more.units.back().fightsGuid = BOT;
        added += !c.Target().take && more.Target().take;
    }
    ReportAw53("joins: an enemy added never turns leave into take", INVARIANT_CASES, added, seed);
}

// AT1a (AT.5): who joins on the approach, over worlds with floors over each other and walls
void ReportAt1a(char const* name, int cases, int counterexamples, std::uint32_t seed)
{
    std::printf("AT1a invariant %s: %d cases, %d counterexamples (seed %u)\n", name, cases, counterexamples, seed);
    Check(cases > 0 && counterexamples == 0, name);
}

void CheckAt1a(bool ok, char const* what)
{
    std::printf("AT1a %s: %s\n", what, ok ? "passed" : "FAILED");
    Check(ok, what);
}

// The join on the approach as it stood before AT1a: both ends, no band, no sight, no pace. PieceReaches with every
// height searches the whole approach as it did (its stretch is 0 to 1)
bool OldJoinsOnApproach(Seen const& unit, Approach const& approach)
{
    if (!CountsForPoint(unit))
        return false;
    auto reaches = [&unit](float x, float y, float z)
    {
        float const planar = std::max(0.0f, GroundDistance(unit, x, y) - unit.estimateRadius);
        float const groundZ = unit.busy == Busy::Evading ? unit.homeZ : unit.z;
        return std::hypot(planar, groundZ - z) - unit.reachYards <= POINT_MARGIN_YARDS;
    };
    if (reaches(approach.fromX, approach.fromY, approach.fromZ) || reaches(approach.toX, approach.toY, approach.toZ))
        return true;
    float const radius = unit.estimateRadius;
    float const reach = unit.reachYards;
    float const all = NO_BAND_YARDS;
    if (unit.wanderYards > 0.0f && PieceReaches(approach, unit.homeX, unit.homeY, unit.homeX, unit.homeY, unit.homeZ,
                                                unit.wanderYards, reach, all))
        return true;
    if (unit.busy == Busy::Evading)
        return PieceReaches(approach, unit.homeX, unit.homeY, unit.homeX, unit.homeY, unit.homeZ, radius, reach, all);
    if (unit.busy == Busy::OnPath && unit.aheadCount > 0)
    {
        if (PieceReaches(approach, unit.x, unit.y, unit.aheadX[0], unit.aheadY[0], unit.z, radius, reach, all))
            return true;
        for (std::size_t i = 1; i < unit.aheadCount && i < PATH_AHEAD_POINTS; ++i)
            if (PieceReaches(approach, unit.aheadX[i - 1], unit.aheadY[i - 1], unit.aheadX[i], unit.aheadY[i], unit.z,
                             radius, reach, all))
                return true;
        return false;
    }
    if (unit.busy == Busy::OnPath && (unit.moveX != 0.0f || unit.moveY != 0.0f))
        return PieceReaches(approach, unit.x, unit.y, unit.x + unit.moveX * PATH_AHEAD_SECONDS,
                            unit.y + unit.moveY * PATH_AHEAD_SECONDS, unit.z, radius, reach, all);
    return PieceReaches(approach, unit.x, unit.y, unit.x, unit.y, unit.z, radius, reach, all);
}

// A wall from floor to sky: sight between two places on the map crosses it or not
struct SightWall
{
    float ax = 0.0f;
    float ay = 0.0f;
    float bx = 0.0f;
    float by = 0.0f;
};

bool SightCrosses(SightWall const& wall, float px, float py, float qx, float qy)
{
    auto side = [](double ox, double oy, double ax, double ay, double bx, double by)
    { return (ax - ox) * (by - oy) - (ay - oy) * (bx - ox); };
    double const s1 = side(wall.ax, wall.ay, wall.bx, wall.by, px, py);
    double const s2 = side(wall.ax, wall.ay, wall.bx, wall.by, qx, qy);
    double const s3 = side(px, py, qx, qy, wall.ax, wall.ay);
    double const s4 = side(px, py, qx, qy, wall.bx, wall.by);
    return ((s1 < 0.0 && s2 > 0.0) || (s1 > 0.0 && s2 < 0.0)) && ((s3 < 0.0 && s4 > 0.0) || (s3 > 0.0 && s4 < 0.0));
}

bool SightOpen(std::vector<SightWall> const& walls, float px, float py, float qx, float qy)
{
    for (SightWall const& wall : walls)
        if (SightCrosses(wall, px, py, qx, qy))
            return false;
    return true;
}

constexpr float STOREY_YARDS = 7.0f;             // the height between two floors over each other
constexpr float CREATURE_Z_ATTACK_YARDS = 3.0f;  // the engine's CREATURE_Z_ATTACK_RANGE

// One join case: the approach from the bot to a target, a unit near it filled as the game side will fill it (the band
// with both sizes, the sight from both ends to its place, a wanderer's pace on half of them, the approach's time on
// most), and the walls. A quarter of the worlds have one floor and no wall
struct JoinWorld
{
    Approach approach;
    Seen unit;
    std::vector<SightWall> walls;
    bool oneFloor = false;
};

JoinWorld RandomJoinWorld(Generator& generator, std::uint64_t guid)
{
    JoinWorld world;
    world.oneFloor = generator.Next() % 4 == 0;
    auto floor = [&]() { return world.oneFloor ? 0 : static_cast<int>(generator.Next() % 5) - 2; };
    auto height = [&](int storey) { return storey * STOREY_YARDS + generator.Range(-1.0f, 1.0f); };
    Seen target = Foe(1);
    target.x = generator.Range(-60.0f, 60.0f);
    target.y = generator.Range(-60.0f, 60.0f);
    int const botFloor = floor();
    target.z = height(generator.Next() % 3 ? botFloor : floor());
    Approach& approach = world.approach;
    approach = Approach{0.0f, 0.0f, height(botFloor), target.x, target.y, target.z};
    float const length = std::hypot(std::hypot(target.x, target.y), target.z - approach.fromZ);
    approach.seconds = generator.Next() % 4 ? length / generator.Range(2.5f, 14.0f) : 0.0f;
    Seen unit = RandomNeighbour(generator, guid, target);
    int const unitFloor = generator.Next() % 2 ? botFloor : floor();
    unit.z = height(unitFloor);
    unit.homeZ = world.oneFloor || generator.Next() % 5 ? height(unitFloor) : height(floor());
    float const size = generator.Range(0.5f, 3.0f);
    float const combat = generator.Next() % 3 ? 0.0f : generator.Range(0.0f, 2.0f);
    float const botSize = generator.Range(0.3f, 1.5f);
    unit.bandYards = generator.Next() % 10 ? CREATURE_Z_ATTACK_YARDS + combat + size + botSize : NO_BAND_YARDS;
    unit.wanderSpeed = unit.wanderYards > 0.0f && generator.Next() % 2 ? generator.Range(0.5f, 4.0f) : 0.0f;
    std::uint32_t const walls = world.oneFloor ? 0 : generator.Next() % 4;
    for (std::uint32_t k = 0; k < walls; ++k)
    {
        float const along = generator.Range(0.0f, 1.0f);
        float const cx = along * target.x + generator.Range(-25.0f, 25.0f);
        float const cy = along * target.y + generator.Range(-25.0f, 25.0f);
        float const angle = generator.Range(0.0f, 6.2831853f);
        float const half = generator.Range(3.0f, 20.0f);
        world.walls.push_back(SightWall{cx - std::cos(angle) * half, cy - std::sin(angle) * half,
                                        cx + std::cos(angle) * half, cy + std::sin(angle) * half});
    }
    unit.inSight = SightOpen(world.walls, approach.fromX, approach.fromY, unit.x, unit.y);
    unit.endSees = SightOpen(world.walls, approach.toX, approach.toY, unit.x, unit.y);
    world.unit = unit;
    return world;
}

// A place the unit can be at during the approach, by its ground as the picture holds it: its estimate's disc about its
// place (its home when evading, along its route or its velocity's stretch on a path) at its ground's height; for a
// wanderer also a place of its wander disc at its home's height that its pace reaches by the approach's end. False
// when the draw found none
bool DrawPlace(Generator& generator, Seen const& unit, Approach const& approach, bool wander, float& x, float& y,
               float& z)
{
    auto inDisc = [&](float radius, float& px, float& py)
    {
        float const angle = generator.Range(0.0f, 6.2831853f);
        float const r = radius * std::sqrt(generator.Range(0.0f, 1.0f));
        px += std::cos(angle) * r;
        py += std::sin(angle) * r;
    };
    if (wander)
    {
        for (int attempt = 0; attempt < 20; ++attempt)
        {
            x = unit.homeX;
            y = unit.homeY;
            inDisc(unit.wanderYards, x, y);
            z = unit.homeZ;
            bool const paced = unit.wanderSpeed > 0.0f && approach.seconds > 0.0f;
            if (!paced ||
                PlanarDistance(unit.x, unit.y, x, y) <= unit.estimateRadius + unit.wanderSpeed * approach.seconds)
                return true;
        }
        return false;
    }
    x = unit.x;
    y = unit.y;
    z = unit.z;
    if (unit.busy == Busy::Evading)
    {
        x = unit.homeX;
        y = unit.homeY;
        z = unit.homeZ;
    }
    else if (unit.busy == Busy::OnPath && unit.aheadCount > 0)
    {
        std::size_t const piece = generator.Next() % unit.aheadCount;
        float const ax = piece ? unit.aheadX[piece - 1] : unit.x;
        float const ay = piece ? unit.aheadY[piece - 1] : unit.y;
        float const u = generator.Range(0.0f, 1.0f);
        x = ax + u * (unit.aheadX[piece] - ax);
        y = ay + u * (unit.aheadY[piece] - ay);
    }
    else if (unit.busy == Busy::OnPath && (unit.moveX != 0.0f || unit.moveY != 0.0f))
    {
        float const u = generator.Range(0.0f, 1.0f);
        x += u * unit.moveX * PATH_AHEAD_SECONDS;
        y += u * unit.moveY * PATH_AHEAD_SECONDS;
    }
    inDisc(unit.estimateRadius, x, y);
    return true;
}

// The engine's test (Creature::CanStartAttack) at a point of the approach for a place the unit can be at: straight
// within its reach, within its band in height, in sight from the point of where it is (AT.5); margins for float noise
bool EngineJoins(Generator& generator, JoinWorld const& world)
{
    Seen const& unit = world.unit;
    Approach const& approach = world.approach;
    if (!CountsForPoint(unit) || Fights(unit))
        return false;
    constexpr int PLACES = 24;
    constexpr int POINTS = 200;
    for (int p = 0; p < PLACES; ++p)
    {
        float qx = 0.0f;
        float qy = 0.0f;
        float qz = 0.0f;
        if (!DrawPlace(generator, unit, approach, unit.wanderYards > 0.0f && p % 2 == 1, qx, qy, qz))
            continue;
        for (int k = 0; k <= POINTS; ++k)
        {
            float const t = static_cast<float>(k) / POINTS;
            float const px = approach.fromX + t * (approach.toX - approach.fromX);
            float const py = approach.fromY + t * (approach.toY - approach.fromY);
            float const pz = approach.fromZ + t * (approach.toZ - approach.fromZ);
            if (std::fabs(qz - pz) <= unit.bandYards - 0.01f &&
                std::hypot(PlanarDistance(qx, qy, px, py), qz - pz) <= unit.reachYards - 0.01f &&
                SightOpen(world.walls, px, py, unit.x, unit.y))
                return true;
        }
    }
    return false;
}

// Invariants (AT1a): 1 a unit outside its band at every point of the approach never joins; 2 a unit the engine's three
// conditions let attack at a point of the approach joins (no undercount), for every unit one wall at most hides (the
// shadow of one wall is convex: hidden from both ends, hidden from the whole approach); 3 with one floor and no wall
// every answer is as before when the pace is unknown, and a known pace only drops joiners; 4 the joiners do not depend
// on the units' order. Besides, the rule is its sampled oracle wherever the sampling decides
void TestAt1aJoins()
{
    constexpr std::uint32_t seed = SEED + 70;
    Generator generator;
    generator.state = seed;
    int sampled = 0;
    int undecided = 0;
    int outOfBand = 0;
    int outOfBandCases = 0;
    int under = 0;
    int engineCases = 0;
    int betweenEnds = 0;
    int manyWalls = 0;
    int asBefore = 0;
    int paceAdded = 0;
    int flatCases = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        JoinWorld const world = RandomJoinWorld(generator, 2);
        Seen const& unit = world.unit;
        Approach const& approach = world.approach;
        bool const joins = !Fights(unit) && JoinsOnApproach(unit, approach);
        int const oracle = SampledJoin(unit, approach);
        undecided += oracle == 0;
        sampled += oracle != 0 && joins != (oracle > 0);
        // 1: every ground height the rule measures from is farther than the band from the approach's heights
        float const low = std::min(approach.fromZ, approach.toZ);
        float const high = std::max(approach.fromZ, approach.toZ);
        auto apart = [&](float z) { return std::max(low - z, z - high) > unit.bandYards + 0.01f; };
        bool const evading = unit.busy == Busy::Evading;
        if ((evading || apart(unit.z)) && ((!evading && unit.wanderYards <= 0.0f) || apart(unit.homeZ)))
        {
            ++outOfBandCases;
            outOfBand += joins;
        }
        // 2: the engine's truth; with two walls or more a unit seen only between the ends is counted apart
        if (EngineJoins(generator, world))
        {
            ++engineCases;
            if (world.walls.size() <= 1)
                under += !joins;
            else
            {
                ++manyWalls;
                betweenEnds += !joins;
            }
        }
        // 3: one floor, no wall
        if (world.oneFloor)
        {
            ++flatCases;
            bool const old = !Fights(unit) && OldJoinsOnApproach(unit, approach);
            Approach unpaced = approach;
            unpaced.seconds = 0.0f;
            asBefore += (!Fights(unit) && JoinsOnApproach(unit, unpaced)) != old;
            paceAdded += joins && !old;
        }
    }
    std::printf("AT1a join oracle: %d of %d cases within the sampling's error, not decided\n", undecided,
                INVARIANT_CASES);
    ReportAt1a(
        "joins: reach within the band on the approach, the end in it, sight from either end, the pace; "
        "nothing else",
        INVARIANT_CASES, sampled, seed);
    ReportAt1a("joins: a unit outside its band at every point of the approach never joins", outOfBandCases, outOfBand,
               seed);
    ReportAt1a("joins: a unit the engine could let attack at a point of the approach joins (one wall at most)",
               engineCases - manyWalls, under, seed);
    std::printf(
        "AT1a joins: %d of %d engine joiners behind two walls or more seen only between the ends (not counted "
        "by the rule; the walk's keep-out meets them)\n",
        betweenEnds, manyWalls);
    ReportAt1a("joins: one floor and no wall, an unknown pace: every answer as before", flatCases, asBefore, seed);
    ReportAt1a("joins: one floor and no wall, a known pace: no joiner that did not join before", flatCases, paceAdded,
               seed);

    // 4: the same picture in another order, through `target` (AsTaken builds the approach and its time)
    int reordered = 0;
    for (int i = 0; i < INVARIANT_CASES / 10; ++i)
    {
        std::vector<Seen> units;
        Seen target = Foe(1);
        target.x = generator.Range(-60.0f, 60.0f);
        target.y = generator.Range(-60.0f, 60.0f);
        units.push_back(target);
        std::size_t const more = 2 + generator.Next() % 7;
        float const botZ = generator.Range(-8.0f, 8.0f);
        for (std::size_t k = 0; k < more; ++k)
        {
            Seen unit = RandomNeighbour(generator, 10 + k, target);
            unit.bandYards = generator.Next() % 10 ? generator.Range(3.8f, 10.0f) : NO_BAND_YARDS;
            unit.endSees = generator.Next() % 2 == 0;
            unit.inSight = generator.Next() % 3 != 0;
            unit.wanderSpeed = unit.wanderYards > 0.0f && generator.Next() % 2 ? generator.Range(0.5f, 4.0f) : 0.0f;
            units.push_back(unit);
        }
        float const speed = generator.Next() % 3 ? generator.Range(2.5f, 14.0f) : 0.0f;
        auto joiners = [&](std::vector<Seen> const& order)
        {
            Picture picture = Worthy(order, 2.5);
            picture.self.z = botZ;
            picture.self.speed = speed;
            std::int16_t slot = 0;
            for (std::size_t s = 0; s < order.size(); ++s)
                if (order[s].guid == target.guid)
                    slot = static_cast<std::int16_t>(s);
            TargetAnswer const answer = JudgeTarget(picture, THE_BOT, slot, UnitList{});
            std::vector<std::uint64_t> guids;
            for (std::uint8_t j = 0; j < answer.joins.size; ++j)
                guids.push_back(picture.units[answer.joins.refs[j]].guid);
            std::sort(guids.begin(), guids.end());
            return guids;
        };
        std::vector<Seen> shuffled = units;
        for (std::size_t s = shuffled.size(); s > 1; --s)
            std::swap(shuffled[s - 1], shuffled[generator.Next() % s]);
        reordered += joiners(units) != joiners(shuffled);
    }
    ReportAt1a("joins: the joiners do not depend on the units' order", INVARIANT_CASES / 10, reordered, seed);
}

// AT1b: the end's rays (EndRaysWanted, AsTaken's endBlind). The engine's sight from the target's place is drawn per
// unit; asking it of the wanted units alone and marking those it does not see judges as a picture where every unit's
// end sight is known; the pick judges each candidate with its own mask
void TestAt1bEndRays()
{
    constexpr std::uint32_t seed = SEED + 71;
    Generator generator;
    generator.state = seed;
    int const cases = INVARIANT_CASES / 10;
    int differ = 0;
    int picked = 0;
    int masked = 0;
    int asked = 0;
    int unseen = 0;
    auto sorted = [](UnitList const& list)
    {
        std::vector<std::int16_t> refs(list.refs.begin(), list.refs.begin() + list.size);
        std::sort(refs.begin(), refs.end());
        return refs;
    };
    auto noPoint = [](float, float, float) { return SafePoint{}; };
    for (int i = 0; i < cases; ++i)
    {
        std::vector<Seen> units;
        Seen target = Foe(1);
        target.x = generator.Range(-60.0f, 60.0f);
        target.y = generator.Range(-60.0f, 60.0f);
        units.push_back(target);
        std::size_t const more = 2 + generator.Next() % 7;
        for (std::size_t k = 0; k < more; ++k)
        {
            Seen unit = RandomNeighbour(generator, 10 + k, target);
            unit.bandYards = generator.Next() % 10 ? generator.Range(3.8f, 10.0f) : NO_BAND_YARDS;
            unit.inSight = generator.Next() % 3 != 0;
            unit.wanderSpeed = unit.wanderYards > 0.0f && generator.Next() % 2 ? generator.Range(0.5f, 4.0f) : 0.0f;
            units.push_back(unit);
        }
        Picture picture = Worthy(units, 2.5);
        picture.self.z = generator.Range(-8.0f, 8.0f);
        picture.self.speed = generator.Next() % 3 ? generator.Range(2.5f, 14.0f) : 0.0f;
        Picture known = picture;
        std::uint32_t const wanted = EndRaysWanted(picture, 0, UnitList{});
        std::uint32_t blind = 0;
        for (std::size_t s = 0; s < picture.count; ++s)
        {
            bool const sees = generator.Next() % 2 == 0;
            known.units[s].endSees = sees;
            unseen += !picture.units[s].inSight;
            if (!(wanted & UnitBit(s)))
                continue;
            ++asked;
            if (!sees)
                blind |= UnitBit(s);
        }
        masked += blind != 0;
        TargetAnswer const answer = JudgeTarget(picture, THE_BOT, 0, UnitList{}, false, blind);
        TargetAnswer const oracle = JudgeTarget(known, THE_BOT, 0, UnitList{});
        differ += sorted(answer.joins) != sorted(oracle.joins) || answer.take != oracle.take;
        std::array<PickCandidate, 1> candidates{};
        candidates[0].slot = 0;
        candidates[0].endBlind = blind;
        PickAnswer const pick = PickTarget(picture, candidates.data(), 1, false, WaitClock{}, 100, noPoint);
        picked += sorted(pick.answers[0].joins) != sorted(answer.joins) || pick.answers[0].take != answer.take;
    }
    std::printf("AT1b end rays: %d of %d units out of the bot's sight asked, %d of %d judgements with a blind unit\n",
                asked, unseen, masked, cases);
    std::printf("AT1b invariant end rays: %d cases, %d counterexamples, the pick %d (seed %u)\n", cases, differ, picked,
                seed);
    Check(masked > 0 && differ == 0, "end rays: asking only the wanted units judges as every end sight known");
    Check(picked == 0, "end rays: the pick judges a candidate with its own mask");
}

// AT1a by name: the approach from the bot at 0 0 0 to 40 0 0 unless named; a creature with a 10 yd reach and a 5 yd
// band
void TestAt1aNamed()
{
    Approach const flat{0.0f, 0.0f, 0.0f, 40.0f, 0.0f, 0.0f};
    Seen above = Foe(2);
    above.x = 20.0f;
    above.y = 5.0f;
    above.z = 8.0f;
    above.reachYards = 10.0f;
    above.bandYards = 5.0f;
    Seen flyer = above;
    flyer.bandYards = NO_BAND_YARDS;
    CheckAt1a(!JoinsOnApproach(above, flat) && JoinsOnApproach(flyer, flat) && OldJoinsOnApproach(above, flat),
              "named: a creature on the floor 8 yd above the approach joins no more, a flyer there still joins");
    // The approach rises 1 yd in 2; the planar-nearest point lies 13.5 yd below the creature, a later point within
    // its band and its reach plus the margin
    Approach const slope{0.0f, 0.0f, 0.0f, 40.0f, 0.0f, 20.0f};
    Seen climb = Foe(3);
    climb.x = 5.0f;
    climb.y = 8.0f;
    climb.z = 16.0f;
    climb.reachYards = 18.0f;
    climb.bandYards = 5.0f;
    Seen beyond = climb;
    beyond.z = 30.0f;
    CheckAt1a(JoinsOnApproach(climb, slope) && !JoinsOnApproach(beyond, slope),
              "named: on a slope the band is searched along the approach, not at its nearest point");
    Seen hidden = above;
    hidden.z = 0.0f;
    hidden.inSight = false;
    hidden.endSees = false;
    Seen fromEnd = hidden;
    fromEnd.endSees = true;
    Seen fromBot = hidden;
    fromBot.inSight = true;
    CheckAt1a(!JoinsOnApproach(hidden, flat) && JoinsOnApproach(fromEnd, flat) && JoinsOnApproach(fromBot, flat),
              "named: a creature neither end sees joins no more, one either end sees still joins");
    // A wanderer whose disc reaches the approach while it stands 38 yd off it: at 1 yd/s it cannot come in the 5.7 s
    // the bot needs at 7 yd/s, at 6 yd/s it can, at an unknown pace it is counted
    Seen wanderer = Foe(4);
    wanderer.x = 20.0f;
    wanderer.y = 38.0f;
    wanderer.homeX = 20.0f;
    wanderer.homeY = 25.0f;
    wanderer.wanderYards = 15.0f;
    wanderer.reachYards = 10.0f;
    Approach timed = flat;
    timed.seconds = 40.0f / 7.0f;
    Seen slow = wanderer;
    slow.wanderSpeed = 1.0f;
    Seen quick = wanderer;
    quick.wanderSpeed = 6.0f;
    CheckAt1a(JoinsOnApproach(wanderer, timed) && !JoinsOnApproach(slow, timed) && JoinsOnApproach(quick, timed) &&
                  JoinsOnApproach(slow, flat),
              "named: a wanderer joins by where its pace lets it be when the bot arrives");
    Seen aim = Foe(1);
    aim.x = 40.0f;
    auto joinsVia = [&](float speed)
    {
        Picture picture = Worthy({aim, slow}, 2.5);
        picture.self.speed = speed;
        return JudgeTarget(picture, THE_BOT, 0, UnitList{}).joins.size == 1;
    };
    CheckAt1a(!joinsVia(7.0f) && joinsVia(0.0f), "named: `target` times the approach by the bot's speed");
    // The bot's own place is the approach's first point: a creature reaching only it still joins (the brief's reading)
    Seen behind = Foe(5);
    behind.x = -10.0f;
    behind.reachYards = 8.0f;
    CheckAt1a(JoinsOnApproach(behind, flat), "named: a creature whose reach covers only the bot's place still joins");
}

// A pick's case: a generated fight's picture, 1 to PICK_CANDIDATES candidates of classes 0 to 2
struct PickCase
{
    Picture picture;
    std::vector<PickCandidate> candidates;
};

PickCase RandomPick(Generator& generator, std::uint64_t& guid)
{
    FightCase c = RandomFight(generator, guid);
    c.worth = generator.Range(static_cast<float>(WORTH_FLOOR), static_cast<float>(WORTH_TOP));
    PickCase pick;
    pick.picture = c.Built();
    std::size_t const count = 1 + generator.Next() % PICK_CANDIDATES;
    for (std::size_t k = 0; k < count && pick.picture.count; ++k)
    {
        PickCandidate candidate;
        candidate.slot = static_cast<std::int16_t>(generator.Next() % pick.picture.count);
        candidate.tier = static_cast<std::uint8_t>(generator.Next() % 3);
        candidate.joins = CallOf(pick.picture, candidate.slot);
        pick.candidates.push_back(candidate);
    }
    return pick;
}

// Invariants 5, 6 and 8: the pick, its wait and its liveness
void TestAw53Pick()
{
    constexpr std::uint32_t seed = SEED + 56;
    Generator generator;
    generator.state = seed;
    std::uint64_t guid = 300000;
    int order = 0;
    int best = 0;
    int exactly = 0;
    int waits = 0;
    int clock = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        PickCase const c = RandomPick(generator, guid);
        bool const careful = generator.Next() % 4 == 0;
        // The clear point the caller's search finds, if any, somewhere around the centre
        bool const found = generator.Next() % 4 != 0;
        bool const clear = generator.Next() % 4 != 0;
        float const yards = generator.Range(0.0f, 45.0f);
        auto point = [found, clear, yards](float x, float y, float)
        {
            SafePoint safe;
            safe.found = found;
            safe.clear = found && clear;
            safe.x = x + yards;
            safe.y = y;
            return safe;
        };
        WaitClock before;
        if (generator.Next() % 2)
            before = WaitClock{true, 1000 - static_cast<std::int64_t>(generator.Next() % 60),
                               generator.Range(-50.0f, 50.0f), generator.Range(-50.0f, 50.0f)};
        std::int64_t const now = 1000;
        PickAnswer const answer =
            PickTarget(c.picture, c.candidates.data(), c.candidates.size(), careful, before, now, point);
        std::vector<PickCandidate> shuffled = c.candidates;
        Shuffle(shuffled, generator);
        PickAnswer const other = PickTarget(c.picture, shuffled.data(), shuffled.size(), careful, before, now, point);
        order += answer.act != other.act ||
                 (answer.act == PickAct::Take &&
                  PickSeconds(c.picture, c.candidates[static_cast<std::size_t>(answer.index)].slot,
                              answer.answers[static_cast<std::size_t>(answer.index)], PickCosts{}) !=
                      PickSeconds(c.picture, shuffled[static_cast<std::size_t>(other.index)].slot,
                                  other.answers[static_cast<std::size_t>(other.index)], PickCosts{}));
        // Each candidate on its own
        bool any = false;
        int tier = 256;
        for (PickCandidate const& candidate : c.candidates)
            if (JudgeTarget(c.picture, THE_BOT, candidate.slot, candidate.joins, careful).take)
            {
                any = true;
                tier = std::min(tier, static_cast<int>(candidate.tier));
            }
        exactly += (answer.act == PickAct::Take) != any;
        if (answer.act == PickAct::Take)
        {
            std::size_t const index = static_cast<std::size_t>(answer.index);
            TargetAnswer const& got = answer.answers[index];
            bool ok = got.take && c.candidates[index].tier == tier;
            auto const seconds = [&](std::size_t k)
            { return PickSeconds(c.picture, c.candidates[k].slot, answer.answers[k], PickCosts{}); };
            for (std::size_t k = 0; k < c.candidates.size(); ++k)
                if (c.candidates[k].tier == tier && answer.answers[k].take)
                    ok = ok && seconds(k) >= seconds(index);
            best += !ok;
        }
        // The wait and its clock
        WaitClock const moved = ClockAt(before, c.picture.self.x, c.picture.self.y);
        bool const away =
            before.set && PlanarDistance(before.x, before.y, c.picture.self.x, c.picture.self.y) > WAIT_AWAY_YARDS;
        bool const open = !moved.set || now - moved.since < TARGET_WAIT_SECONDS;
        bool const pointOk = found && clear && yards <= RISE_YARDS;
        bool okWait = (answer.act == PickAct::Wait) == (!any && open && pointOk);
        if (answer.act == PickAct::Wait)
        {
            float const centreX = moved.set ? moved.x : c.picture.self.x;
            float const centreY = moved.set ? moved.y : c.picture.self.y;
            okWait = okWait && PlanarDistance(answer.clock.x, answer.clock.y, answer.x, answer.y) <= RISE_YARDS &&
                     answer.clock.set && answer.clock.x == centreX && answer.clock.y == centreY &&
                     answer.clock.since == (moved.set ? moved.since : now) &&
                     ClockAt(answer.clock, answer.x, answer.y).set;
        }
        waits += !okWait;
        bool okClock = away ? !moved.set : (moved.set == before.set && moved.since == before.since);
        if (answer.act == PickAct::Take)
            okClock = okClock && !answer.clock.set;
        if (answer.act == PickAct::Crowded)
            okClock = okClock && answer.clock.set == moved.set && answer.clock.since == moved.since;
        for (ClockEvent event : {ClockEvent::Take, ClockEvent::FightOpen, ClockEvent::Death, ClockEvent::MapChange})
            okClock = okClock && !ClockAfter(before, event).set;
        clock += !okClock;
    }
    ReportAw53("pick: time and answer independent of the candidates' order", INVARIANT_CASES, order, seed);
    ReportAw53("pick: take names a takeable candidate of the best class holding one, none quicker in it",
               INVARIANT_CASES, best, seed);
    ReportAw53("pick: take exactly when some candidate is takeable", INVARIANT_CASES, exactly, seed);
    ReportAw53("wait: only when none takeable, a clear point within RISE_YARDS, the clock under the bound",
               INVARIANT_CASES, waits, seed);
    ReportAw53("wait: the clock clears at take, open, death, map change, beyond WAIT_AWAY_YARDS, nothing else",
               INVARIANT_CASES, clock, seed);

    // Liveness: a run of picks with nothing takeable, the bot walking to each wait's point: wait under
    // TARGET_WAIT_SECONDS from the first, then crowded on every pick
    int live = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        std::vector<Seen> units;
        int const count = 1 + static_cast<int>(generator.Next() % 4);
        for (int k = 0; k < count; ++k)
        {
            Seen boss = Foe(static_cast<std::uint64_t>(10 + k), static_cast<int>(generator.Next() % 3), 0, Rank::Boss);
            boss.x = generator.Range(-40.0f, 40.0f);
            boss.y = generator.Range(-40.0f, 40.0f);
            units.push_back(boss);
        }
        Picture picture =
            Worthy(units, generator.Range(static_cast<float>(WORTH_FLOOR), static_cast<float>(WORTH_TOP)));
        std::vector<PickCandidate> candidates;
        for (int k = 0; k < count; ++k)
        {
            PickCandidate candidate;
            candidate.slot = static_cast<std::int16_t>(k);
            candidates.push_back(candidate);
        }
        auto point = [&generator](float x, float y, float)
        {
            SafePoint safe;
            safe.found = true;
            safe.clear = true;
            float const angle = generator.Range(0.0f, 6.28f);
            float const yards = generator.Range(0.0f, RISE_YARDS - 0.01f);
            safe.x = x + yards * std::cos(angle);
            safe.y = y + yards * std::sin(angle);
            return safe;
        };
        WaitClock state;
        std::int64_t now = 5000;
        std::int64_t firstWait = -1;
        bool ok = true;
        bool crowded = false;
        for (int step = 0; step < 40; ++step)
        {
            PickAnswer const answer =
                PickTarget(picture, candidates.data(), candidates.size(), false, state, now, point);
            if (answer.act == PickAct::Wait)
            {
                if (firstWait < 0)
                    firstWait = now;
                ok = ok && !crowded && now - firstWait < TARGET_WAIT_SECONDS;
                picture.self.x = answer.x;
                picture.self.y = answer.y;
            }
            else
            {
                ok = ok && answer.act == PickAct::Crowded && firstWait >= 0 && now - firstWait >= TARGET_WAIT_SECONDS;
                crowded = true;
            }
            state = answer.clock;
            now += 1 + static_cast<std::int64_t>(generator.Next() % 5);
        }
        live += !ok || !crowded;
    }
    ReportAw53("liveness: nothing takeable gives wait for at most TARGET_WAIT_SECONDS, then crowded", INVARIANT_CASES,
               live, seed);
}

void ReportAw54d(char const* name, int cases, int counterexamples, std::uint32_t seed)
{
    std::printf("AW54d invariant %s: %d cases, %d counterexamples (seed %u)\n", name, cases, counterexamples, seed);
    Check(cases >= INVARIANT_CASES && counterexamples == 0, name);
}

// A clear point a caller's search finds (or not) somewhere around the centre, for the hold's invariants
struct HoldPoint
{
    bool found = true;
    bool clear = true;
    float yards = 0.0f;
    float angle = 0.0f;
    int* calls = nullptr;

    SafePoint operator()(float x, float y, float) const
    {
        if (calls)
            ++*calls;
        SafePoint safe;
        safe.found = found;
        safe.clear = found && clear;
        safe.x = x + yards * std::cos(angle);
        safe.y = y + yards * std::sin(angle);
        safe.z = 7.0f;
        return safe;
    }
};

HoldPoint RandomHoldPoint(Generator& generator)
{
    HoldPoint point;
    point.found = generator.Next() % 4 != 0;
    point.clear = generator.Next() % 4 != 0;
    point.yards = generator.Range(0.0f, 45.0f);
    point.angle = generator.Range(0.0f, 6.28f);
    return point;
}

WaitClock RandomHoldClock(Generator& generator, std::int64_t now)
{
    if (generator.Next() % 3 == 0)
        return WaitClock{};
    return WaitClock{true, now - static_cast<std::int64_t>(generator.Next() % 60), generator.Range(-60.0f, 60.0f),
                     generator.Range(-60.0f, 60.0f)};
}

// AW54d (AW.42 (b)): the quest executor's hold, invariants 1 to 5 of the design (scratchpad AW54d-design.md section 4)
void TestAw54dHold()
{
    constexpr std::uint32_t seed = SEED + 57;
    Generator generator;
    generator.state = seed;

    // 1. Nothing left: none; the clock as it was when not waiting, cleared when waiting; no search
    int none = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        std::int64_t const now = 1000 + static_cast<std::int64_t>(generator.Next() % 1000);
        WaitClock const clock = RandomHoldClock(generator, now);
        bool const waiting = clock.set && generator.Next() % 2;
        int calls = 0;
        HoldPoint point = RandomHoldPoint(generator);
        point.calls = &calls;
        HoldStep const hold = HoldAnswer(false, waiting, clock, now, generator.Range(-90.0f, 90.0f),
                                         generator.Range(-90.0f, 90.0f), 0.0f, point);
        bool ok = hold.act == HoldAct::None && calls == 0;
        ok = ok && (waiting ? !hold.clock.set
                            : hold.clock.set == clock.set && hold.clock.since == clock.since &&
                                  hold.clock.x == clock.x && hold.clock.y == clock.y);
        none += !ok;
    }
    ReportAw54d("hold: nothing left is none, a running wait ends, else the clock as it was", INVARIANT_CASES, none,
                seed);

    // 2 and 3. Something left: wait at a point within RISE_YARDS of the clock's place (so within WAIT_AWAY_YARDS, and
    // walking there keeps the clock); crowded exactly when the clock (after ClockAt) is at its bound or no clear point
    int point = 0;
    int crowded = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        std::int64_t const now = 1000 + static_cast<std::int64_t>(generator.Next() % 1000);
        WaitClock const clock = RandomHoldClock(generator, now);
        float const selfX = generator.Range(-90.0f, 90.0f);
        float const selfY = generator.Range(-90.0f, 90.0f);
        HoldPoint const search = RandomHoldPoint(generator);
        HoldStep const hold = HoldAnswer(true, generator.Next() % 2, clock, now, selfX, selfY, 0.0f, search);
        WaitStep const tail = WaitAnswer(clock, now, selfX, selfY, 0.0f, search);
        if (hold.act == HoldAct::Wait)
        {
            float const yards = PlanarDistance(hold.clock.x, hold.clock.y, hold.x, hold.y);
            WaitClock const there = ClockAt(hold.clock, hold.x, hold.y);
            point += !(hold.clock.set && yards <= RISE_YARDS && yards <= WAIT_AWAY_YARDS && there.set &&
                       there.since == hold.clock.since && tail.wait && tail.x == hold.x && tail.y == hold.y);
        }
        WaitClock const moved = ClockAt(clock, selfX, selfY);
        bool const bound = moved.set && now - moved.since >= TARGET_WAIT_SECONDS;
        bool const noPoint = !search.found || !search.clear || search.yards > RISE_YARDS;
        bool ok = hold.act != HoldAct::None && (hold.act == HoldAct::Crowded) == (bound || noPoint);
        if (hold.act == HoldAct::Crowded)
            ok = ok && hold.clock.set == moved.set && hold.clock.since == moved.since && !tail.wait;
        crowded += !ok;
    }
    ReportAw54d("hold: a wait's point lies within RISE_YARDS of the clock's place, walking there keeps the clock",
                INVARIANT_CASES, point, seed);
    ReportAw54d("hold: crowded exactly when the clock is at TARGET_WAIT_SECONDS or no clear point is found",
                INVARIANT_CASES, crowded, seed);

    // 4. Liveness: calls with something left, the bot walking to each wait's point or standing anywhere within
    // WAIT_AWAY_YARDS of the wait's place, reach crowded within TARGET_WAIT_SECONDS of the first wait plus one call
    int live = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        WaitClock clock = generator.Next() % 2 ? WaitClock{} : RandomHoldClock(generator, 5000);
        bool waiting = false;
        std::int64_t now = 5000;
        float selfX = generator.Range(-30.0f, 30.0f);
        float selfY = generator.Range(-30.0f, 30.0f);
        std::int64_t since = -1;
        bool ok = true;
        bool reached = false;
        for (int step = 0; step < 80 && !reached; ++step)
        {
            HoldPoint search;
            search.found = generator.Next() % 20 != 0;
            search.yards = generator.Range(0.0f, RISE_YARDS);
            search.angle = generator.Range(0.0f, 6.28f);
            HoldStep const hold = HoldAnswer(true, waiting, clock, now, selfX, selfY, 0.0f, search);
            if (hold.act == HoldAct::Wait)
            {
                if (since < 0)
                    since = hold.clock.since;
                ok = ok && hold.clock.since == since && now - since < TARGET_WAIT_SECONDS;
                if (generator.Next() % 2)
                {
                    selfX = hold.x;
                    selfY = hold.y;
                }
                else
                {
                    float const angle = generator.Range(0.0f, 6.28f);
                    float const yards = generator.Range(0.0f, WAIT_AWAY_YARDS - 0.01f);
                    selfX = hold.clock.x + yards * std::cos(angle);
                    selfY = hold.clock.y + yards * std::sin(angle);
                }
            }
            else
            {
                ok = ok && hold.act == HoldAct::Crowded;
                // A crowded at the bound, or none since the first wait could find no point: the executor ends here
                reached = true;
                if (since >= 0 && now - since >= TARGET_WAIT_SECONDS)
                {
                    HoldStep const again = HoldAnswer(true, false, hold.clock, now + 1, selfX, selfY, 0.0f, search);
                    ok = ok && again.act == HoldAct::Crowded;
                }
            }
            if (since >= 0 && !reached)
                ok = ok && now - since < TARGET_WAIT_SECONDS;
            clock = hold.clock;
            waiting = hold.act == HoldAct::Wait;
            now += static_cast<std::int64_t>(generator.Next() % 6);
        }
        live += !ok || !reached;
    }
    ReportAw54d("liveness: something left reaches crowded within TARGET_WAIT_SECONDS of the first wait plus one call",
                INVARIANT_CASES, live, seed);

    // 5. Not arrived: no hold whatever the stamps; arrived: a leave at or after the look's start, across the ms clock's
    // wrap, and never with a stamp of 0
    int way = 0;
    int latest = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        std::uint32_t const scan = generator.Next() % 3 == 0 ? 0xFFFFFFFFu - generator.Next() % 4000 : generator.Next();
        std::int32_t const offset = static_cast<std::int32_t>(generator.Next() % 8001) - 4000;
        std::uint32_t const leftAt = generator.Next() % 10 == 0 ? 0 : scan + static_cast<std::uint32_t>(offset);
        way += LeftInLatestLook(0, leftAt, scan) || LeftInLatestLook(0, generator.Next(), generator.Next());
        bool const expected = leftAt != 0 && scan != 0 && offset >= 0;
        std::uint32_t const arrived = 1 + generator.Next() % 0xFFFFFFFEu;
        latest += LeftInLatestLook(arrived, leftAt, scan) != expected;
    }
    ReportAw54d("hold: not arrived, never a hold whatever the stamps", INVARIANT_CASES, way, seed);
    ReportAw54d("hold: arrived, a leave at or after the latest look's start, across the ms clock's wrap",
                INVARIANT_CASES, latest, seed);
    CheckAw53(std::strcmp(Word(HoldAct::None), Word(HoldAct::Wait)) != 0 &&
                  !std::strcmp(Word(HoldAct::Wait), Word(PickAct::Wait)) &&
                  !std::strcmp(Word(HoldAct::Crowded), Word(PickAct::Crowded)),
              "hold: its words are the pick's (the rows `decision target wait|crowded`)");
}

// AU2: a wait's clock that ran out is not inherited by another owner (the store's last owner: the grind's pick or
// an order's hold). The store of the sequences below, and one look of an owner on it (`inherit`: the old rule, the
// mutant the check must catch)
struct Au2Store
{
    WaitClock clock;
    bool waiting = false;
    std::uint32_t owner = GRIND_WAIT;
};

// The clock an owner asks on, as Awareness takes it for the grind's pick and for an order's hold
WaitClock ClockOf(Au2Store const& store, std::uint32_t owner, std::int64_t now, bool inherit)
{
    return inherit ? store.clock : ClockForOwner(store.clock, owner, store.owner, now);
}

HoldAct Au2Look(Au2Store& store, std::uint32_t owner, std::int64_t now, float x, float y, HoldPoint const& search,
                bool inherit)
{
    if (owner == GRIND_WAIT)
    {
        WaitStep const step = WaitAnswer(ClockOf(store, GRIND_WAIT, now, inherit), now, x, y, 0.0f, search);
        store.clock = step.clock;
        store.waiting = step.wait;
        store.owner = owner;
        return step.wait ? HoldAct::Wait : HoldAct::Crowded;
    }
    WaitClock const clock = ClockOf(store, owner, now, inherit);
    HoldStep const hold = HoldAnswer(true, store.waiting, clock, now, x, y, 0.0f, search);
    store.clock = hold.clock;
    store.waiting = hold.act == HoldAct::Wait;
    store.owner = owner;
    return hold.act;
}

// Sequences of orders and grind picks at places within WAIT_AWAY_YARDS of each other, every look leaving a creature
// and a clear point always found: the first look of an order whose owner is not the store's last owner is never
// `crowded` (an order is not ended in the tick it began). Returns the counterexamples
int Au2Sequences(Generator& generator, bool inherit, int cases)
{
    int bad = 0;
    for (int i = 0; i < cases; ++i)
    {
        Au2Store store;
        std::int64_t now = 1000;
        float x = generator.Range(-20.0f, 20.0f);
        float y = generator.Range(-20.0f, 20.0f);
        std::uint32_t next = 1;
        for (int order = 0; order < 6; ++order)
        {
            HoldPoint search;
            search.yards = generator.Range(0.0f, RISE_YARDS - 0.01f);
            search.angle = generator.Range(0.0f, 6.28f);
            std::uint32_t const owner = generator.Next() % 4 == 0 ? GRIND_WAIT : next++;
            bool first = owner != store.owner;
            for (int look = 0; look < 40; ++look)
            {
                HoldAct const act = Au2Look(store, owner, now, x, y, search, inherit);
                if (first && act == HoldAct::Crowded)
                    ++bad;
                first = false;
                if (act == HoldAct::Crowded)
                    break;
                now += static_cast<std::int64_t>(generator.Next() % 9);
            }
            now += static_cast<std::int64_t>(generator.Next() % 40);
            x += generator.Range(-12.0f, 12.0f);
            y += generator.Range(-12.0f, 12.0f);
        }
    }
    return bad;
}

void TestAu2RanOut()
{
    constexpr std::uint32_t seed = SEED + 91;
    Generator generator;
    generator.state = seed;
    HoldPoint clear;
    clear.yards = 3.0f;

    // (a) two orders at one place: the first ends `crowded`, the second's first look waits on a clock of its own
    Au2Store store;
    HoldAct const first = Au2Look(store, 11, 1000, 5.0f, 5.0f, clear, false);
    std::int64_t const began = store.clock.since;
    HoldAct const ran = Au2Look(store, 11, 1000 + TARGET_WAIT_SECONDS, 5.0f, 5.0f, clear, false);
    HoldAct const same = Au2Look(store, 11, 1001 + TARGET_WAIT_SECONDS, 5.0f, 5.0f, clear, false);
    HoldAct const second = Au2Look(store, 12, 1002 + TARGET_WAIT_SECONDS, 6.0f, 6.0f, clear, false);
    CheckAw53(first == HoldAct::Wait && began == 1000 && ran == HoldAct::Crowded && same == HoldAct::Crowded &&
                  second == HoldAct::Wait && store.clock.set && store.clock.since == 1002 + TARGET_WAIT_SECONDS,
              "au2: an order after a ran-out wait waits on its own clock (the first's own `crowded` stays)");
    Au2Store old;
    Au2Look(old, 11, 1000, 5.0f, 5.0f, clear, true);
    Au2Look(old, 11, 1000 + TARGET_WAIT_SECONDS, 5.0f, 5.0f, clear, true);
    CheckAw53(Au2Look(old, 12, 1002 + TARGET_WAIT_SECONDS, 6.0f, 6.0f, clear, true) == HoldAct::Crowded,
              "au2: the old rule ends the second order in its first look (the fault)");

    // (b) a wait that still runs is inherited by an order within WAIT_AWAY_YARDS (AW.42 (b)), not from beyond
    Au2Store running;
    Au2Look(running, 21, 2000, 0.0f, 0.0f, clear, false);
    HoldAct const near = Au2Look(running, 22, 2010, 30.0f, 0.0f, clear, false);
    Au2Store away;
    Au2Look(away, 21, 2000, 0.0f, 0.0f, clear, false);
    HoldAct const far = Au2Look(away, 22, 2010, 60.0f, 0.0f, clear, false);
    CheckAw53(near == HoldAct::Wait && running.clock.since == 2000 && far == HoldAct::Wait && away.clock.since == 2010,
              "au2: a running wait is inherited within WAIT_AWAY_YARDS, a new one begins beyond");

    // (c) a grind pick that ran out, then an order: a fresh clock; the grind after the order's own wait is its own
    Au2Store grind;
    Au2Look(grind, GRIND_WAIT, 3000, 1.0f, 1.0f, clear, false);
    HoldAct const out = Au2Look(grind, GRIND_WAIT, 3000 + TARGET_WAIT_SECONDS, 1.0f, 1.0f, clear, false);
    HoldAct const order = Au2Look(grind, 31, 3001 + TARGET_WAIT_SECONDS, 2.0f, 2.0f, clear, false);
    CheckAw53(out == HoldAct::Crowded && order == HoldAct::Wait && grind.clock.since == 3001 + TARGET_WAIT_SECONDS,
              "au2: a grind's ran-out wait is not an order's clock");

    // AX28a: a grind after an order's ran-out wait waits on its own clock
    Au2Store after;
    Au2Look(after, 41, 4000, 1.0f, 1.0f, clear, false);
    HoldAct const ended = Au2Look(after, 41, 4000 + TARGET_WAIT_SECONDS, 1.0f, 1.0f, clear, false);
    Au2Store inherited = after;
    CheckAw53(
        ended == HoldAct::Crowded &&
            Au2Look(after, GRIND_WAIT, 4001 + TARGET_WAIT_SECONDS, 2.0f, 2.0f, clear, false) == HoldAct::Wait &&
            Au2Look(inherited, GRIND_WAIT, 4001 + TARGET_WAIT_SECONDS, 2.0f, 2.0f, clear, true) == HoldAct::Crowded,
        "ax28a: a grind after an order's ran-out wait waits (inheriting that clock is the fault)");

    // (d) generated sequences: no order is ended in the tick it began; the old rule is caught
    int const bad = Au2Sequences(generator, false, INVARIANT_CASES);
    generator.state = seed;
    int const mutant = Au2Sequences(generator, true, INVARIANT_CASES);
    ReportAw54d("au2: no order ends in the tick it began (a ran-out clock is not inherited)", INVARIANT_CASES, bad,
                seed);
    CheckAw53(mutant > 0, "au2: the mutant 'inherit a ran-out clock' is caught by the sequences");
}

// AW54d review: the wait's owner. Random answers by the grind and two orders' holds on a clock that now and then
// begins again, against a model that keeps the answers since the clock or the caller last changed: a row is due
// exactly at a caller's first `wait` and first `crowded` of that stretch (so a hold answering on a clock it did not
// start writes its row), and the grind walks only to a point its own latest answer set
void TestAw54dOwner()
{
    constexpr std::uint32_t seed = SEED + 58;
    Generator generator;
    generator.state = seed;
    std::uint32_t const callers[] = {GRIND_WAIT, HoldOwner(0), HoldOwner(0x80000000u)};
    int owner = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        WaitRows rows;
        bool waiting = false;
        bool ok = HoldOwner(0) != GRIND_WAIT && HoldOwner(0x80000000u) != GRIND_WAIT;
        std::uint32_t lastCaller = GRIND_WAIT;
        bool sawWait = false;
        bool sawCrowded = false;
        int const answers = 1 + static_cast<int>(generator.Next() % 16);
        for (int a = 0; a < answers; ++a)
        {
            bool const newClock = generator.Next() % 4 == 0;
            std::uint32_t const caller = callers[generator.Next() % 3];
            std::uint32_t const act = generator.Next() % 3;  // 0 wait, 1 crowded, 2 none
            if (newClock || caller != lastCaller)
                sawWait = sawCrowded = false;
            bool const expected = act == 0 ? !sawWait : act == 1 ? !sawCrowded : false;
            sawWait = sawWait || act == 0;
            sawCrowded = sawCrowded || act == 1;
            lastCaller = caller;
            RowStep const step = RowAfter(rows, newClock, caller, act == 0, act == 1);
            rows = step.rows;
            waiting = act == 0;
            ok = ok && step.due == expected && rows.owner == caller &&
                 GrindWalks(waiting, rows.owner) == (waiting && caller == GRIND_WAIT);
        }
        owner += !ok;
    }
    ReportAw54d("owner: a row at each caller's first wait and crowded on a clock, the grind walks only to its own wait",
                INVARIANT_CASES, owner, seed);
}

// Mann-Whitney's AUC (ties half): the share of (lost, won) pairs a score orders right, a lost fight scoring higher
double Auc(std::vector<std::pair<double, int>> scored)
{
    std::sort(scored.begin(), scored.end());
    double lost = 0.0;
    for (auto const& entry : scored)
        lost += entry.second;
    double const won = static_cast<double>(scored.size()) - lost;
    double rankSum = 0.0;
    for (std::size_t i = 0; i < scored.size();)
    {
        std::size_t j = i;
        double group = 0.0;
        while (j < scored.size() && scored[j].first == scored[i].first)
            group += scored[j++].second;
        rankSum += (static_cast<double>(i + 1 + j) / 2.0) * group;
        i = j;
    }
    return lost > 0.0 && won > 0.0 ? (rankSum - lost * (lost + 1.0) / 2.0) / (lost * won) : 0.0;
}

// A fight of the staged record as the replay of §3.9 reads it
struct WorthRow
{
    long long bot = 0;
    long long t = 0;
    bool chosen = false;
    bool closed = false;
    bool died = false;
    float hp = 0.0f;
    int groupSize = 0;
    int members = 0;
    int nearby = 0;
    float lowest = 0.0f;
    std::vector<ReplayEnemy> enemies;
    int cls = 0;              // AU3c: the bot's class
    int segment = 0;          // the session's place in the file (a bot below the one before begins the next)
    bool fled = false;        // a flight in the fight (take_s 0 or more)
    float takePct = -1.0f;    // the side's health at the take, -1 not known
    std::uint32_t still = 0;  // what still stood at the take, thousandths
};

// The fixture's rows (aw-fights.tsv, AU3b's aw-fights-fled.tsv: the same columns; a file without the flight columns
// reads no flights). False: not read, or a column the replay reads is missing
bool ReadWorthRows(char const* file, std::vector<WorthRow>& rows)
{
    std::ifstream in(file);
    std::string line;
    if (!in || !std::getline(in, line))
        return false;
    std::vector<std::string> const head = Cells(line, '\t');
    std::array<char const*, 10> const names{"bot",        "t",           "began",  "outcome",   "hp",
                                            "group_size", "scene_group", "nearby", "lowest_hp", "enemy_list"};
    std::array<std::size_t, 10> col{};
    for (std::size_t k = 0; k < names.size(); ++k)
    {
        int const at = ColumnOf(head, names[k]);
        if (at < 0)
            return false;
        col[k] = static_cast<std::size_t>(at);
    }
    int const classAt = ColumnOf(head, "class");
    int const takeAt = ColumnOf(head, "take_s");
    int const takeHpAt = ColumnOf(head, "take_hp");
    int const stillAt = ColumnOf(head, "still_price");
    auto cellOf = [](std::vector<std::string> const& cells, int at, char const* none)
    { return at >= 0 ? cells[static_cast<std::size_t>(at)].c_str() : none; };
    int segment = 0;
    long long last = -1;
    while (std::getline(in, line))
    {
        std::vector<std::string> const cells = Cells(line, '\t');
        if (cells.size() != head.size())
            continue;
        WorthRow row;
        row.bot = std::atoll(cells[col[0]].c_str());
        row.t = std::atoll(cells[col[1]].c_str());
        row.chosen = cells[col[2]].rfind("chosen", 0) == 0;
        row.closed = cells[col[3]] == "alive" || cells[col[3]] == "died";
        row.died = cells[col[3]] == "died";
        row.hp = static_cast<float>(std::atof(cells[col[4]].c_str()));
        row.groupSize = std::atoi(cells[col[5]].c_str());
        row.members = std::atoi(cells[col[6]].c_str());
        row.nearby = std::atoi(cells[col[7]].c_str());
        row.lowest = static_cast<float>(std::atof(cells[col[8]].c_str()));
        row.cls = std::atoi(cellOf(cells, classAt, "0"));
        row.fled = std::atof(cellOf(cells, takeAt, "-1")) >= 0.0;
        row.takePct = static_cast<float>(std::atof(cellOf(cells, takeHpAt, "-1")));
        row.still = static_cast<std::uint32_t>(std::max(0LL, std::atoll(cellOf(cells, stillAt, "-1"))));
        segment += row.bot < last;
        last = row.bot;
        row.segment = segment;
        for (std::string const& cell : Cells(cells[col[9]], ';'))
        {
            std::vector<std::string> const field = Cells(cell, ':');
            if (field.size() != 7)
                continue;
            ReplayEnemy enemy;
            enemy.diff = std::atoi(field[0].c_str());
            enemy.rank = static_cast<Rank>(std::clamp(std::atoi(field[1].c_str()), 0, 3));
            enemy.type = static_cast<UnitType>(std::clamp(std::atoi(field[4].c_str()), 0, 2));
            enemy.target = field[5] == "target";
            enemy.secs = static_cast<float>(std::atof(field[6].c_str()));
            row.enemies.push_back(enemy);
        }
        rows.push_back(row);
    }
    return true;
}

// A row's lesson: its enemies at full health as F, creatures only, nobody beside (the staged record's: no member in
// the scene and no group; `sceneOnly`, as FightBeside reads it since WS.61: no member in the scene); AU3c: its
// flight's take and T
FightLesson ReplayLesson(WorthRow const& row, bool sceneOnly = false)
{
    FightLesson fight;
    fight.creaturesOnly = !row.enemies.empty();
    for (ReplayEnemy const& enemy : row.enemies)
    {
        fight.creaturesOnly = fight.creaturesOnly && enemy.type == UnitType::Creature;
        fight.strength += Strength(STRENGTH.rank[static_cast<std::size_t>(enemy.rank)], enemy.diff, 100.0f);
    }
    fight.closed = row.closed;
    fight.died = row.died;
    fight.fled = row.fled;
    fight.startPct = row.hp;
    fight.lowestPct = row.lowest;
    fight.takePct = row.takePct;
    fight.still = row.still;
    fight.beside = row.members > 0 || (!sceneOnly && row.groupSize > 1);
    fight.enemies = static_cast<std::uint8_t>(std::min<std::size_t>(255, row.enemies.size()));
    return fight;
}

double MedianOf(std::vector<double> values)
{
    if (values.empty())
        return 0.0;
    std::nth_element(values.begin(), values.begin() + values.size() / 2, values.end());
    return values[values.size() / 2];
}

// The replay of §3.9 (worth.py's row "learned, health less a third"): each bot's fights of the staged record in time
// order, its worth from the fights it learns from (the header's Learned) read before each fight it is judged on
// (chosen, closed alive or died, creatures only); whole and at the pull, ours the bot at its health less RESERVE plus
// the scene's members at otherPlayer
void TestAw53Replay(char const* file, char const* fledFile)
{
    std::vector<WorthRow> rows;
    if (!ReadWorthRows(file, rows))
    {
        Check(false, "AW53 replay: tests/data/aw-fights.tsv is read, with the columns the replay reads");
        return;
    }
    std::stable_sort(rows.begin(), rows.end(),
                     [](WorthRow const& a, WorthRow const& b) { return a.bot != b.bot ? a.bot < b.bot : a.t < b.t; });
    auto weigh = [](ReplayEnemy const& enemy)
    { return Strength(STRENGTH.rank[static_cast<std::size_t>(enemy.rank)], enemy.diff, 100.0f); };
    // [whole, pull][lost left, won refused]
    int counts[2][2] = {};
    int lostFights = 0;
    int wonFights = 0;
    std::vector<std::pair<double, int>> scores[2];
    Worth worth;
    long long bot = -1;
    for (WorthRow const& row : rows)
    {
        if (row.bot != bot)
        {
            worth = Worth{};
            bot = row.bot;
        }
        FightLesson const fight = ReplayLesson(row);
        bool const creatures = fight.creaturesOnly;
        std::uint32_t const whole = fight.strength;
        if (row.chosen && row.closed && creatures)
        {
            // The pull: the enemies in by 3.5 s and the target as often as 1 + nearby exceeds them; the target is the
            // first `target` of the whole list, else the first
            std::uint32_t pull = 0;
            int early = 0;
            for (ReplayEnemy const& enemy : row.enemies)
                if (enemy.secs <= PULL_SECONDS)
                {
                    pull += weigh(enemy);
                    ++early;
                }
            ReplayEnemy target = row.enemies[0];
            for (ReplayEnemy const& enemy : row.enemies)
                if (enemy.target)
                {
                    target = enemy;
                    break;
                }
            pull += static_cast<std::uint32_t>(std::max(0, 1 + row.nearby - early)) * weigh(target);
            double const w = WorthOf(worth);
            std::uint32_t const ours =
                StrengthKept(w, 0, row.hp, RESERVE) +
                static_cast<std::uint32_t>(row.members) * Strength(STRENGTH.otherPlayer, 0, 100.0f);
            std::uint32_t const sums[2] = {whole, pull};
            double const own = w * std::sqrt(std::max(0.01, row.hp / 100.0));
            for (int form = 0; form < 2; ++form)
            {
                if (ours < sums[form])
                    ++counts[form][row.died ? 0 : 1];
                scores[form].emplace_back(sums[form] / 1000.0 / own, row.died ? 1 : 0);
            }
            ++(row.died ? lostFights : wonFights);
        }
        worth = Learned(worth, fight);
    }
    double const aucWhole = Auc(scores[0]);
    double const aucPull = Auc(scores[1]);
    std::printf(
        "AW53 replay: %d lost, %d won; whole fight %d lost left, %d won refused; at the pull %d, %d; AUC "
        "%.3f, %.3f (worth.py: 247, 10452; 229, 895; 189, 1132; 0.967, 0.916)\n",
        lostFights, wonFights, counts[0][0], counts[0][1], counts[1][0], counts[1][1], aucWhole, aucPull);
    constexpr int FEW = 5;
    CheckAw53(lostFights == 247 && wonFights == 10452 && std::abs(counts[0][0] - 229) <= FEW &&
                  std::abs(counts[0][1] - 895) <= FEW && std::abs(counts[1][0] - 189) <= FEW &&
                  std::abs(counts[1][1] - 1132) <= FEW && std::fabs(aucWhole - 0.967) < 0.002 &&
                  std::fabs(aucPull - 0.916) < 0.002,
              "replay: the staged record's counts equal worth.py's row learned, health less a third within a few "
              "fights");

    // AU3c over the recorded fights, each session's bots in time order: I6, the won fights learn and are timed as
    // before (each won fight from the won-only sums, the new rule against the old: equal, so is the sequence); I1 on
    // the recorded losses; the median worth by class before (the old rule) and after, over every fight as the rows
    // record it, nobody beside as FightBeside reads it (a member in the scene). The fled file holds only a bot's fled
    // fights: its sequence from the login is a floor, and the step of one flight from its class's staged median state
    // is what it teaches an ordinary bot
    std::vector<WorthRow> fled;
    if (!ReadWorthRows(fledFile, fled))
    {
        Check(false, "AU3c replay: tests/data/aw-fights-fled.tsv is read");
        return;
    }
    struct Tally
    {
        std::vector<double> before;
        std::vector<double> after;
        std::vector<double> spent;
        std::vector<double> step;
        int lost = 0;
        int cheap = 0;
        int noTake = 0;
    };
    int differ = 0;
    int raised = 0;
    auto replay = [&differ, &raised](std::vector<WorthRow> sorted, std::map<int, Tally>& byClass)
    {
        std::stable_sort(sorted.begin(), sorted.end(), [](WorthRow const& a, WorthRow const& b)
                         { return std::tie(a.segment, a.bot, a.t) < std::tie(b.segment, b.bot, b.t); });
        Worth now;
        Worth old;
        Worth wins;
        std::pair<int, long long> who{-1, -1};
        for (WorthRow const& row : sorted)
        {
            if (std::make_pair(row.segment, row.bot) != who)
            {
                now = old = wins = Worth{};
                who = {row.segment, row.bot};
            }
            FightLesson const fight = ReplayLesson(row, true);
            if (fight.closed && !Lost(fight))
            {
                Worth const learned = Learned(wins, fight);
                differ += !SameWorth(learned, OldLearned(wins, fight)) || TimesFight(fight) != OldTimesFight(fight);
                wins = learned;
            }
            for (int key : {row.cls, 0})
            {
                Tally& tally = byClass[key];
                if (Lost(fight))
                {
                    tally.lost += LearnsFrom(fight);
                    tally.noTake += fight.fled && fight.takePct < 0.0f;
                    tally.cheap += LossCost(fight) >= 0.0 && LossCost(fight) < LOSS_COST_MIN;
                }
            }
            if (Lost(fight))
                raised += WorthOf(Learned(now, fight)) > WorthOf(now) + 1e-12;
            now = Learned(now, fight);
            old = OldLearned(old, fight);
            for (int key : {row.cls, 0})
            {
                byClass[key].before.push_back(WorthOf(old));
                byClass[key].after.push_back(WorthOf(now));
                byClass[key].spent.push_back(now.spent);
            }
        }
    };
    std::map<int, Tally> staged;
    std::map<int, Tally> flights;
    replay(rows, staged);
    replay(fled, flights);
    for (WorthRow const& row : fled)
    {
        FightLesson const fight = ReplayLesson(row, true);
        for (int key : {row.cls, 0})
        {
            auto const at = staged.find(key);
            if (at == staged.end())
                continue;
            double const w = MedianOf(at->second.after);
            Worth typical;
            typical.spent = MedianOf(at->second.spent);
            typical.beaten = w * w * typical.spent;
            if (LearnsFrom(fight))
                flights[key].step.push_back(WorthOf(Learned(typical, fight)));
        }
    }
    for (auto const& [key, tally] : staged)
    {
        Tally const& f = flights[key];
        std::printf(
            "AU3c replay class %d: staged %zu fights, worth median %.2f before, %.2f after (lost taught %d); "
            "fled %zu fights (taught %d, under C_MIN %d, no take %d), from the login %.2f; one flight from "
            "the staged median %.2f: %.2f (the taught ones)\n",
            key, tally.after.size(), MedianOf(tally.before), MedianOf(tally.after), tally.lost, f.after.size(), f.lost,
            f.cheap, f.noTake, MedianOf(f.after), MedianOf(tally.after), MedianOf(f.step));
    }
    CheckAw53(differ == 0,
              "AU3c I6: over the recorded won fights the worth's sums and fight time equal the old rule's");
    CheckAw53(raised == 0, "AU3c I1 on the recorded losses: none raised the worth");
}

// AW36b, known danger (DangerRules.h; INTERFACE.md §4.2, §4.3 and the invariants G1 to G10, H1 to H3 of §4.6)

// A creature that counts for a place
struct Member
{
    Rank rank = Rank::Normal;
    std::uint8_t level = 1;
    bool guard = false;
};

// The facts built of a set, as the hub's build makes them (tools/awareness/lib/danger.js, factsOf)
DangerRules::CellFacts FactsOf(std::vector<Member> const& set)
{
    DangerRules::CellFacts facts;
    for (Member const& member : set)
    {
        std::size_t const r = static_cast<std::size_t>(member.rank);
        facts.level[r] = std::max(facts.level[r], member.level);
        facts.count[r] = static_cast<std::uint8_t>(std::min(255, facts.count[r] + 1));
        facts.guards = facts.guards || member.guard;
    }
    return facts;
}

bool SameFacts(DangerRules::CellFacts const& a, DangerRules::CellFacts const& b)
{
    return a.level == b.level && a.count == b.count && a.guards == b.guards;
}

// The facts without the rank Rare: what the store hands out of a row's facts (§4.2, No rare)
DangerRules::CellFacts NoRare(DangerRules::CellFacts facts)
{
    std::size_t const rare = static_cast<std::size_t>(Rank::Rare);
    facts.level[rare] = 0;
    facts.count[rare] = 0;
    return facts;
}

int DangerOf(DangerRules::Ground ground) { return static_cast<int>(ground); }

// A creature's highest level in the world data
constexpr int TOP_LEVEL = 83;

std::vector<Member> GenSet(Generator& g, bool guards, std::size_t least = 0)
{
    static constexpr std::array<Rank, 7> RANKS{Rank::Normal, Rank::Normal, Rank::Normal, Rank::Elite,
                                               Rank::Elite,  Rank::Rare,   Rank::Boss};
    std::vector<Member> set(least + g.Next() % 7);
    for (Member& member : set)
    {
        member.rank = RANKS[g.Next() % RANKS.size()];
        member.level = static_cast<std::uint8_t>(1 + g.Next() % TOP_LEVEL);
        member.guard = guards && g.Next() % 20 == 0;
    }
    return set;
}

DangerRules::Condition GenCondition(Generator& g)
{
    DangerRules::Condition condition;
    condition.healthPct = static_cast<std::uint8_t>(1 + g.Next() % 100);
    condition.sick = g.Next() % 5 == 0;
    return condition;
}

// The engine's aggro reach of a creature against a player (Creature::GetAggroRange, without auras and rates)
float EngineReach(float detection, int botLevel, int creatureLevel)
{
    int const diff = std::max(-25, botLevel - creatureLevel);
    return std::clamp(detection - static_cast<float>(diff), 5.0f, 45.0f);
}

// The first failing case of an invariant is printed once, with the seed of its generator
void Count(int& failures, char const* what, std::uint32_t seed, int index)
{
    if (!failures++)
        std::printf("  %s: first failing case %d (seed %u)\n", what, index, seed);
}

// §4.2's rule at the numbers of today's table STRENGTH, the gate's Hillsbrad lines and the thresholds' values
void TestGroundFixed()
{
    using DangerRules::Ground;
    using DangerRules::HEALTHY;
    using DangerRules::JudgeGround;
    using DangerRules::SICK;
    auto const one = [](Rank rank, int level)
    { return FactsOf({Member{rank, static_cast<std::uint8_t>(level), false}}); };
    DangerRules::Condition const half{50, false};
    DangerRules::Condition const quarter{25, false};
    Check(
        JudgeGround(one(Rank::Normal, 26), 20, HEALTHY) == Ground::Deadly &&
            JudgeGround(one(Rank::Normal, 26), 21, HEALTHY) == Ground::Passable,
        "ground: an ordinary creature outweighs a healthy bot from 6 levels above (Hillsbrad's footman, Horde 20/21)");
    Check(JudgeGround(one(Rank::Elite, 22), 20, HEALTHY) == Ground::Deadly &&
              JudgeGround(one(Rank::Elite, 21), 20, HEALTHY) == Ground::Passable &&
              JudgeGround(one(Rank::Rare, 22), 20, HEALTHY) == Ground::Deadly &&
              JudgeGround(one(Rank::Rare, 21), 20, HEALTHY) == Ground::Passable,
          "ground: an elite or a rare outweighs a healthy bot from 2 levels above");
    Check(JudgeGround(one(Rank::Boss, 29), 40, HEALTHY) == Ground::Deadly &&
              JudgeGround(one(Rank::Boss, 28), 40, HEALTHY) == Ground::Passable,
          "ground: a boss outweighs a healthy bot down to 11 levels below it");
    Check(JudgeGround(one(Rank::Normal, 24), 20, half) == Ground::Deadly &&
              JudgeGround(one(Rank::Normal, 23), 20, half) == Ground::Passable &&
              JudgeGround(one(Rank::Elite, 20), 20, half) == Ground::Deadly &&
              JudgeGround(one(Rank::Elite, 19), 20, half) == Ground::Passable &&
              JudgeGround(one(Rank::Boss, 27), 40, half) == Ground::Deadly &&
              JudgeGround(one(Rank::Boss, 26), 40, half) == Ground::Passable,
          "ground: at half health from 4 levels above, an elite from its own level, a boss from 13 below");
    Check(JudgeGround(one(Rank::Normal, 26), 40, SICK) == Ground::Deadly &&
              JudgeGround(one(Rank::Normal, 25), 40, SICK) == Ground::Quiet,
          "ground: a sick bot finds every ground deadly down to 14 levels below it, 15 below is quiet");
    Check(AwarenessRules::Strength(STRENGTH.rank[static_cast<std::size_t>(Rank::Boss)], -15, 100.0f) >
                  AwarenessRules::Strength(STRENGTH.otherPlayer, 0, 25.0f) &&
              JudgeGround(one(Rank::Boss, 25), 40, quarter) == Ground::Quiet,
          "ground: the quiet line comes first, a boss 15 below outweighs a bot at a quarter and its ground is quiet");
    Check(JudgeGround(FactsOf({Member{Rank::Normal, 1, true}}), 80, HEALTHY) == Ground::Deadly &&
              JudgeGround(DangerRules::CellFacts{}, 1, SICK) == Ground::Quiet,
          "ground: a guard of level 1 is deadly for a bot of 80, nothing is quiet for a sick bot of 1");
    Check(DangerRules::TakenUpTo(0) == 5 && DangerRules::TakenUpTo(1) == 1 && DangerRules::TakenUpTo(2) == 1 &&
              DangerRules::TakenUpTo(3) == -12,
          "ground: a healthy bot takes an ordinary creature up to 5 levels above, an elite or rare 1, a boss -12");
    Check(DangerRules::DeadlyBelow(one(Rank::Normal, 26)) == 21 &&
              DangerRules::PassableBelow(one(Rank::Normal, 26)) == 41 &&
              DangerRules::DeadlyBelow(one(Rank::Boss, 29)) == 41 &&
              DangerRules::PassableBelow(one(Rank::Boss, 29)) == 44,
          "ground: the thresholds of an ordinary creature of 26 (21, 41) and a boss of 29 (41, 44)");
    Check(DangerRules::DeadlyBelow(FactsOf({Member{Rank::Normal, 1, true}})) == 255 &&
              DangerRules::PassableBelow(FactsOf({Member{Rank::Normal, 1, true}})) == 255 &&
              DangerRules::DeadlyBelow(DangerRules::CellFacts{}) == 0 &&
              DangerRules::PassableBelow(DangerRules::CellFacts{}) == 0,
          "ground: the thresholds are 255 with guards and 0 where nothing counts");
    DangerRules::CellFacts many;
    many.level[0] = 10;
    many.count[0] = 200;
    DangerRules::CellFacts more = many;
    more.count[0] = 100;
    more.level[0] = 12;
    DangerRules::CellFacts const merged = DangerRules::Merge(many, more);
    Check(merged.count[0] == 255 && merged.level[0] == 12 && !merged.guards,
          "ground: a merge takes the higher level and adds the counts, capped at 255");
}

// G1 to G8, G10 and H3 over generated sets of creatures, bots and conditions
void TestGroundGenerated()
{
    using DangerRules::Ground;
    using DangerRules::JudgeGround;
    Generator g;
    g.state = SEED + 36;
    std::uint32_t const seed = g.state;
    constexpr int CASES = 3000;
    std::printf("AW36b ground: %d generated sets, seed %u\n", CASES, seed);
    int g1 = 0, g2 = 0, g3 = 0, g4 = 0, g5 = 0, g6 = 0, g7 = 0, g8 = 0, g10 = 0, h3 = 0, q2 = 0;
    for (int i = 0; i < CASES; ++i)
    {
        // G1: total over raw facts the build never writes (a count at level 0, levels to 255, health above 100)
        DangerRules::CellFacts raw;
        for (std::size_t r = 0; r < DangerRules::RANK_COUNT; ++r)
        {
            raw.level[r] = static_cast<std::uint8_t>(g.Next() % 256);
            raw.count[r] = static_cast<std::uint8_t>(g.Next() % 3 ? g.Next() % 256 : 0);
        }
        raw.guards = g.Next() % 10 == 0;
        DangerRules::Condition const rawCondition{static_cast<std::uint8_t>(g.Next() % 256), g.Next() % 2 == 0};
        for (int level = 0; level <= 255; ++level)
        {
            Ground const a = JudgeGround(raw, static_cast<std::uint8_t>(level), rawCondition);
            Ground const b = JudgeGround(raw, static_cast<std::uint8_t>(level), rawCondition);
            if (DangerOf(a) > DangerOf(Ground::Deadly) || a != b)
                Count(g1, "G1 total", seed, i);
            // Q2 (AW38c): quiet for the sick bot exactly when quiet for the healthy one, over every fact and level
            for (DangerRules::CellFacts const& facts : {raw, DangerRules::CellFacts{}})
                if ((JudgeGround(facts, static_cast<std::uint8_t>(level), DangerRules::SICK) == Ground::Quiet) !=
                    (JudgeGround(facts, static_cast<std::uint8_t>(level), DangerRules::HEALTHY) == Ground::Quiet))
                    Count(q2, "Q2 quiet sick and healthy", seed, i);
        }

        std::vector<Member> const set = GenSet(g, i % 2 == 0);
        DangerRules::CellFacts const facts = FactsOf(set);
        DangerRules::Condition const condition = GenCondition(g);
        DangerRules::Condition const notSick{condition.healthPct, false};
        DangerRules::Condition const sick{condition.healthPct, true};
        std::uint8_t const lower = static_cast<std::uint8_t>(1 + g.Next() % condition.healthPct);
        std::vector<Member> const other = GenSet(g, i % 3 == 0);
        DangerRules::CellFacts const otherFacts = FactsOf(other);
        DangerRules::CellFacts const merged = DangerRules::Merge(facts, otherFacts);
        std::vector<Member> both = set;
        both.insert(both.end(), other.begin(), other.end());
        if (!SameFacts(merged, DangerRules::Merge(otherFacts, facts)) || !SameFacts(merged, FactsOf(both)))
            Count(h3, "H3 merge", seed, i);

        // G5: the order of the set does not matter, a member twice changes only its count
        std::vector<Member> shuffled = set;
        for (std::size_t k = shuffled.size(); k > 1; --k)
            std::swap(shuffled[k - 1], shuffled[g.Next() % k]);
        if (!SameFacts(FactsOf(shuffled), facts))
            Count(g5, "G5 order", seed, i);
        if (!set.empty())
        {
            Member const twice = set[g.Next() % set.size()];
            std::vector<Member> doubled = set;
            doubled.push_back(twice);
            DangerRules::CellFacts expected = facts;
            std::size_t const r = static_cast<std::size_t>(twice.rank);
            expected.count[r] = static_cast<std::uint8_t>(std::min(255, expected.count[r] + 1));
            if (!SameFacts(FactsOf(doubled), expected))
                Count(g5, "G5 order", seed, i);
        }

        // G6: one more creature, a higher level or a higher rank of one
        std::vector<DangerRules::CellFacts> worse;
        std::vector<Member> added = set;
        added.push_back(GenSet(g, i % 2 == 0, 1).front());
        worse.push_back(FactsOf(added));
        if (!set.empty())
        {
            std::size_t const k = g.Next() % set.size();
            std::vector<Member> raised = set;
            raised[k].level = static_cast<std::uint8_t>(std::min(255, raised[k].level + 1 + int(g.Next() % 10)));
            worse.push_back(FactsOf(raised));
            std::vector<Member> ranked = set;
            ranked[k].rank = ranked[k].rank == Rank::Normal ? (g.Next() % 2 ? Rank::Elite : Rank::Rare) : Rank::Boss;
            worse.push_back(FactsOf(ranked));
        }

        bool const guarded = facts.guards;
        for (int level = 1; level <= 80; ++level)
        {
            std::uint8_t const bot = static_cast<std::uint8_t>(level);
            Ground const here = JudgeGround(facts, bot, condition);
            Ground const healthy = JudgeGround(facts, bot, DangerRules::HEALTHY);
            // G2
            if (DangerOf(JudgeGround(facts, static_cast<std::uint8_t>(level + 1), condition)) > DangerOf(here))
                Count(g2, "G2 a higher level", seed, i);
            // G3
            if (guarded && (here != Ground::Deadly || healthy != Ground::Deadly ||
                            JudgeGround(facts, bot, DangerRules::SICK) != Ground::Deadly))
                Count(g3, "G3 guards", seed, i);
            // G6
            for (DangerRules::CellFacts const& w : worse)
                if (DangerOf(JudgeGround(w, bot, condition)) < DangerOf(here))
                    Count(g6, "G6 more creatures", seed, i);
            // G7: less health, the sick bot, quiet in every condition
            Ground const sickHere = JudgeGround(facts, bot, sick);
            Ground const notSickHere = JudgeGround(facts, bot, notSick);
            if ((JudgeGround(facts, bot, DangerRules::SICK) == Ground::Quiet) != (healthy == Ground::Quiet))
                Count(q2, "Q2 quiet sick and healthy", seed, i);
            if (DangerOf(JudgeGround(facts, bot, DangerRules::Condition{lower, condition.sick})) < DangerOf(here) ||
                sickHere == Ground::Passable || (sickHere == Ground::Quiet) != (notSickHere == Ground::Quiet) ||
                (healthy == Ground::Quiet) != (notSickHere == Ground::Quiet))
                Count(g7, "G7 less health", seed, i);
            // H3: a merge is never less dangerous than either
            if (DangerOf(JudgeGround(merged, bot, condition)) <
                std::max(DangerOf(here), DangerOf(JudgeGround(otherFacts, bot, condition))))
                Count(h3, "H3 merge", seed, i);
            // G10
            if ((healthy == Ground::Deadly) != (level < DangerRules::DeadlyBelow(facts)) ||
                (healthy == Ground::Quiet) != (level >= DangerRules::PassableBelow(facts)))
                Count(g10, "G10 thresholds", seed, i);
            if (guarded)
                continue;
            // G8: quiet exactly when every creature is 15 or more below, and then each reaches 5 yd
            bool everyBelow = true;
            for (Member const& member : set)
                everyBelow = everyBelow && member.level + DangerRules::QUIET_LEVELS_BELOW <= level;
            if ((healthy == Ground::Quiet) != everyBelow)
                Count(g8, "G8 the quiet line", seed, i);
            if (everyBelow)
                for (Member const& member : set)
                    if (EngineReach(20.0f, level, member.level) != 5.0f)
                        Count(g8, "G8 the quiet line", seed, i);
            // G4: deadly for a bot that is not sick exactly when not quiet and its picture with the strongest member
            // alone against it is outweighed
            bool outweighed = false;
            if (!set.empty())
            {
                Member strongest = set.front();
                for (Member const& member : set)
                    if (CreatureStrength(member.rank, member.level - level) >
                        CreatureStrength(strongest.rank, strongest.level - level))
                        strongest = member;
                Picture const picture = Linked({Foe(101, strongest.level - level, BOT, strongest.rank)},
                                               static_cast<float>(condition.healthPct));
                outweighed = !JudgeSides(picture, THE_BOT).holds;
            }
            if ((notSickHere == Ground::Deadly) != (!everyBelow && outweighed))
                Count(g4, "G4 the picture's line", seed, i);
        }
    }
    Check(!g1, "G1: JudgeGround is total and answers alike for the same inputs");
    Check(!g2, "G2: a higher bot level never makes ground more dangerous");
    Check(!g3, "G3: guards are deadly at every level and in every condition");
    Check(!g4, "G4: deadly for a bot not sick exactly when not quiet and JudgeSides says outweighed");
    Check(!g5, "G5: the facts of a set do not depend on its order, a member twice changes only its count");
    Check(!g6, "G6: one more creature, a higher level or rank never makes ground less dangerous");
    Check(!g7, "G7: less health never less dangerous, sick is quiet or deadly, quiet in every condition");
    Check(!g8, "G8: quiet exactly when every creature is 15 or more below, and then each reaches 5 yd");
    Check(!g10, "G10: deadly exactly below DeadlyBelow, quiet exactly from PassableBelow, levels 1 to 80");
    Check(!h3, "H3: a merge does not depend on its order and is never less dangerous than either");
    Check(!q2, "Q2: JudgeGround answers Quiet with SICK exactly when it does with HEALTHY, for all facts and levels");
}

// A generated cell and side of the table: layers in order of height, more than the reach apart (H2 by construction)
struct GenLayer
{
    std::int16_t zLo = 0;
    std::int16_t zHi = 0;
    std::vector<Member> members;
};

struct GenCell
{
    std::uint16_t map = 0;
    std::int16_t cx = 0;
    std::int16_t cy = 0;
    std::uint8_t side = 0;
    std::vector<GenLayer> layers;
};

std::vector<DangerRules::Row> RowsOf(std::vector<GenCell> const& cells)
{
    std::vector<DangerRules::Row> rows;
    for (GenCell const& cell : cells)
        for (std::size_t i = 0; i < cell.layers.size(); ++i)
        {
            DangerRules::Row row;
            row.map = cell.map;
            row.cx = cell.cx;
            row.cy = cell.cy;
            row.side = cell.side;
            row.layer = static_cast<std::uint8_t>(i);
            row.value.zLo = cell.layers[i].zLo;
            row.value.zHi = cell.layers[i].zHi;
            row.value.facts = FactsOf(cell.layers[i].members);
            rows.push_back(row);
        }
    return rows;
}

DangerRules::BuildRow GoodBuild(std::size_t rows)
{
    DangerRules::BuildRow build;
    build.build = "selftest";
    build.cellYards = DangerRules::CELL_YARDS;
    build.heightReachYards = DangerRules::HEIGHT_REACH_YARDS;
    build.rowCount = static_cast<std::uint32_t>(rows);
    build.maxLayers = 4;
    return build;
}

// H1, H2 and the load: generated tables assembled, read at heights in, between and beyond their layers, and the
// tables the load refuses
void TestGroundLayers()
{
    Generator g;
    g.state = SEED + 3602;
    std::uint32_t const seed = g.state;
    constexpr std::array<std::uint16_t, 4> MAPS{0, 1, 530, 571};
    std::vector<GenCell> cells;
    std::vector<std::uint64_t> taken;
    for (int k = 0; k < 400; ++k)
    {
        GenCell cell;
        cell.map = MAPS[g.Next() % MAPS.size()];
        cell.cx = static_cast<std::int16_t>(static_cast<int>(g.Next() % 9) - 4);
        cell.cy = static_cast<std::int16_t>(static_cast<int>(g.Next() % 9) - 4);
        cell.side = static_cast<std::uint8_t>(g.Next() % 2);
        std::uint64_t const key = DangerRules::CellKey(DangerRules::MapIndex(cell.map), cell.cx, cell.cy, cell.side);
        if (std::find(taken.begin(), taken.end(), key) != taken.end())
            continue;
        taken.push_back(key);
        static constexpr std::array<int, 5> SPANS{0, 0, 3, 20, 60};
        static constexpr std::array<int, 7> GAPS{1, 1, 2, 10, 26, 27, 60};
        int z = static_cast<int>(g.Next() % 901) - 300;
        std::size_t const count = 1 + g.Next() % 4;
        for (std::size_t i = 0; i < count; ++i)
        {
            GenLayer layer;
            layer.zLo = static_cast<std::int16_t>(z);
            layer.zHi = static_cast<std::int16_t>(z + SPANS[g.Next() % SPANS.size()]);
            layer.members = GenSet(g, true, 1);
            z = layer.zHi + DangerRules::HEIGHT_REACH_YARDS + GAPS[g.Next() % GAPS.size()];
            cell.layers.push_back(layer);
        }
        cells.push_back(cell);
    }
    std::vector<DangerRules::Row> rows = RowsOf(cells);
    for (std::size_t k = rows.size(); k > 1; --k)
        std::swap(rows[k - 1], rows[g.Next() % k]);
    std::printf("AW36b layers: %zu generated cells, %zu rows, seed %u\n", cells.size(), rows.size(), seed);
    DangerRules::Known known;
    std::string const refusal = DangerRules::Assemble({GoodBuild(rows.size())}, rows, known);
    Check(refusal.empty() && known.keys.size() == cells.size() && known.layers.size() == rows.size(),
          "load: a generated table in any row order is taken, every cell and side once");
    if (!refusal.empty())
        std::printf("  refused: %s\n", refusal.c_str());

    int h1 = 0, h2 = 0, place = 0;
    int heights = 0;
    for (std::size_t c = 0; c < cells.size(); ++c)
    {
        GenCell const& cell = cells[c];
        std::vector<float> zs;
        for (std::size_t i = 0; i < cell.layers.size(); ++i)
        {
            float const lo = cell.layers[i].zLo;
            float const hi = cell.layers[i].zHi;
            float const reach = static_cast<float>(DangerRules::HEIGHT_REACH_YARDS);
            for (float z : {lo, hi, (lo + hi) / 2.0f, lo - reach, lo - reach - 0.5f, hi + reach, hi + reach + 0.5f})
                zs.push_back(z);
            if (i > 0)
                zs.push_back((cell.layers[i - 1].zHi + lo) / 2.0f);
            zs.push_back(g.Range(lo - 100.0f, hi + 100.0f));
        }
        zs.push_back(cell.layers.front().zLo - 200.0f);
        zs.push_back(cell.layers.back().zHi + 200.0f);
        for (float const z : zs)
        {
            ++heights;
            std::vector<Member> reached;
            std::uint8_t reachedLayers = 0;
            for (GenLayer const& layer : cell.layers)
                if (layer.zLo - DangerRules::HEIGHT_REACH_YARDS <= z &&
                    z <= layer.zHi + DangerRules::HEIGHT_REACH_YARDS)
                {
                    reached.insert(reached.end(), layer.members.begin(), layer.members.end());
                    ++reachedLayers;
                }
            float const x = (cell.cx + g.Range(0.0f, 0.999f)) * DangerRules::CELL_YARDS;
            float const y = (cell.cy + g.Range(0.0f, 0.999f)) * DangerRules::CELL_YARDS;
            DangerRules::PlaceReading const read = DangerRules::ReadPlace(&known, cell.map, x, y, z, cell.side);
            if (!read.cell || read.cx != cell.cx || read.cy != cell.cy || read.layerCount != cell.layers.size() ||
                !SameFacts(read.read.facts, NoRare(FactsOf(reached))) || read.read.readCount != reachedLayers)
                Count(h1, "H1 height", seed, static_cast<int>(c));
            if (read.read.readCount > 2)
                Count(h2, "H2 two layers at most", seed, static_cast<int>(c));
        }
        // Another map, the neutral side and a cell without rows know nothing
        float const x = (cell.cx + 0.5f) * DangerRules::CELL_YARDS;
        float const y = (cell.cy + 0.5f) * DangerRules::CELL_YARDS;
        float const z = cell.layers.front().zLo;
        if (DangerRules::ReadPlace(&known, 13, x, y, z, cell.side).layerCount ||
            DangerRules::ReadPlace(&known, cell.map, x, y, z, 2).layerCount ||
            DangerRules::ReadPlace(&known, cell.map, x + 300.0f, y, z, cell.side).layerCount ||
            DangerRules::ReadPlace(nullptr, cell.map, x, y, z, cell.side).layerCount)
            Count(place, "place: no rows", seed, static_cast<int>(c));
    }
    std::printf("AW36b layers: %d heights read\n", heights);
    Check(!h1, "H1: the facts read at a height are those of the layers within reach of it (no rare), and of no other");
    Check(!h2, "H2: a height of a valid table reads two layers at most");
    Check(!place, "ground: another map, the neutral side, a cell without rows and no store read nothing");
    int cx = 0, cy = 0;
    Check(DangerRules::CellOf(-0.01f, 24.99f, cx, cy) && cx == -1 && cy == 0 &&
              DangerRules::CellOf(25.0f, -25.0f, cx, cy) && cx == 1 && cy == -1 &&
              DangerRules::CellOf(-25.01f, 0.0f, cx, cy) && cx == -2 && cy == 0,
          "ground: a cell is floor(x / 25), negative coordinates too");
    Check(!DangerRules::CellOf(std::nanf(""), 0.0f, cx, cy) && !DangerRules::CellOf(1.0e9f, 0.0f, cx, cy),
          "ground: a coordinate that is no number or outside the table has no cell");

    // The load's refusals (H2 and the build row), each with a reason
    std::vector<DangerRules::Row> const good = RowsOf(cells);
    auto const refused =
        [](std::vector<DangerRules::BuildRow> const& builds, std::vector<DangerRules::Row> const& table)
    {
        DangerRules::Known scratch;
        return !DangerRules::Assemble(builds, table, scratch).empty();
    };
    DangerRules::BuildRow otherEdge = GoodBuild(good.size());
    otherEdge.cellYards = 50;
    DangerRules::BuildRow otherReach = GoodBuild(good.size());
    otherReach.heightReachYards = 20;
    DangerRules::BuildRow fewerLayers = GoodBuild(good.size());
    fewerLayers.maxLayers = 1;
    Check(refused({GoodBuild(0)}, {}) && refused({}, good) &&
              refused({GoodBuild(good.size()), GoodBuild(good.size())}, good),
          "load: an empty table, a missing build row and two build rows are refused");
    Check(refused({otherEdge}, good) && refused({otherReach}, good) && refused({GoodBuild(good.size() - 1)}, good) &&
              refused({fewerLayers}, good),
          "load: another cell edge, another reach in height, a row count the build does not name and more layers than "
          "its max_layers are refused");
    GenCell pair;
    pair.layers = {GenLayer{0, 10, {Member{}}}, GenLayer{37, 40, {Member{}}}};
    Check(!refused({GoodBuild(2)}, RowsOf({pair})), "load: two layers 27 yd apart are taken");
    pair.layers[1].zLo = 36;
    Check(refused({GoodBuild(2)}, RowsOf({pair})), "load: two layers 26 yd apart are refused (H2)");
    pair.layers[1].zLo = 45;
    Check(refused({GoodBuild(2)}, RowsOf({pair})), "load: a layer whose z_lo lies above its z_hi is refused");
    pair.layers[1].zLo = 37;
    std::vector<DangerRules::Row> gap = RowsOf({pair});
    gap[1].layer = 2;
    std::vector<DangerRules::Row> twice = RowsOf({pair});
    twice[1].layer = 0;
    std::vector<DangerRules::Row> lowFirst = RowsOf({pair});
    std::swap(lowFirst[0].layer, lowFirst[1].layer);
    Check(refused({GoodBuild(2)}, gap) && refused({GoodBuild(2)}, twice) && refused({GoodBuild(2)}, lowFirst),
          "load: a missing layer, a layer twice and layers out of the order of height are refused");
    std::vector<DangerRules::Row> otherMap = RowsOf({pair});
    otherMap[0].map = 13;
    otherMap[1].map = 13;
    std::vector<DangerRules::Row> neutral = RowsOf({pair});
    neutral[0].side = 2;
    neutral[1].side = 2;
    Check(refused({GoodBuild(2)}, otherMap) && refused({GoodBuild(2)}, neutral),
          "load: a row of another map or of no side is refused");

    // The publish: one atomic pointer, a second publish keeps the first object
    DangerRules::Known const* before = DangerRules::Published();
    auto first = std::make_unique<DangerRules::Known>();
    first->build = "first";
    DangerRules::Known const* one = DangerRules::Publish(std::move(first));
    auto second = std::make_unique<DangerRules::Known>();
    second->build = "second";
    DangerRules::Known const* two = DangerRules::Publish(std::move(second));
    Check(!before && DangerRules::Published() == two && one->build == "first" && two->build == "second",
          "store: nothing before the load, the newest publish is read and an older object stays");
}

// G9, the twin: the hub's JavaScript copy and this rule answer the same pinned table
// (tests/data/aw-ground-cases.tsv, generated by the hub's tools/awareness/danger-check.js --export-twin)
void TestGroundTwin(char const* file)
{
    std::ifstream in(file);
    if (!in)
    {
        std::printf("AW36b twin: no data (%s)\n", file);
        Check(false, "G9: tests/data/aw-ground-cases.tsv is read");
        return;
    }
    auto const factsFrom = [](std::istringstream& cells, DangerRules::CellFacts& facts)
    {
        int value = 0;
        for (std::size_t r = 0; r < DangerRules::RANK_COUNT; ++r)
        {
            if (!(cells >> value))
                return false;
            facts.level[r] = static_cast<std::uint8_t>(value);
        }
        for (std::size_t r = 0; r < DangerRules::RANK_COUNT; ++r)
        {
            if (!(cells >> value))
                return false;
            facts.count[r] = static_cast<std::uint8_t>(value);
        }
        if (!(cells >> value))
            return false;
        facts.guards = value != 0;
        return true;
    };
    std::vector<std::vector<DangerRules::Layer>> layers;
    int grounds = 0, answers = 0, heights = 0, bad = 0, unread = 0;
    std::string line;
    while (std::getline(in, line))
    {
        if (line.empty() || line[0] == '#')
            continue;
        std::istringstream cells(line);
        std::string kind;
        cells >> kind;
        DangerRules::CellFacts facts;
        if (kind == "ground")
        {
            int healthPct = 0, sick = 0, deadlyBelow = 0, passableBelow = 0;
            std::string expected;
            if (!factsFrom(cells, facts) || !(cells >> healthPct >> sick >> deadlyBelow >> passableBelow >> expected))
            {
                ++unread;
                continue;
            }
            DangerRules::Condition const condition{static_cast<std::uint8_t>(healthPct), sick != 0};
            std::string got;
            for (int level = 1; level <= 80; ++level)
                got += "QPD"[DangerOf(DangerRules::JudgeGround(facts, static_cast<std::uint8_t>(level), condition))];
            ++grounds;
            answers += 80;
            if (got != expected || DangerRules::DeadlyBelow(facts) != deadlyBelow ||
                DangerRules::PassableBelow(facts) != passableBelow)
                if (!bad++)
                    std::printf("  twin differs: %s\n", line.c_str());
        }
        else if (kind == "layer")
        {
            int cell = 0, layer = 0, zLo = 0, zHi = 0;
            if (!(cells >> cell >> layer >> zLo >> zHi) || !factsFrom(cells, facts) || cell < 0)
            {
                ++unread;
                continue;
            }
            if (layers.size() <= static_cast<std::size_t>(cell))
                layers.resize(cell + 1);
            // A layer line is a row: taken as the load takes it, without its rare (§4.2, No rare)
            layers[cell].push_back(DangerRules::Layer{static_cast<std::int16_t>(zLo), static_cast<std::int16_t>(zHi),
                                                      DangerRules::WithoutRare(facts)});
        }
        else if (kind == "height")
        {
            int cell = 0, read = 0;
            double z = 0.0;
            if (!(cells >> cell >> z >> read) || !factsFrom(cells, facts) || cell < 0 ||
                static_cast<std::size_t>(cell) >= layers.size())
            {
                ++unread;
                continue;
            }
            DangerRules::Reading const got =
                DangerRules::ReadLayers(layers[cell].data(), layers[cell].size(), static_cast<float>(z));
            ++heights;
            if (got.readCount != read || !SameFacts(got.facts, facts))
                if (!bad++)
                    std::printf("  twin differs: %s\n", line.c_str());
        }
        else
            ++unread;
    }
    std::printf("AW36b twin %s: %d ground lines (%d answers), %d heights, %d differ, %d unread\n", file, grounds,
                answers, heights, bad, unread);
    Check(grounds > 0 && heights > 0 && !bad && !unread,
          "G9: the twin table is answered as the hub's copy answers it, every line read");
}

// AW36b: the picture's facts for the live check (aw-danger): which units count for a cell and height, and how
void TestPictureFacts()
{
    using DangerRules::FactsOfPicture;
    using DangerRules::Ground;
    using DangerRules::HEALTHY;
    using DangerRules::JudgeGround;
    // The cell 4 4 (100..125 by 100..125), the place at height 50, a bot of level 20
    auto const unit = [](float x, float y, float z, int levelDiff, Rank rank)
    {
        Seen seen;
        seen.side = Side::Enemy;
        seen.kind = Kind::Creature;
        seen.type = UnitType::Creature;
        seen.x = seen.homeX = x;
        seen.y = seen.homeY = y;
        seen.z = seen.homeZ = z;
        seen.levelDiff = static_cast<std::int16_t>(levelDiff);
        seen.rank = rank;
        seen.reachYards = 20.0f;
        return seen;
    };
    auto const pictureOf = [](std::vector<Seen> const& units)
    {
        Picture picture;
        picture.self.level = 20;
        for (Seen const& seen : units)
            picture.units[picture.count++] = seen;
        return picture;
    };
    Check(DangerRules::SquareDistance(4, 4, 110.0f, 110.0f) == 0.0f &&
              std::fabs(DangerRules::SquareDistance(4, 4, 151.0f, 110.0f) - 26.0f) < 0.01f &&
              std::fabs(DangerRules::SquareDistance(4, 4, 74.0f, 74.0f) - std::hypot(26.0f, 26.0f)) < 0.01f,
          "picture facts: the distance to a cell's square is 0 inside it and to its edge or corner outside");
    DangerRules::PictureFacts const near = FactsOfPicture(
        pictureOf({unit(140.0f, 110.0f, 60.0f, 6, Rank::Normal), unit(110.0f, 90.0f, 40.0f, 2, Rank::Elite),
                   unit(110.0f, 110.0f, 50.0f, 3, Rank::Normal)}),
        4, 4, 50.0f);
    Check(near.facts.level[0] == 26 && near.facts.count[0] == 2 && near.facts.level[1] == 22 &&
              near.facts.count[1] == 1 && near.byHome == 3 && !near.byPlace && !near.facts.guards &&
              JudgeGround(near.facts, 20, HEALTHY) == Ground::Deadly,
          "picture facts: enemies within reach of the square and height count by rank, the highest level and count");
    Seen far = unit(160.0f, 110.0f, 50.0f, 0, Rank::Normal);
    Seen high = unit(110.0f, 110.0f, 80.0f, 0, Rank::Normal);
    Seen ally = unit(110.0f, 110.0f, 50.0f, 0, Rank::Normal);
    ally.side = Side::Ally;
    Seen neither = unit(110.0f, 110.0f, 50.0f, 0, Rank::Normal);
    neither.side = Side::Neither;
    Seen player = unit(110.0f, 110.0f, 50.0f, 0, Rank::Normal);
    player.type = UnitType::Player;
    Seen pet = unit(110.0f, 110.0f, 50.0f, 0, Rank::Normal);
    pet.type = UnitType::Pet;
    Seen calm = unit(110.0f, 110.0f, 50.0f, 0, Rank::Normal);
    calm.reachYards = 0.0f;
    DangerRules::PictureFacts const none =
        FactsOfPicture(pictureOf({far, high, ally, neither, player, pet, calm}), 4, 4, 50.0f);
    Check(!none.byHome && !none.byPlace && JudgeGround(none.facts, 20, HEALTHY) == Ground::Quiet,
          "picture facts: beyond the reach or the height, an ally, a neutral, a player, a pet and one that would not "
          "attack count nothing");
    DangerRules::PictureFacts const rare =
        FactsOfPicture(pictureOf({unit(110.0f, 110.0f, 50.0f, 10, Rank::Rare)}), 4, 4, 50.0f);
    Check(!rare.byHome && !rare.byPlace && !rare.facts.count[static_cast<std::size_t>(Rank::Rare)] &&
              JudgeGround(rare.facts, 20, HEALTHY) == Ground::Quiet,
          "picture facts: a rare counts nothing, as the store hands out none (§4.2, No rare)");
    Seen guard = calm;
    guard.guard = true;
    Seen away = far;
    away.x = 112.0f;
    DangerRules::PictureFacts const other = FactsOfPicture(pictureOf({guard, away}), 4, 4, 50.0f);
    Check(other.facts.guards && other.byHome == 1 && other.byPlace == 1 && other.facts.count[0] == 2,
          "picture facts: a guard counts without a reach; a creature away from its home counts by its place now");
    // A patrol 35 yd off the square whose path crosses it, and paths that pass too far or too high
    Seen patrol = far;
    std::array<bool, AwarenessRules::PICTURE_SIZE> paths{};
    paths[0] = true;
    DangerRules::PictureFacts const walking = FactsOfPicture(pictureOf({patrol}), 4, 4, 50.0f, paths);
    Check(walking.byPath == 1 && walking.facts.count[0] == 1 && !walking.byHome && !walking.byPlace &&
              !FactsOfPicture(pictureOf({patrol}), 4, 4, 50.0f).facts.count[0],
          "picture facts: a patrol whose path reaches the cell counts by its path, only when the path is given");
    Check(DangerRules::PathReaches({140.0f, 160.0f, 50.0f, 140.0f, 60.0f, 50.0f}, 4, 4, 50.0f) &&
              !DangerRules::PathReaches({160.0f, 160.0f, 50.0f, 160.0f, 140.0f, 50.0f}, 4, 4, 50.0f) &&
              !DangerRules::PathReaches({140.0f, 160.0f, 90.0f, 140.0f, 60.0f, 90.0f}, 4, 4, 50.0f) &&
              DangerRules::PathReaches({112.0f, 112.0f, 60.0f}, 4, 4, 50.0f) &&
              !DangerRules::PathReaches({}, 4, 4, 50.0f),
          "picture facts: a path reaches a cell by a segment within the reach and one point within the height");
    Check(DangerRules::Agree(Ground::Quiet, Ground::Quiet) == DangerRules::Agreement::Same &&
              DangerRules::Agree(Ground::Passable, Ground::Deadly) == DangerRules::Agreement::Near &&
              DangerRules::Agree(Ground::Deadly, Ground::Quiet) == DangerRules::Agreement::Apart,
          "picture facts: two answers agree, lie one step apart, or quiet against deadly");
}

// AW37a: the danger of a link, the term and a way's danger (INTERFACE.md §4.4 to §4.6, L1 to L5 and R1 to R9)

// A planted table on map 0, assembled as the load assembles it; no rows, no cells
DangerRules::Known Planted(std::vector<DangerRules::Row> rows)
{
    DangerRules::Known known;
    if (rows.empty())
        return known;
    std::size_t const count = rows.size();
    std::string const refusal = DangerRules::Assemble({GoodBuild(count)}, std::move(rows), known);
    if (!refusal.empty())
        std::printf("  planted table refused: %s\n", refusal.c_str());
    return known;
}

DangerRules::Row PlantedRow(int cx, int cy, std::uint8_t side, std::uint8_t layer, int zLo, int zHi,
                            DangerRules::CellFacts const& facts)
{
    DangerRules::Row row;
    row.cx = static_cast<std::int16_t>(cx);
    row.cy = static_cast<std::int16_t>(cy);
    row.side = side;
    row.layer = layer;
    row.value.zLo = static_cast<std::int16_t>(zLo);
    row.value.zHi = static_cast<std::int16_t>(zHi);
    row.value.facts = facts;
    return row;
}

// Rows over the cells [cxLo, cxHi] x [cyLo, cyHi] and both sides, each planted at `percent`: one layer at the ground,
// a quarter of them a second one beyond its reach
std::vector<DangerRules::Row> GenRows(Generator& g, int cxLo, int cxHi, int cyLo, int cyHi, std::uint32_t percent)
{
    std::vector<DangerRules::Row> rows;
    for (int cx = cxLo; cx <= cxHi; ++cx)
        for (int cy = cyLo; cy <= cyHi; ++cy)
            for (std::uint8_t side = 0; side < DangerRules::SIDE_COUNT; ++side)
            {
                if (g.Next() % 100 >= percent)
                    continue;
                int const zLo = -6 + static_cast<int>(g.Next() % 5);
                int const zHi = zLo + static_cast<int>(g.Next() % 8);
                rows.push_back(PlantedRow(cx, cy, side, 0, zLo, zHi, FactsOf(GenSet(g, g.Next() % 8 == 0, 1))));
                if (g.Next() % 4)
                    continue;
                int const high = zHi + DangerRules::HEIGHT_REACH_YARDS + 1 + static_cast<int>(g.Next() % 30);
                rows.push_back(PlantedRow(cx, cy, side, 1, high, high + static_cast<int>(g.Next() % 6),
                                          FactsOf(GenSet(g, false, 1))));
            }
    return rows;
}

bool SameDanger(DangerRules::LinkDanger const& a, DangerRules::LinkDanger const& b)
{
    return a.deadlyBelow == b.deadlyBelow && a.passableBelow == b.passableBelow && a.yards == b.yards;
}

bool SameFold(std::array<DangerRules::LinkDanger, DangerRules::SIDE_COUNT> const& a,
              std::array<DangerRules::LinkDanger, DangerRules::SIDE_COUNT> const& b)
{
    return SameDanger(a[0], b[0]) && SameDanger(a[1], b[1]);
}

// §4.4's fold at hand-made links: a stretch, a clipped corner, a short link, guards, height and maps
void TestLinkFoldFixed()
{
    using DangerRules::Place;
    auto const facts = [](Rank rank, int level, std::size_t count)
    { return FactsOf(std::vector<Member>(count, Member{rank, static_cast<std::uint8_t>(level), false})); };
    auto const fold = [](DangerRules::Known const& known, std::vector<Place> const& line)
    { return DangerRules::FoldLink(&known, line); };
    // An ordinary creature of 30 in the cell (2, 0), x 50 to 75, for the Alliance
    DangerRules::Known const one = Planted({PlantedRow(2, 0, 0, 0, -5, 5, facts(Rank::Normal, 30, 1))});
    auto const across = fold(one, {{0, 0.0f, 10.0f, 0.0f}, {0, 100.0f, 10.0f, 0.0f}});
    Check(across[0].deadlyBelow == 25 && across[0].passableBelow == 45 && across[0].yards == 100 &&
              across[1].deadlyBelow == 0 && across[1].passableBelow == 0 && across[1].yards == 100,
          "fold: 25 yd beside a creature of 30 are deadly below 25 and not quiet below 45, for its side alone");
    auto const corner = fold(one, {{0, 70.0f, 10.0f, 0.0f}, {0, 170.0f, 10.0f, 0.0f}});
    Check(corner[0].deadlyBelow == 0 && corner[0].passableBelow == 0 && corner[0].yards == 100,
          "fold: a corner clipped for one step of 5 yd is no stretch");
    auto const twenty = fold(one, {{0, 0.0f, 10.0f, 0.0f}, {0, 70.0f, 10.0f, 0.0f}});
    Check(DangerRules::DEADLY_MIN_YARDS == 25.0 && twenty[0].deadlyBelow == 0 && twenty[0].passableBelow == 0 &&
              twenty[0].yards == 70,
          "fold: 20 yd of a 70 yd link in the creature's cell are no stretch, one cell's edge of 25 yd is (L2)");
    std::vector<Place> const acrossLine{{0, 0.0f, 10.0f, 0.0f}, {0, 100.0f, 10.0f, 0.0f}};
    DangerRules::CellFacts const deciding = DangerRules::DecidingFactsOf(&one, acrossLine, 0, 20);
    Check(deciding.level[0] == 30 && deciding.count[0] == 1 &&
              DangerRules::HighestLevel(DangerRules::DecidingFactsOf(&one, acrossLine, 0, 25)) < 0 &&
              DangerRules::HighestLevel(DangerRules::DecidingFactsOf(&one, acrossLine, 1, 20)) < 0,
          "fold: the facts that make a line deadly are the creature of 30 for a bot of 20, none for 25 or the Horde");
    auto const inside = fold(one, {{0, 55.0f, 10.0f, 0.0f}, {0, 59.0f, 10.0f, 0.0f}});
    Check(inside[0].deadlyBelow == 25 && inside[0].yards == 4, "fold: a link of 4 yd inside the cell is deadly");
    auto const empty = fold(one, {{0, 55.0f, 10.0f, 0.0f}});
    Check(empty[0].deadlyBelow == 0 && empty[0].yards == 0, "fold: a line of one point folds nothing");

    DangerRules::Known const guarded =
        Planted({PlantedRow(2, 0, 1, 0, -5, 5, FactsOf({Member{Rank::Normal, 1, true}}))});
    auto const town = fold(guarded, {{0, 0.0f, 10.0f, 0.0f}, {0, 100.0f, 10.0f, 0.0f}});
    Check(town[1].deadlyBelow == 255 && town[1].passableBelow == 255, "fold: guards make a link deadly at every level");

    auto const over = fold(one, {{0, 0.0f, 10.0f, 40.0f}, {0, 100.0f, 10.0f, 40.0f}});
    auto const within = fold(one, {{0, 0.0f, 10.0f, 30.0f}, {0, 100.0f, 10.0f, 30.0f}});
    Check(over[0].deadlyBelow == 0 && over[0].passableBelow == 0 && over[0].yards == 100 && within[0].deadlyBelow == 25,
          "fold: a link 35 yd over the layer takes nothing from it, 25 yd over it reads it (L5)");
    auto const climb = fold(one, {{0, 0.0f, 10.0f, 0.0f}, {0, 100.0f, 10.0f, 100.0f}});
    Check(climb[0].deadlyBelow == 0 && climb[0].yards == 141,
          "fold: a climb reads each step at its height, 50 to 75 yd up it passes over the layer");
    auto const split = fold(one, {{0, 0.0f, 10.0f, 0.0f}, {1, 100.0f, 10.0f, 0.0f}});
    Check(split[0].yards == 0 && split[0].deadlyBelow == 0, "fold: a segment between two maps folds nothing");
}

// L1, L2, L3 and L5 over generated tables and lines
void TestLinkFoldGenerated()
{
    using DangerRules::Place;
    Generator g;
    g.state = SEED + 37;
    std::uint32_t const seed = g.state;
    constexpr int CASES = 1500;
    std::printf("AW37a fold: %d generated links, seed %u\n", CASES, seed);
    int l1 = 0, l2 = 0, l3 = 0, l5 = 0, yards = 0, deadly = 0, cut = 0;
    for (int i = 0; i < CASES; ++i)
    {
        std::vector<DangerRules::Row> rows = GenRows(g, -4, 8, -4, 8, 25);
        DangerRules::Known const known = Planted(rows);

        // An axis-aligned line on multiples of 5 yd: every step lies whole in one cell, so the fold's yards in a cell
        // are the line's yards inside its box
        int x = 5 * (static_cast<int>(g.Next() % 40) - 10);
        int y = 5 * (static_cast<int>(g.Next() % 40) - 10);
        float const z = g.Range(-4.0f, 4.0f);
        std::vector<Place> line{{0, static_cast<float>(x), static_cast<float>(y), z}};
        std::uint32_t const segments = 1 + g.Next() % 4;
        for (std::uint32_t s = 0; s < segments; ++s)
        {
            int const length = 5 * static_cast<int>(1 + g.Next() % 12);
            std::uint32_t const direction = g.Next() % 4;
            x += direction == 0 ? length : direction == 1 ? -length : 0;
            y += direction == 2 ? length : direction == 3 ? -length : 0;
            line.push_back({0, static_cast<float>(x), static_cast<float>(y), z});
        }
        auto const folded = DangerRules::FoldLink(&known, line);

        // The line's yards in every cell box it crosses, with the cell's thresholds at the line's height
        struct Stretch
        {
            double yards;
            std::uint8_t deadlyBelow;
            std::uint8_t passableBelow;
        };
        std::array<std::vector<Stretch>, DangerRules::SIDE_COUNT> stretches;
        double total = 0.0;
        for (std::size_t s = 1; s < line.size(); ++s)
        {
            Place const& a = line[s - 1];
            Place const& b = line[s];
            bool const alongX = a.y == b.y;
            double const lo = std::min(alongX ? a.x : a.y, alongX ? b.x : b.y);
            double const hi = std::max(alongX ? a.x : a.y, alongX ? b.x : b.y);
            total += hi - lo;
            double const across = alongX ? a.y : a.x;
            int const fixedCell = static_cast<int>(std::floor(across / DangerRules::CELL_YARDS));
            for (int c = static_cast<int>(std::floor(lo / DangerRules::CELL_YARDS)); c * DangerRules::CELL_YARDS < hi;
                 ++c)
            {
                double const yards = std::min(hi, (c + 1.0) * DangerRules::CELL_YARDS) -
                                     std::max(lo, static_cast<double>(c) * DangerRules::CELL_YARDS);
                if (yards <= 0.0)
                    continue;
                float const mid = (static_cast<float>(c) + 0.5f) * DangerRules::CELL_YARDS;
                float const fixed = (static_cast<float>(fixedCell) + 0.5f) * DangerRules::CELL_YARDS;
                for (std::uint8_t side = 0; side < DangerRules::SIDE_COUNT; ++side)
                {
                    DangerRules::PlaceReading const place =
                        DangerRules::ReadPlace(&known, 0, alongX ? mid : fixed, alongX ? fixed : mid, z, side);
                    stretches[side].push_back({yards, DangerRules::DeadlyBelow(place.read.facts),
                                               DangerRules::PassableBelow(place.read.facts)});
                }
            }
        }
        for (std::uint8_t side = 0; side < DangerRules::SIDE_COUNT; ++side)
        {
            DangerRules::LinkDanger const& link = folded[side];
            if (link.passableBelow < link.deadlyBelow)
                Count(l1, "L1 passable below deadly", seed, i);
            deadly += link.deadlyBelow > 1;
            for (int level = 1; level <= 80; ++level)
            {
                double deadlyYards = 0.0;
                double unquietYards = 0.0;
                for (Stretch const& stretch : stretches[side])
                {
                    deadlyYards += level < stretch.deadlyBelow ? stretch.yards : 0.0;
                    unquietYards += level < stretch.passableBelow ? stretch.yards : 0.0;
                }
                double const need = std::min(DangerRules::DEADLY_MIN_YARDS, total);
                bool const deadlyLink = level < link.deadlyBelow;
                // L2: DEADLY_MIN_YARDS or more in deadly cells is deadly, no yard in them is not; and on these lines
                // the exact rule, min(DEADLY_MIN_YARDS, the link's yards)
                if ((deadlyYards >= DangerRules::DEADLY_MIN_YARDS && !deadlyLink) ||
                    (deadlyYards == 0.0 && deadlyLink) || deadlyLink != (deadlyYards >= need) ||
                    (level < link.passableBelow) != (unquietYards >= need))
                    Count(l2, "L2 deadly yards", seed, i);
                // The deadly yards the console prints are the fold's own: the line's yards in cells deadly at the level
                if (std::abs(DangerRules::DeadlyYardsOf(&known, line, side, static_cast<std::uint8_t>(level)) -
                             deadlyYards) > 0.01)
                    Count(yards, "deadly yards of a line", seed, i);
                cut += deadlyYards > 0.0 && deadlyYards < need;
            }
        }

        // L3: the reverse line, the rows in another order, and a free line with heights and its reverse
        std::vector<Place> const reversed(line.rbegin(), line.rend());
        std::vector<DangerRules::Row> shuffledRows = rows;
        for (std::size_t k = shuffledRows.size(); k > 1; --k)
            std::swap(shuffledRows[k - 1], shuffledRows[g.Next() % k]);
        DangerRules::Known const shuffled = Planted(shuffledRows);
        std::vector<Place> free;
        std::uint32_t const points = 2 + g.Next() % 5;
        for (std::uint32_t p = 0; p < points; ++p)
            free.push_back({0, g.Range(-100.0f, 200.0f), g.Range(-100.0f, 200.0f), g.Range(-10.0f, 40.0f)});
        std::vector<Place> const freeReversed(free.rbegin(), free.rend());
        if (!SameFold(folded, DangerRules::FoldLink(&known, reversed)) ||
            !SameFold(folded, DangerRules::FoldLink(&shuffled, line)) ||
            !SameFold(DangerRules::FoldLink(&known, free), DangerRules::FoldLink(&known, freeReversed)))
            Count(l3, "L3 reverse and order", seed, i);

        // L5: a layer more than HEIGHT_REACH_YARDS above the line (guards, the strongest facts) takes nothing; a line
        // high over every layer takes nothing
        std::vector<DangerRules::Row> raised = rows;
        for (DangerRules::Row const& row : rows)
        {
            auto const same = [&row](DangerRules::Row const& other)
            { return other.cx == row.cx && other.cy == row.cy && other.side == row.side; };
            if (std::count_if(rows.begin(), rows.end(), same) == 1)
                raised.push_back(PlantedRow(row.cx, row.cy, row.side, 1, 61 + static_cast<int>(g.Next() % 20), 90,
                                            FactsOf({Member{Rank::Boss, 83, true}})));
        }
        DangerRules::Known const raisedKnown = Planted(raised);
        std::vector<Place> high = line;
        for (Place& place : high)
            place.z = 200.0f;
        auto const highFold = DangerRules::FoldLink(&known, high);
        if (!SameFold(folded, DangerRules::FoldLink(&raisedKnown, line)) || highFold[0].deadlyBelow ||
            highFold[0].passableBelow || highFold[1].deadlyBelow || highFold[1].passableBelow)
            Count(l5, "L5 height", seed, i);
    }
    Check(!l1, "L1: passableBelow >= deadlyBelow, a link deadly for a level is deadly for every lower one");
    Check(!l2, "L2: DEADLY_MIN_YARDS in deadly cells make a deadly link, no yard in them does not");
    Check(!l3, "L3: the fold of a link and of its reverse are the same, in any order of the cells");
    Check(!l5, "L5: a layer beyond HEIGHT_REACH_YARDS of the line's height adds nothing to its fold");
    Check(!yards, "DeadlyYardsOf: the yards of a line in cells deadly at a level, by the fold's steps");
    Check(deadly > CASES / 10 && cut > 0, "fold cases: deadly links and stretches shorter than a deadly one");
}

// G11: a generated table and the same table with every row's rare level and count set to 0 assemble to stores that
// answer alike, every place at every level in three conditions, and fold a link alike (§4.2, No rare)
void TestNoRareGenerated()
{
    using DangerRules::Place;
    Generator g;
    g.state = SEED + 3711;
    std::uint32_t const seed = g.state;
    constexpr int CASES = 60;
    std::size_t const rare = static_cast<std::size_t>(Rank::Rare);
    std::array<DangerRules::Condition, 3> const conditions{DangerRules::HEALTHY, DangerRules::Condition{50, false},
                                                           DangerRules::SICK};
    std::printf("AW37a no rare: %d generated tables, seed %u\n", CASES, seed);
    int g11 = 0, rareRows = 0, decided = 0;
    for (int i = 0; i < CASES; ++i)
    {
        std::vector<DangerRules::Row> rows = GenRows(g, -2, 4, -2, 4, 40);
        std::vector<DangerRules::Row> without = rows;
        for (DangerRules::Row& row : without)
        {
            rareRows += row.value.facts.count[rare] > 0;
            decided += DangerRules::DeadlyBelow(row.value.facts) != DangerRules::DeadlyBelow(NoRare(row.value.facts));
            row.value.facts = NoRare(row.value.facts);
        }
        DangerRules::Known const with = Planted(rows);
        DangerRules::Known const plain = Planted(without);
        for (int cx = -2; cx <= 4; ++cx)
            for (int cy = -2; cy <= 4; ++cy)
                for (std::uint8_t side = 0; side < DangerRules::SIDE_COUNT; ++side)
                {
                    float const x = (static_cast<float>(cx) + g.Range(0.0f, 0.999f)) * DangerRules::CELL_YARDS;
                    float const y = (static_cast<float>(cy) + g.Range(0.0f, 0.999f)) * DangerRules::CELL_YARDS;
                    for (float const z : {g.Range(-8.0f, 8.0f), g.Range(30.0f, 70.0f)})
                    {
                        DangerRules::CellFacts const a = DangerRules::ReadPlace(&with, 0, x, y, z, side).read.facts;
                        DangerRules::CellFacts const b = DangerRules::ReadPlace(&plain, 0, x, y, z, side).read.facts;
                        bool alike = true;
                        for (int level = 1; alike && level <= 80; ++level)
                            for (DangerRules::Condition const& condition : conditions)
                                alike = alike &&
                                        DangerRules::JudgeGround(a, static_cast<std::uint8_t>(level), condition) ==
                                            DangerRules::JudgeGround(b, static_cast<std::uint8_t>(level), condition);
                        if (!alike)
                            Count(g11, "G11 a place", seed, i);
                    }
                }
        std::vector<Place> line;
        std::uint32_t const points = 2 + g.Next() % 5;
        for (std::uint32_t p = 0; p < points; ++p)
            line.push_back({0, g.Range(-50.0f, 125.0f), g.Range(-50.0f, 125.0f), g.Range(-5.0f, 5.0f)});
        if (!SameFold(DangerRules::FoldLink(&with, line), DangerRules::FoldLink(&plain, line)))
            Count(g11, "G11 a link", seed, i);
    }
    Check(!g11,
          "G11: a table with and without its rows' rares answers alike at every place, level and condition, "
          "and folds a link alike");
    Check(rareRows > 0 && decided > 0, "G11 cases: rows with a rare, and rows whose rare alone moves DeadlyBelow");
}

// R6, R7 and R9 on every combination, and §4.5's table
void TestWayRules()
{
    using DangerRules::Ground;
    using DangerRules::WayVerdict;
    int failures = 0;
    for (int start = 0; start < 3; ++start)
        for (int goal = 0; goal < 3; ++goal)
            for (int links : {0, 1, 3})
                for (bool spared : {false, true})
                {
                    DangerRules::DangerPart part;
                    part.start = static_cast<Ground>(start);
                    part.goal = static_cast<Ground>(goal);
                    part.deadlyLinks = static_cast<std::uint16_t>(links);
                    bool const refuses = DangerRules::Refuses(part);
                    WayVerdict const verdict = DangerRules::JudgeWay(part, spared);
                    bool const ok =
                        (part.goal != Ground::Deadly || refuses) &&
                        (part.start != Ground::Deadly || part.goal == Ground::Deadly || !refuses) &&
                        (part.start == Ground::Deadly || part.goal == Ground::Deadly || refuses == (links > 0)) &&
                        (verdict == WayVerdict::Refused) == (refuses && !spared) &&
                        (verdict == WayVerdict::Clear) == (!links && part.goal != Ground::Deadly);
                    failures += !ok;
                }
    Check(!failures, "R6, R7, R9: the way rules over every start, goal, deadly links and spared");
    DangerRules::DangerPart way;
    way.deadlyLinks = 1;
    DangerRules::DangerPart out = way;
    out.start = Ground::Deadly;
    DangerRules::DangerPart into;
    into.goal = Ground::Deadly;
    Check(DangerRules::JudgeWay(way, false) == WayVerdict::Refused &&
              DangerRules::JudgeWay(way, true) == WayVerdict::LeastDeadly &&
              DangerRules::JudgeWay(out, false) == WayVerdict::LeastDeadly &&
              DangerRules::JudgeWay(into, false) == WayVerdict::Refused &&
              DangerRules::JudgeWay(into, true) == WayVerdict::LeastDeadly &&
              DangerRules::JudgeWay(DangerRules::DangerPart{}, false) == WayVerdict::Clear,
          "way rules: §4.5's table (a deadly link, a way out, a deadly goal, a clear way)");

    // Q1 (AW38c): a quiet way has both ends quiet and no link that is not quiet; over every end, count of links that
    // are not quiet and of deadly links as the fold makes them (a deadly link is never quiet for the level)
    int q1 = 0;
    int quietWays = 0;
    for (int start = 0; start < 3; ++start)
        for (int goal = 0; goal < 3; ++goal)
            for (int unquiet : {0, 1, 3})
                for (int deadly = 0; deadly <= unquiet; ++deadly)
                {
                    DangerRules::DangerPart part;
                    part.start = static_cast<Ground>(start);
                    part.goal = static_cast<Ground>(goal);
                    part.unquietLinks = static_cast<std::uint16_t>(unquiet);
                    part.deadlyLinks = static_cast<std::uint16_t>(deadly);
                    bool const quiet = DangerRules::QuietWay(part);
                    quietWays += quiet;
                    bool const expected = part.start == Ground::Quiet && part.goal == Ground::Quiet && unquiet == 0;
                    q1 += quiet != expected || (quiet && (part.deadlyLinks || DangerRules::Refuses(part) ||
                                                          DangerRules::JudgeWay(part, false) != WayVerdict::Clear));
                }
    DangerRules::DangerPart oneLink;
    oneLink.unquietLinks = 1;
    DangerRules::DangerPart passableEnd;
    passableEnd.goal = Ground::Passable;
    DangerRules::DangerPart passableStart;
    passableStart.start = Ground::Passable;
    Check(!q1 && quietWays == 1 && DangerRules::QuietWay(DangerRules::DangerPart{}) &&
              !DangerRules::QuietWay(oneLink) && !DangerRules::QuietWay(passableEnd) &&
              !DangerRules::QuietWay(passableStart),
          "Q1: a quiet way has no deadly link and is not refused; one link that is not quiet, or an end that is not "
          "quiet, makes no quiet way");
}

constexpr float RUN_SPEED = 7.0f;  // the snapshot's default run speed, yd/s

// A grid of nodes 40 yd apart on map 0, a neighbour linked both ways by a walk link at `percent`, a third of the links
// (and always the first) bent through a point beside the straight line
bool BuildGrid(TravelGraph& graph, Generator& g, int columns, int rows, float x0, float y0, std::uint32_t percent)
{
    TravelGraphBuilder builder;
    auto const idOf = [columns](int c, int r) { return static_cast<std::uint32_t>(1 + r * columns + c); };
    auto const at = [x0, y0](int c, int r)
    { return DangerRules::Place{0, x0 + 40.0f * static_cast<float>(c), y0 + 40.0f * static_cast<float>(r), 0.0f}; };
    for (int r = 0; r < rows; ++r)
        for (int c = 0; c < columns; ++c)
            builder.AddNode(idOf(c, r), "grid", 0, at(c, r).x, at(c, r).y, 0.0f);
    struct Bent
    {
        std::uint32_t a;
        std::uint32_t b;
        std::array<DangerRules::Place, 3> points;
    };
    std::vector<Bent> bents;
    auto const span = [](DangerRules::Place const& a, DangerRules::Place const& b)
    { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); };
    auto const add = [&](int c, int r, int c2, int r2)
    {
        DangerRules::Place const from = at(c, r);
        DangerRules::Place const to = at(c2, r2);
        float distance = span(from, to);
        if (bents.empty() || g.Next() % 3 == 0)
        {
            float const off = g.Range(-12.0f, 12.0f);
            DangerRules::Place const mid{0, (from.x + to.x) / 2 + (r == r2 ? 0.0f : off),
                                         (from.y + to.y) / 2 + (r == r2 ? off : 0.0f), g.Range(-3.0f, 3.0f)};
            bents.push_back({idOf(c, r), idOf(c2, r2), {from, mid, to}});
            distance = span(from, mid) + span(mid, to);
        }
        for (auto const& [a, b] : {std::pair{idOf(c, r), idOf(c2, r2)}, std::pair{idOf(c2, r2), idOf(c, r)}})
        {
            TravelGraphBuilder::LinkRow row;
            row.fromId = a;
            row.toId = b;
            row.type = 1;
            row.distance = distance;
            builder.AddLink(row);
        }
    };
    for (int r = 0; r < rows; ++r)
        for (int c = 0; c < columns; ++c)
        {
            if (c + 1 < columns && g.Next() % 100 < percent)
                add(c, r, c + 1, r);
            if (r + 1 < rows && g.Next() % 100 < percent)
                add(c, r, c, r + 1);
        }
    std::string error;
    if (!builder.EndLinks(error))
    {
        std::printf("  grid: %s\n", error.c_str());
        return false;
    }
    for (Bent const& bent : bents)
    {
        for (std::uint32_t nr = 0; nr < 3; ++nr)
            builder.AddPoint(bent.a, bent.b, nr, 0, bent.points[nr].x, bent.points[nr].y, bent.points[nr].z);
        for (std::uint32_t nr = 0; nr < 3; ++nr)
            builder.AddPoint(bent.b, bent.a, nr, 0, bent.points[2 - nr].x, bent.points[2 - nr].y,
                             bent.points[2 - nr].z);
    }
    if (!builder.Finish(graph, error))
    {
        std::printf("  grid: %s\n", error.c_str());
        return false;
    }
    graph.Publish(0, 0);
    return true;
}

// The plain Dijkstra over the walk links (R1's reference): a link's seconds at the run speed, with the term of the
// published store or without, deadly links left out for `safeOnly`
struct RefWay
{
    bool ok = false;
    double seconds = 0.0;
    std::vector<std::uint32_t> links;
};

RefWay Reference(TravelGraph const& graph, std::uint32_t from, std::uint32_t to, std::uint8_t side, std::uint8_t level,
                 bool term, bool safeOnly)
{
    std::size_t const nodes = graph.NodeCount();
    double const none = std::numeric_limits<double>::infinity();
    std::vector<double> best(nodes, none);
    std::vector<std::uint32_t> via(nodes, std::numeric_limits<std::uint32_t>::max());
    using Item = std::pair<double, std::uint32_t>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
    DangerRules::Known const* const known = DangerRules::Published();
    best[from] = 0.0;
    open.push({0.0, from});
    while (!open.empty())
    {
        auto const [seconds, node] = open.top();
        open.pop();
        if (seconds > best[node])
            continue;
        for (TravelGraphLink const& link : graph.LinksOf(node))
        {
            std::uint32_t const index = graph.IndexOfLink(link);
            DangerRules::LinkDanger const* const danger = known ? known->LinkOf(index, side) : nullptr;
            if (safeOnly && danger && DangerRules::TermOf(*danger, level).deadly)
                continue;
            double const cost = link.distance / RUN_SPEED +
                                (term ? DangerRules::LinkTerm(graph.LinkCount(), index, side, level) : 0.0f);
            if (best[node] + cost < best[link.to])
            {
                best[link.to] = best[node] + cost;
                via[link.to] = index;
                open.push({best[link.to], link.to});
            }
        }
    }
    RefWay way;
    if (best[to] == none)
        return way;
    way.ok = true;
    way.seconds = best[to];
    for (std::uint32_t node = to; node != from;)
    {
        way.links.push_back(via[node]);
        node = graph.GetLink(via[node]).from;
    }
    std::reverse(way.links.begin(), way.links.end());
    return way;
}

TravelRoute::Result SearchWay(TravelGraph const& graph, std::uint32_t from, std::uint32_t to, std::uint8_t side,
                              std::uint8_t level, bool ghost = false)
{
    TravelGraphNode const& a = graph.GetNode(from);
    TravelGraphNode const& b = graph.GetNode(to);
    TravelRoute::Request request;
    request.snapshot.position = {a.mapId, a.x, a.y, a.z};
    request.snapshot.team = side;
    request.snapshot.level = level;
    if (ghost)
        request.snapshot.AsGhost();
    request.goal = {b.mapId, b.x, b.y, b.z};
    return TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, {});
}

double BaseSeconds(TravelGraph const& graph, std::vector<std::uint32_t> const& links)
{
    double seconds = 0.0;
    for (std::uint32_t const index : links)
        seconds += graph.GetLink(index).distance / RUN_SPEED;
    return seconds;
}

bool Near(double a, double b) { return std::fabs(a - b) <= 0.01 + 1e-5 * std::max(std::fabs(a), std::fabs(b)); }

void PublishForTest(DangerRules::Known const* known)
{
    DangerRules::Store::published.store(known, std::memory_order_release);
}

// L4, the fold of a graph, and R1 to R9 (R4 in TestPassableGround) over generated graphs with planted cells, the
// plain Dijkstra as the reference
void TestWayTerm()
{
    using DangerRules::Ground;
    DangerRules::Known const* const before = DangerRules::Published();
    Generator g;
    g.state = SEED + 38;
    std::uint32_t const seed = g.state;

    // L4 and the probe of the seam: two nodes 40 yd apart through guards' cells
    {
        TravelGraph graph;
        bool const built = BuildGrid(graph, g, 2, 1, 1000.0f, 1000.0f, 100);
        std::vector<DangerRules::Row> rows;
        for (int cx = 38; cx <= 42; ++cx)
            for (std::uint8_t side = 0; side < DangerRules::SIDE_COUNT; ++side)
                rows.push_back(PlantedRow(cx, 40, side, 0, -10, 10, FactsOf({Member{Rank::Normal, 1, true}})));
        DangerRules::Known const facts = Planted(rows);
        DangerRules::Known folded = facts;
        bool const done = built && DangerRules::FoldGraph(facts, graph, folded.links);
        folded.graphLinks = graph.LinkCount();
        DangerRules::Known off = facts;
        off.graphLinks = graph.LinkCount();
        std::uint32_t const links = static_cast<std::uint32_t>(graph.LinkCount());
        PublishForTest(nullptr);
        bool const noStore = done && DangerRules::LinkTerm(links, 0, 0, 1) == 0.0f;
        TravelRoute::Result const plain = done ? SearchWay(graph, 0, 1, 0, 20) : TravelRoute::Result{};
        PublishForTest(&off);
        bool const termOff = DangerRules::LinkTerm(links, 0, 0, 1) == 0.0f;
        PublishForTest(&folded);
        float const term = DangerRules::LinkTerm(links, 0, 0, 20);
        bool const otherGraph = DangerRules::LinkTerm(links + 1, 0, 0, 20) == 0.0f &&
                                DangerRules::LinkTerm(links, links, 0, 20) == 0.0f &&
                                DangerRules::LinkTerm(links, 0, 2, 20) == 0.0f;
        TravelRoute::Result const priced = done ? SearchWay(graph, 0, 1, 0, 20) : TravelRoute::Result{};
        Check(done && links == 2 && folded.links.size() == links * DangerRules::SIDE_COUNT &&
                  term == DangerRules::DEADLY_LINK_SECONDS +
                              DangerRules::DEADLY_SECONDS_PER_YARD * static_cast<float>(folded.links[0].yards),
              "L4: the guards' link costs an hour and 10 s per yard for a bot of 20");
        Check(noStore && termOff && otherGraph,
              "L4: no store, a store without links (aw term off), another graph's count, index or side: term 0");
        bool const searchPrices = plain.ok && priced.ok && priced.totalSeconds > plain.totalSeconds + 1000.0f;
        Check(searchPrices, "seam: the search prices the term (RouteRules.h LinkSeconds)");
        TravelRoute::Result const dead = done ? SearchWay(graph, 0, 1, 0, 20, true) : TravelRoute::Result{};
        Check(dead.ok && plain.ok && Near(dead.totalSeconds, plain.totalSeconds),
              "seam: a ghost's search prices no danger (pathing-instances PI9)");

        // L6: under Unpriced every term this thread asks is 0, another thread asking meanwhile gets the term, a nested
        // scope restores the outer one, and the term is back when the scope ends
        bool l6 = done && term > 0.0f;
        {
            DangerRules::Unpriced const outer;
            for (std::uint32_t index = 0; index < links; ++index)
                for (std::uint8_t side = 0; side < DangerRules::SIDE_COUNT; ++side)
                    l6 = l6 && DangerRules::LinkTerm(links, index, side, 20) == 0.0f;
            float other = -1.0f;
            std::thread asker([&other, links] { other = DangerRules::LinkTerm(links, 0, 0, 20); });
            asker.join();
            l6 = l6 && other == term;
            {
                DangerRules::Unpriced const inner;
                l6 = l6 && DangerRules::LinkTerm(links, 0, 0, 20) == 0.0f;
            }
            l6 = l6 && DangerRules::LinkTerm(links, 0, 0, 20) == 0.0f;
            TravelRoute::Result const unpriced = done ? SearchWay(graph, 0, 1, 0, 20) : TravelRoute::Result{};
            l6 = l6 && unpriced.ok && plain.ok && Near(unpriced.totalSeconds, plain.totalSeconds);
        }
        l6 = l6 && DangerRules::LinkTerm(links, 0, 0, 20) == term;
        // A thread under its own scope while this one asks
        std::atomic<int> stage{0};
        float inside = -1.0f;
        std::thread holder(
            [&stage, &inside, links]
            {
                DangerRules::Unpriced const scope;
                inside = DangerRules::LinkTerm(links, 0, 0, 20);
                stage.store(1);
                while (stage.load() != 2)
                    std::this_thread::yield();
            });
        while (stage.load() != 1)
            std::this_thread::yield();
        float const meanwhile = DangerRules::LinkTerm(links, 0, 0, 20);
        stage.store(2);
        holder.join();
        l6 = l6 && inside == 0.0f && meanwhile == term;
        Check(l6,
              "L6: Unpriced prices nothing on its own thread, another thread's term is unchanged, scopes nest and "
              "the term is back after the scope");
    }

    constexpr int CASES = 300;
    constexpr int PAIRS = 4;
    std::printf("AW37a ways: %d generated graphs, %d ways each, seed %u%s\n", CASES, PAIRS, seed, "");
    int graphs = 0, fold = 0, r1 = 0, r2 = 0, r3 = 0, r5 = 0, r6 = 0, r7 = 0, r8 = 0, r9 = 0, walks = 0;
    int deadlyAnswers = 0, refused = 0, outOf = 0, clear = 0, deadlyGoals = 0, risen = 0, ways = 0;
    int q1 = 0, quietWays = 0, unquietWays = 0;
    for (int i = 0; i < CASES; ++i)
    {
        TravelGraph graph;
        float const x0 = 25.0f * static_cast<float>(g.Next() % 20) + g.Range(0.0f, 25.0f);
        float const y0 = 25.0f * static_cast<float>(g.Next() % 20) + g.Range(0.0f, 25.0f);
        if (!BuildGrid(graph, g, 5, 4, x0, y0, 80))
            continue;
        ++graphs;
        int const cxLo = static_cast<int>(std::floor(x0 / DangerRules::CELL_YARDS)) - 1;
        int const cyLo = static_cast<int>(std::floor(y0 / DangerRules::CELL_YARDS)) - 1;
        DangerRules::Known const facts = Planted(GenRows(g, cxLo, cxLo + 8, cyLo, cyLo + 6, 20));
        DangerRules::Known folded = facts;
        DangerRules::FoldGraph(facts, graph, folded.links);
        folded.graphLinks = graph.LinkCount();
        DangerRules::Known off = facts;
        off.graphLinks = graph.LinkCount();

        // The graph's fold is FoldLink over each link's line, the same both ways; no term is negative (R1)
        std::vector<DangerRules::Place> line;
        for (std::uint32_t index = 0; index < graph.LinkCount(); ++index)
        {
            TravelGraphLink const& link = graph.GetLink(index);
            DangerRules::LineOf(graph, link, line);
            auto const one = DangerRules::FoldLink(&facts, line);
            std::uint32_t backIndex = index;
            for (TravelGraphLink const& other : graph.LinksOf(link.to))
                if (other.to == link.from)
                    backIndex = graph.IndexOfLink(other);
            for (std::uint8_t side = 0; side < DangerRules::SIDE_COUNT; ++side)
            {
                if (!SameDanger(one[side], *folded.LinkOf(index, side)) ||
                    !SameDanger(*folded.LinkOf(index, side), *folded.LinkOf(backIndex, side)))
                    Count(fold, "the graph's fold", seed, i);
                for (int level = 1; level <= 80; level += 7)
                    if (DangerRules::TermOf(*folded.LinkOf(index, side), static_cast<std::uint8_t>(level)).seconds <
                        0.0f)
                        Count(r1, "R1 a negative term", seed, i);
            }
        }

        std::uint32_t const nodes = static_cast<std::uint32_t>(graph.NodeCount());
        for (int pair = 0; pair < PAIRS; ++pair)
        {
            std::uint32_t const from = g.Next() % nodes;
            std::uint32_t const to = (from + 1 + g.Next() % (nodes - 1)) % nodes;
            std::uint8_t const side = static_cast<std::uint8_t>(g.Next() % 2);
            std::uint8_t const level = static_cast<std::uint8_t>(1 + g.Next() % 80);
            TravelGraphNode const& a = graph.GetNode(from);
            TravelGraphNode const& b = graph.GetNode(to);
            DangerRules::Place const start{a.mapId, a.x, a.y, a.z};
            DangerRules::Place const goal{b.mapId, b.x, b.y, b.z};

            PublishForTest(&folded);
            RefWay const priced = Reference(graph, from, to, side, level, true, false);
            RefWay const base = Reference(graph, from, to, side, level, false, false);
            RefWay const safe = Reference(graph, from, to, side, level, true, true);
            TravelRoute::Result const with = SearchWay(graph, from, to, side, level);
            PublishForTest(nullptr);
            TravelRoute::Result const none = SearchWay(graph, from, to, side, level);
            PublishForTest(&off);
            TravelRoute::Result const termOff = SearchWay(graph, from, to, side, level);
            PublishForTest(&folded);
            if (!base.ok)
                continue;
            ++ways;

            // R1: no way is cheaper with the term; the search answers as the plain Dijkstra over the same costs
            if (!priced.ok || priced.seconds + 1e-6 < base.seconds)
                Count(r1, "R1 cheaper with the term", seed, i);
            if (!with.ok || !Near(with.totalSeconds, priced.seconds))
                Count(r1, "R1 the search against the reference", seed, i);
            // R2: with no store and with the term off, today's answer; the term closes no way
            if (!none.ok || !Near(none.totalSeconds, base.seconds) || !termOff.ok ||
                !Near(termOff.totalSeconds, base.seconds) || !with.ok)
                Count(r2, "R2 no store, term off", seed, i);
            // The route's walk links (WalkLinksOf) are a chain from start to goal whose seconds are the answer's
            if (none.ok)
            {
                std::vector<std::uint32_t> const links = DangerRules::WalkLinksOf(graph, none.legs);
                bool chain =
                    !links.empty() && graph.GetLink(links.front()).from == from && graph.GetLink(links.back()).to == to;
                for (std::size_t k = 1; chain && k < links.size(); ++k)
                    chain = graph.GetLink(links[k - 1]).to == graph.GetLink(links[k]).from;
                if (!chain || !Near(BaseSeconds(graph, links), none.totalSeconds))
                    Count(walks, "the route's walk links", seed, i);
            }

            DangerRules::DangerPart const part = DangerRules::WayDanger(folded, priced.links, start, goal, side, level);
            // R3: a deadly link only when no way without one costs less; on these graphs (every way far shorter than
            // DEADLY_LINK_SECONDS) only when every way has one
            if (part.deadlyLinks && safe.ok)
                Count(r3, "R3 a deadly link with a safe way", seed, i);
            // R5 to R7 and R9 on the answer
            bool const refuses = DangerRules::Refuses(part);
            if (part.start != Ground::Deadly && part.goal != Ground::Deadly && refuses != (part.deadlyLinks > 0))
                Count(r5, "R5 refused exactly with a deadly link", seed, i);
            if (part.goal == Ground::Deadly && !refuses)
                Count(r6, "R6 a deadly goal", seed, i);
            if (part.start == Ground::Deadly && part.goal != Ground::Deadly && refuses)
                Count(r7, "R7 a way out", seed, i);
            for (bool const spared : {false, true})
            {
                DangerRules::WayVerdict const verdict = DangerRules::JudgeWay(part, spared);
                if ((verdict == DangerRules::WayVerdict::Refused) != (refuses && !spared) ||
                    (verdict == DangerRules::WayVerdict::Clear) != (!part.deadlyLinks && part.goal != Ground::Deadly))
                    Count(r9, "R9 the verdict", seed, i);
            }
            // Q1 (AW38c) on the fold's own links: a quiet way has no deadly link and is not refused, and a way with
            // a link not quiet for the level (level < passableBelow) or an end not quiet is none
            bool linkUnquiet = false;
            for (std::uint32_t const index : priced.links)
                if (DangerRules::LinkDanger const* link = folded.LinkOf(index, side))
                    linkUnquiet = linkUnquiet || level < link->passableBelow;
            bool const quietWay = DangerRules::QuietWay(part);
            if ((quietWay && (part.deadlyLinks || refuses)) ||
                (quietWay && (linkUnquiet || part.start != Ground::Quiet || part.goal != Ground::Quiet)) ||
                (!quietWay && !linkUnquiet && part.start == Ground::Quiet && part.goal == Ground::Quiet))
                Count(q1, "Q1 a quiet way", seed, i);
            quietWays += quietWay;
            unquietWays += !quietWay;
            deadlyAnswers += part.deadlyLinks > 0;
            refused += refuses;
            outOf += part.start == Ground::Deadly && part.deadlyLinks && !refuses;
            clear += !part.deadlyLinks && part.goal != Ground::Deadly;
            deadlyGoals += part.goal == Ground::Deadly;

            // R8 over every level: once a level's way from ground not deadly for it is not refused, no higher level's
            // is (a way out of deadly ground is no such way: at a level for which the start is no longer deadly the
            // same links can be refused)
            bool kept = false;
            bool wasRefused = false;
            for (int up = 1; up <= 80; ++up)
            {
                std::uint8_t const at = static_cast<std::uint8_t>(up);
                RefWay const way = Reference(graph, from, to, side, at, true, false);
                DangerRules::DangerPart const upPart = DangerRules::WayDanger(folded, way.links, start, goal, side, at);
                bool const upRefused = DangerRules::Refuses(upPart);
                if (kept && upRefused)
                    Count(r8, "R8 refused at a higher level", seed, i);
                if (!upRefused && upPart.start != Ground::Deadly)
                {
                    risen += wasRefused && !kept;
                    kept = true;
                }
                wasRefused = wasRefused || upRefused;
            }
        }
    }
    PublishForTest(before);
    std::printf(
        "  %d graphs, %d ways: %d with a deadly link, %d refused, %d out of deadly ground, %d clear, %d to a "
        "deadly goal, %d refused below a level and kept above it\n",
        graphs, ways, deadlyAnswers, refused, outOf, clear, deadlyGoals, risen);
    Check(graphs == CASES && !fold, "the graph's fold: FoldLink over each walk link's line, the same both ways");
    Check(!walks, "WalkLinksOf: a route's walk links are a chain from start to goal with the route's seconds");
    Check(!r1, "R1: a term is never negative, no way is cheaper with it (and the search answers as the reference)");
    Check(!r2, "R2: with no store and with the term off the search answers as today's; the term closes no way");
    Check(!r3, "R3: on ways shorter than DEADLY_LINK_SECONDS a deadly link only when every way has one");
    Check(!r5, "R5: from and to ground not deadly, refused exactly when the answer has a deadly link");
    Check(!r6, "R6: a way to a goal in deadly ground is refused whatever its links");
    Check(!r7, "R7: a way out of deadly ground is not refused unless its goal is deadly");
    Check(!r8, "R8: a way kept at a level is kept at every higher one (from ground not deadly for it)");
    Check(!r9, "R9: Refused exactly when Refuses and not spared, Clear exactly with no deadly link nor goal");
    std::printf("  Q1: %d quiet ways, %d not quiet\n", quietWays, unquietWays);
    Check(!q1 && quietWays > 0 && unquietWays > 0,
          "Q1: on folded links a quiet way has no deadly link and is not refused, and it is quiet exactly when both "
          "ends and every link are quiet for the level");
    Check(deadlyAnswers > 0 && refused > 0 && outOf > 0 && clear > 0 && deadlyGoals > 0 && risen > 0,
          "way cases: deadly answers, refusals, ways out, clear ways, deadly goals and a refusal a level outgrows");
}

// AW47 (AW.37 revised: the route's price counts no fights), each over WAYS generated ways on grids with planted cells:
// R12 passable ground changes no answer: the way and its seconds equal those with every cell passable for the level
// made quiet; R4 a way's seconds are its links' own plus its deadly penalty; R13 the sick bot's measure is unchanged:
// unquietLinks counts each link not quiet for the level, a passable one too, and QuietWay is quiet ends and none
void TestPassableGround()
{
    using DangerRules::Ground;
    DangerRules::Known const* const before = DangerRules::Published();
    Generator g;
    g.state = SEED + 47;
    std::uint32_t const seed = g.state;
    constexpr int WAYS = 10000;
    std::printf("AW47 passable ground: %d generated ways, seed %u\n", WAYS, seed);
    int ways = 0, tries = 0, r12 = 0, r4 = 0, r13 = 0, passableWays = 0, quietened = 0, deadlyWays = 0;
    while (ways < WAYS && tries < 2 * WAYS)
    {
        int const i = tries++;
        TravelGraph graph;
        float const x0 = 25.0f * static_cast<float>(g.Next() % 20) + g.Range(0.0f, 25.0f);
        float const y0 = 25.0f * static_cast<float>(g.Next() % 20) + g.Range(0.0f, 25.0f);
        if (!BuildGrid(graph, g, 5, 4, x0, y0, 80))
            continue;
        int const cxLo = static_cast<int>(std::floor(x0 / DangerRules::CELL_YARDS)) - 1;
        int const cyLo = static_cast<int>(std::floor(y0 / DangerRules::CELL_YARDS)) - 1;
        std::vector<DangerRules::Row> const rows = GenRows(g, cxLo, cxLo + 8, cyLo, cyLo + 6, 35);
        std::uint8_t const side = static_cast<std::uint8_t>(g.Next() % 2);
        std::uint8_t const level = static_cast<std::uint8_t>(1 + g.Next() % 80);
        // A layer passable for the level keeps its place and heights and counts nothing
        std::vector<DangerRules::Row> quietRows = rows;
        bool madeQuiet = false;
        for (DangerRules::Row& row : quietRows)
            if (DangerRules::JudgeGround(row.value.facts, level, DangerRules::HEALTHY) == Ground::Passable)
            {
                row.value.facts = FactsOf(std::vector<Member>{});
                madeQuiet = true;
            }
        quietened += madeQuiet;
        DangerRules::Known const facts = Planted(rows);
        DangerRules::Known const quietFacts = Planted(quietRows);
        DangerRules::Known folded = facts;
        DangerRules::FoldGraph(facts, graph, folded.links);
        folded.graphLinks = graph.LinkCount();
        DangerRules::Known quiet = quietFacts;
        DangerRules::FoldGraph(quietFacts, graph, quiet.links);
        quiet.graphLinks = graph.LinkCount();

        std::uint32_t const nodes = static_cast<std::uint32_t>(graph.NodeCount());
        std::uint32_t const from = g.Next() % nodes;
        std::uint32_t const to = (from + 1 + g.Next() % (nodes - 1)) % nodes;
        TravelGraphNode const& a = graph.GetNode(from);
        TravelGraphNode const& b = graph.GetNode(to);
        DangerRules::Place const start{a.mapId, a.x, a.y, a.z};
        DangerRules::Place const goal{b.mapId, b.x, b.y, b.z};
        PublishForTest(&folded);
        TravelRoute::Result const with = SearchWay(graph, from, to, side, level);
        RefWay const priced = Reference(graph, from, to, side, level, true, false);
        PublishForTest(&quiet);
        TravelRoute::Result const calm = SearchWay(graph, from, to, side, level);
        PublishForTest(before);
        if (!with.ok || !calm.ok || !priced.ok)
            continue;
        ++ways;
        std::vector<std::uint32_t> const links = DangerRules::WalkLinksOf(graph, with.legs);

        // R12: the same way at the same seconds as with the level's passable cells quiet
        if (links != DangerRules::WalkLinksOf(graph, calm.legs) || !Near(with.totalSeconds, calm.totalSeconds))
            Count(r12, "R12 passable ground changed the answer", seed, i);
        // R4: the links' own seconds and the deadly penalty, for the search and the reference
        DangerRules::DangerPart const part = DangerRules::WayDanger(folded, links, start, goal, side, level);
        DangerRules::DangerPart const refPart = DangerRules::WayDanger(folded, priced.links, start, goal, side, level);
        if (!Near(with.totalSeconds, BaseSeconds(graph, links) + part.penaltySeconds) ||
            !Near(priced.seconds, BaseSeconds(graph, priced.links) + refPart.penaltySeconds))
            Count(r4, "R4 a way's seconds", seed, i);
        // R13: every link not quiet for the level counts, a passable one too
        int unquiet = 0;
        bool passable = false;
        for (std::uint32_t const index : links)
            if (DangerRules::LinkDanger const* link = folded.LinkOf(index, side); link && level < link->passableBelow)
            {
                ++unquiet;
                passable = passable || level >= link->deadlyBelow;
            }
        bool const quietEnds = part.start == Ground::Quiet && part.goal == Ground::Quiet;
        if (part.unquietLinks != unquiet || DangerRules::QuietWay(part) != (quietEnds && !unquiet) ||
            (passable && DangerRules::QuietWay(part)))
            Count(r13, "R13 the sick bot's measure", seed, i);
        passableWays += passable;
        deadlyWays += part.deadlyLinks > 0;
    }
    PublishForTest(before);
    std::printf("  %d ways of %d graphs: %d with cells made quiet, %d through passable links, %d with a deadly link\n",
                ways, tries, quietened, passableWays, deadlyWays);
    Check(ways == WAYS && !r12, "R12: passable ground changes no answer (the way and its seconds with it made quiet)");
    Check(ways == WAYS && !r4, "R4: a way's seconds are its links' own plus penaltySeconds");
    Check(ways == WAYS && !r13,
          "R13: unquietLinks counts every link not quiet for the level, a passable one too; QuietWay is quiet ends "
          "and none");
    Check(quietened > 0 && passableWays > 0 && deadlyWays > 0,
          "AW47 cases: cells made quiet, ways through passable links and ways with a deadly link");
}

// R11, the user's case (R2 and R3 in one; batch K2): from S to G on map 0 a long walk through quiet ground, and a
// shortcut behind two portals open to every level, a short walk on map 1 through cells deadly for the level. With the
// store the answer is the long walk with no portal leg; with no store, and under Unpriced, the shortcut
void TestShortcutGenerated()
{
    DangerRules::Known const* const before = DangerRules::Published();
    Generator g;
    g.state = SEED + 3712;
    std::uint32_t const seed = g.state;
    constexpr int CASES = 60;
    std::printf("AW37a shortcut: %d generated graphs, seed %u\n", CASES, seed);
    int built = 0, deadly = 0, r11 = 0;
    auto const portalLegs = [](TravelRoute::Result const& result)
    {
        return std::count_if(
            result.legs.begin(), result.legs.end(), [](TravelRoute::Leg const& leg)
            { return leg.type == TravelRoute::LegType::Portal || leg.type == TravelRoute::LegType::StaticPortal; });
    };
    for (int i = 0; i < CASES; ++i)
    {
        float const x0 = g.Range(-2000.0f, 2000.0f);
        float const y0 = g.Range(-2000.0f, 2000.0f);
        float const across = g.Range(150.0f, 450.0f);  // S to G, more than DIRECT_YARDS
        float const aside = g.Range(200.0f, 800.0f);   // the long walk's detour
        float const x1 = g.Range(-2000.0f, 2000.0f);
        float const y1 = g.Range(-2000.0f, 2000.0f);
        float const shortcut = g.Range(30.0f, 200.0f);  // the walk on map 1
        std::uint8_t const side = static_cast<std::uint8_t>(g.Next() % 2);
        std::uint8_t const level = static_cast<std::uint8_t>(1 + g.Next() % 70);
        bool const guards = g.Next() % 4 == 0;
        // Nodes 1 S, 2 and 3 the detour's corners, 4 G on map 0; 5 and 6 the shortcut's ends on map 1
        struct At
        {
            std::uint32_t map;
            float x;
            float y;
        };
        std::array<At, 6> const at{{{0, x0, y0},
                                    {0, x0 + aside, y0},
                                    {0, x0 + aside, y0 + across},
                                    {0, x0, y0 + across},
                                    {1, x1, y1},
                                    {1, x1, y1 + shortcut}}};
        TravelGraphBuilder builder;
        for (std::uint32_t n = 0; n < at.size(); ++n)
            builder.AddNode(n + 1, "shortcut", at[n].map, at[n].x, at[n].y, 0.0f);
        std::array<std::pair<std::uint32_t, std::uint32_t>, 8> const walks{
            {{1, 2}, {2, 1}, {2, 3}, {3, 2}, {3, 4}, {4, 3}, {5, 6}, {6, 5}}};
        for (auto const& [from, to] : walks)
        {
            TravelGraphBuilder::LinkRow row;
            row.fromId = from;
            row.toId = to;
            row.type = 1;
            row.distance = std::hypot(at[from - 1].x - at[to - 1].x, at[from - 1].y - at[to - 1].y);
            builder.AddLink(row);
        }
        for (auto const& [from, to] : {std::pair{1u, 5u}, std::pair{6u, 4u}})
        {
            TravelGraphBuilder::LinkRow row;  // both sides, no level: open to every level
            row.fromId = from;
            row.toId = to;
            row.type = 2;
            row.object = 1000 + from;
            row.extraCost = 3.0f;
            builder.AddLink(row);
        }
        std::string error;
        TravelGraph graph;
        bool ok = builder.EndLinks(error);
        if (ok)
            for (auto const& [from, to] : walks)
                for (std::uint32_t nr = 0; nr < 2; ++nr)
                {
                    At const& point = at[(nr ? to : from) - 1];
                    builder.AddPoint(from, to, nr, point.map, point.x, point.y, 0.0f);
                }
        if (!ok || !builder.Finish(graph, error))
        {
            std::printf("  shortcut: %s\n", error.c_str());
            continue;
        }
        graph.Publish(0, 0);
        ++built;

        // The cells along the shortcut, deadly for the level: an ordinary creature 6 to 15 levels above, or guards
        std::vector<DangerRules::Row> rows;
        int const cx = static_cast<int>(std::floor(x1 / DangerRules::CELL_YARDS));
        for (int cy = static_cast<int>(std::floor(y1 / DangerRules::CELL_YARDS));
             cy <= static_cast<int>(std::floor((y1 + shortcut) / DangerRules::CELL_YARDS)); ++cy)
            for (std::uint8_t rowSide = 0; rowSide < DangerRules::SIDE_COUNT; ++rowSide)
            {
                Member const member{Rank::Normal,
                                    static_cast<std::uint8_t>(std::min(TOP_LEVEL, level + 6 + int(g.Next() % 10))),
                                    guards};
                rows.push_back(PlantedRow(cx, cy, rowSide, 0, -5, 5, FactsOf({member})));
                rows.back().map = 1;
            }
        DangerRules::Known const facts = Planted(rows);
        DangerRules::Known folded = facts;
        DangerRules::FoldGraph(facts, graph, folded.links);
        folded.graphLinks = graph.LinkCount();
        for (TravelGraphLink const& link : graph.LinksOf(4))
        {
            DangerRules::LinkDanger const* const danger = folded.LinkOf(graph.IndexOfLink(link), side);
            deadly += link.to == 5 && danger && DangerRules::TermOf(*danger, level).deadly;
        }

        double const longWalk = (2.0 * aside + across) / RUN_SPEED;
        PublishForTest(&folded);
        TravelRoute::Result const priced = SearchWay(graph, 0, 3, side, level);
        TravelRoute::Result unpriced;
        {
            DangerRules::Unpriced const scope;
            unpriced = SearchWay(graph, 0, 3, side, level);
        }
        PublishForTest(nullptr);
        TravelRoute::Result const none = SearchWay(graph, 0, 3, side, level);
        if (!priced.ok || portalLegs(priced) || !Near(priced.totalSeconds, longWalk))
            Count(r11, "R11 with the store", seed, i);
        if (!none.ok || portalLegs(none) != 2 || !(none.totalSeconds < longWalk))
            Count(r11, "R11 no store", seed, i);
        if (!unpriced.ok || portalLegs(unpriced) != 2 || !Near(unpriced.totalSeconds, none.totalSeconds))
            Count(r11, "R11 under Unpriced", seed, i);
    }
    PublishForTest(before);
    Check(built == CASES && deadly == CASES,
          "R11 cases: every graph built, its shortcut's walk deadly for the bot's level and side");
    Check(!r11,
          "R11: the store keeps the long walk through quiet ground with no portal leg; with no store and under "
          "Unpriced the shortcut through deadly ground");
}

}  // namespace

// AW14: a caller's row about a candidate it leaves, at most once per candidate and minute
void TestRowDue()
{
    Check(RowDue(0, 1000), "row due: never written, due");
    Check(!RowDue(1000, 1000) && !RowDue(1000, 1000 + TARGET_ROW_SECONDS - 1), "row due: not within the minute");
    Check(RowDue(1000, 1000 + TARGET_ROW_SECONDS) && RowDue(1000, 5000), "row due: due from the minute on");
}

// AW37b, the trigger `way danger` (INTERFACE.md §4.8). W1: over generated trips and their routes (a held trip, its
// request waited for or applied, replans with a new request id, a next trip), a route applied is judged exactly once
// and a trip with no new route is never judged again. W2: a refusal's effects run record, row, end, and after the
// record's note (under RECORD_WORD, the cause table's goal row) the record refuses the goal's place as the status
// ends. W3: a spared trip and a way out of deadly ground to a goal that is not deadly are never ended
void TestWayTrigger()
{
    using DangerRules::Ground;
    using DangerRules::WayEffect;
    using DangerRules::WayVerdict;
    Generator g;
    g.state = SEED ^ 0x37b;
    int w1 = 0;
    int applied = 0;
    constexpr int TRIPS = 400;
    DangerRules::JudgedPair last;
    std::uint32_t tripId = 0;
    std::uint32_t requestId = 0;
    for (int t = 0; t < TRIPS; ++t)
    {
        ++tripId;
        int const routes = 1 + static_cast<int>(g.Next() % 3);  // the first route and its replans
        for (int r = 0; r < routes; ++r)
        {
            ++requestId;
            int judged = 0;
            bool heldApplied = false;
            int const ticks = 2 + static_cast<int>(g.Next() % 8);
            int const waitTicks = static_cast<int>(g.Next() % 3);
            for (int k = 0; k < ticks; ++k)
            {
                bool const held = g.Next() % 10 != 0;
                bool const waiting = k < waitTicks;
                bool const hasLegs = !waiting;
                heldApplied = heldApplied || (held && !waiting);
                if (DangerRules::WayDue(held, waiting, hasLegs, tripId, requestId, last))
                {
                    ++judged;
                    w1 += waiting || !hasLegs || !held;
                    last = {tripId, requestId};
                }
            }
            w1 += judged != (heldApplied ? 1 : 0);
            applied += heldApplied;
        }
    }
    // a fixed run: the first applied tick judges, the same pair never again, a replan's new request again
    DangerRules::JudgedPair fixed;
    bool const first = DangerRules::WayDue(true, false, true, 5, 9, fixed);
    fixed = {5, 9};
    bool const again = DangerRules::WayDue(true, false, true, 5, 9, fixed);
    bool const replan = DangerRules::WayDue(true, false, true, 5, 10, fixed);
    bool const waiting = DangerRules::WayDue(true, true, false, 5, 10, fixed);
    bool const none = DangerRules::WayDue(false, false, true, 6, 11, fixed);
    bool const noLegs = DangerRules::WayDue(true, false, false, 6, 11, fixed);
    Check(!w1 && applied > TRIPS && first && !again && replan && !waiting && !none && !noLegs,
          "W1: a route applied to a held trip is judged once; no new route, no judgement");

    // W2: the order of the effects per verdict, and the record's answer at the end
    DangerRules::WayEffects const refused = DangerRules::EffectsOf(WayVerdict::Refused);
    DangerRules::WayEffects const least = DangerRules::EffectsOf(WayVerdict::LeastDeadly);
    DangerRules::WayEffects const clear = DangerRules::EffectsOf(WayVerdict::Clear);
    bool const order = refused.count == 3 && refused.order[0] == WayEffect::Record &&
                       refused.order[1] == WayEffect::Row && refused.order[2] == WayEffect::End && least.count == 1 &&
                       least.order[0] == WayEffect::Row && clear.count == 0;
    bool const words = !std::strcmp(DangerRules::WayChoice(WayVerdict::Refused), "refused") &&
                       !std::strcmp(DangerRules::WayChoice(WayVerdict::LeastDeadly), "least_deadly") &&
                       DangerRules::WayChoice(WayVerdict::Clear) == nullptr &&
                       !std::strcmp(DangerRules::END_SOURCE, "abort:danger");
    FailedAttempts::CauseRow const* const row = FailedAttempts::FindCause(DangerRules::RECORD_WORD);
    int w2 = 0;
    for (int i = 0; i < 200; ++i)
    {
        FailedAttempts::Record record;
        FailedAttempts::Failure failure;
        failure.goal = {0, g.Range(-9000.0f, 3000.0f), g.Range(-6000.0f, 2000.0f), g.Range(0.0f, 150.0f)};
        failure.spot = {0, failure.goal.X + g.Range(300.0f, 3000.0f), failure.goal.Y, failure.goal.Z};
        std::uint32_t const now = 1000 + g.Next() % 100000;
        bool refusedAtEnd = false;
        bool openBefore = false;
        for (std::uint8_t e = 0; e < refused.count; ++e)
            if (refused.order[e] == WayEffect::Record)
                FailedAttempts::NoteFailure(record, DangerRules::RECORD_WORD, failure, now, 600000);
            else if (refused.order[e] == WayEffect::End)
                refusedAtEnd = FailedAttempts::IsPlaceRefused(record, failure.goal, now + 50) == "trip_deaths";
            else
                openBefore = FailedAttempts::IsPlaceRefused(record, failure.goal, now).empty();
        w2 += !refusedAtEnd || openBefore;
    }
    Check(order && words, "W2: a refusal writes the record, then its row, then ends; a least deadly way only a row");
    Check(row && row->target == FailedAttempts::Target::Goal && !w2,
          "W2: after a refusal's note the record refuses the goal's place under trip_deaths");

    // W3: generated parts; a spared trip, or a way out of deadly ground to a goal that is not deadly, has no end,
    // and every refused way of the bot's own trip ends
    int w3 = 0;
    for (int i = 0; i < 2000; ++i)
    {
        DangerRules::DangerPart part;
        part.start = static_cast<Ground>(g.Next() % 3);
        part.goal = static_cast<Ground>(g.Next() % 3);
        part.deadlyLinks = static_cast<std::uint16_t>(g.Next() % 4);
        part.deadlyYards = part.deadlyLinks ? g.Range(10.0f, 3000.0f) : 0.0f;
        for (bool const spared : {false, true})
        {
            DangerRules::WayEffects const effects = DangerRules::EffectsOf(DangerRules::JudgeWay(part, spared));
            bool ends = false;
            for (std::uint8_t e = 0; e < effects.count; ++e)
                ends = ends || effects.order[e] == WayEffect::End;
            bool const out = part.start == Ground::Deadly && part.goal != Ground::Deadly;
            w3 += ends && (spared || out);
            w3 += !ends && !spared && DangerRules::Refuses(part);
        }
    }
    Check(!w3, "W3: a GM's order and a way out of deadly ground to a goal not deadly are never ended");
}

// AW38b: the leaving's judgement at the rise and its effects (INTERFACE.md §3.6, V1, V5 and V7 as far as the effects of
// a Leave reach; LeaveStep's V2 to V7 follow with it)
void TestLeave()
{
    struct Named
    {
        LeaveFacts facts;
        LeaveCause cause;
        char const* what;
    };
    Named const NAMED[] = {
        {{Ground::Deadly, 1, false, false, false}, LeaveCause::Ground, "V1: deadly ground at the first death leaves"},
        {{Ground::Deadly, 1, true, false, false}, LeaveCause::Ground, "V1: a sick bot in deadly ground leaves too"},
        {{Ground::Quiet, 2, false, false, false},
         LeaveCause::Stay,
         "V1: the second death in a row stays (AW55, AW.36: careful first)"},
        {{Ground::Quiet, 3, false, false, false}, LeaveCause::Row, "V1: the third death in a row leaves"},
        {{Ground::Deadly, 2, false, false, false},
         LeaveCause::Ground,
         "V1: AW.24 rule 1: deadly ground leaves at once"},
        {{Ground::Passable, 4, false, false, false}, LeaveCause::Row, "V1: a longer row leaves"},
        {{Ground::Passable, 1, false, false, false}, LeaveCause::Stay, "V1: passable ground at the first death stays"},
        {{Ground::Quiet, 1, true, false, false}, LeaveCause::Stay, "V1: quiet ground at the first death stays"},
        {{Ground::Deadly, 3, false, true, false}, LeaveCause::Stay, "V1: a player's bot stays"},
        {{Ground::Deadly, 3, false, false, true}, LeaveCause::Stay, "V1: a battleground stays"},
    };
    for (Named const& n : NAMED)
        Check(LeaveAtRise(n.facts) == n.cause, n.what);

    Generator g;
    g.state = SEED ^ 0x38b;
    int v1 = 0;
    int why = 0;
    int left = 0;
    constexpr int CASES = INVARIANT_CASES;
    for (int i = 0; i < CASES; ++i)
    {
        LeaveFacts facts;
        facts.ground = static_cast<Ground>(g.Next() % 3);
        facts.deathsInRow = 1 + g.Next() % 5;
        facts.sick = g.Next() % 2 != 0;
        facts.ownedByPlayer = g.Next() % 6 == 0;
        facts.inBattleground = g.Next() % 6 == 0;
        LeaveCause const cause = LeaveAtRise(facts);
        bool const leaves = !facts.ownedByPlayer && !facts.inBattleground &&
                            (facts.ground == Ground::Deadly || facts.deathsInRow >= LEAVE_ROW_AT);
        v1 += (cause != LeaveCause::Stay) != leaves;
        why += cause == LeaveCause::Ground && facts.ground != Ground::Deadly;
        why += cause == LeaveCause::Row && facts.ground == Ground::Deadly;
        left += leaves;
    }
    std::printf("AW55 invariant V1 leave-at-third: %d cases, %d counterexamples\n", CASES, v1 + why);
    Check(!v1, "V1: Leave exactly for a bot no player's, in no battleground, in deadly ground or at the third death");
    Check(!why, "V1: the reason is the ground where it is deadly, else the row");
    Check(left > CASES / 4 && left < CASES - CASES / 4, "V1: the draws leave and stay both");

    // Every combination of the effects' facts: the goal once, the row once, the end last and only for a bot not sick
    int v5 = 0;
    int v7 = 0;
    int once = 0;
    for (LeaveCause const cause : {LeaveCause::Stay, LeaveCause::Ground, LeaveCause::Row})
        for (int bits = 0; bits < 8; ++bits)
        {
            bool const sick = (bits & 1) != 0;
            bool const tripHeld = (bits & 2) != 0;
            bool const sickEndRecords = (bits & 4) != 0;
            LeaveEffects const effects = LeaveEffectsOf(cause, sick, tripHeld, sickEndRecords);
            int records = 0;
            int rows = 0;
            int ends = 0;
            int recordAt = -1;
            int endAt = -1;
            for (std::uint8_t e = 0; e < effects.count; ++e)
            {
                records += effects.order[e] == LeaveEffect::Record;
                rows += effects.order[e] == LeaveEffect::Row;
                if (effects.order[e] == LeaveEffect::Record)
                    recordAt = e;
                if (effects.order[e] == LeaveEffect::End)
                {
                    ++ends;
                    endAt = e;
                }
            }
            if (cause == LeaveCause::Stay)
            {
                once += effects.count != 0;
                continue;
            }
            v5 += sick && ends;
            v5 += !sick && ends != 1;
            v7 += endAt >= 0 && endAt != effects.count - 1;
            v7 += recordAt >= 0 && endAt >= 0 && recordAt > endAt;
            int const sickEndWrites = sick && tripHeld && sickEndRecords;
            once += records + sickEndWrites != (tripHeld ? 1 : 0);
            once += rows != 1;
        }
    Check(!v5, "V5: a sick bot's leaving ends no status; any other's ends it once");
    Check(!v7, "V7: the goal is in the record before the status ends, and the end comes last");
    Check(!once, "the goal is recorded once with the sick end's own entry, one row per Leave, nothing at Stay");
    Check(std::string_view(LeaveWord(LeaveCause::Ground)) == "ground" &&
              std::string_view(LeaveWord(LeaveCause::Row)) == "row",
          "the leave row's reasons");
}

// LeaveStep: V2 to V6 over generated leavings. Each run starts at the rise (the leaving's first step comes after it)
// and steps one second at a time with every other fact drawn anew; the caller's counts follow the answers as the
// action keeps them (a Hearth is a begun cast, a Wait a second of waiting, a Walk that ends without letting go a
// failed walk)
// World PvP WP68: a leaving because of a player lets go when it is clear of the player and at its bound, whatever the
// ground; the facts it brings change nothing for a rise's
void TestLeavePlayerStep()
{
    auto const check = [](bool ok, std::string const& what) { Check(ok, what.c_str()); };
    LeaveStepFacts away;
    away.cause = LeaveCause::Player;
    away.placeKnown = true;
    away.riseYards = 400.0f;
    away.sinceRiseSeconds = LEAVE_PLAYER_BOUND_SECONDS - 1;
    for (Ground const ground : {Ground::Quiet, Ground::Passable, Ground::Deadly})
        for (bool const shortened : {false, true})
        {
            std::string const at =
                std::string(shortened ? " shortened" : "") + " on ground " + std::to_string(static_cast<int>(ground));
            LeaveStepFacts facts = away;
            facts.ground = ground;
            facts.shortened = shortened;
            facts.hearthReady = true;
            facts.sinceRiseSeconds = LEAVE_PLAYER_BOUND_SECONDS / (shortened ? LEAVE_PLAYER_SHORT : 1) - 1;
            check(LeaveStep(facts).act == LeaveAct::Walk, "player: it walks on until it is clear, no stone" + at);
            facts.recovering = true;
            check(LeaveStep(facts).act == LeaveAct::Yield, "player: a recovery comes first" + at);
            facts.cannotHold = true;
            check(LeaveStep(facts).act == LeaveAct::Walk, "player: ... while it can hold its place" + at);
            facts.placeKnown = false;
            facts.waitSeconds = LEAVE_WAIT_SECONDS;
            check(LeaveStep(facts).act == LeaveAct::Wait, "player: nowhere to walk to: the wait, to the bound" + at);
            facts.clear = true;
            LeaveAnswer const clear = LeaveStep(facts);
            check(clear.act == LeaveAct::Done && clear.end == LeaveEnd::Clear, "player: clear lets go" + at);
            facts.clear = false;
            facts.otherMap = true;
            LeaveAnswer const elsewhere = LeaveStep(facts);
            check(elsewhere.act == LeaveAct::Done && elsewhere.end == LeaveEnd::Away,
                  "player: another map lets go" + at);
            facts.otherMap = false;
            ++facts.sinceRiseSeconds;
            LeaveAnswer const bound = LeaveStep(facts);
            check(bound.act == LeaveAct::Done && bound.end == LeaveEnd::Bound, "player: the bound" + at);
            facts.taken = true;
            LeaveAnswer const taken = LeaveStep(facts);
            check(taken.act == LeaveAct::Done && taken.end == LeaveEnd::Taken, "player: taken ends it first" + at);
        }

    Generator g;
    g.state = SEED ^ 0x68;
    int changed = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        LeaveStepFacts f;
        f.cause = g.Next() % 2 ? LeaveCause::Ground : LeaveCause::Row;
        f.ground = static_cast<Ground>(g.Next() % 3);
        f.riseYards = static_cast<float>(g.Next() % 300);
        f.sinceRiseSeconds = g.Next() % (LEAVE_BOUND_SECONDS + 50);
        f.hearthReady = g.Next() % 2 != 0;
        f.hearthCasts = g.Next() % 4;
        f.recovering = g.Next() % 2 != 0;
        f.placeKnown = g.Next() % 2 != 0;
        f.walkFailed = g.Next() % 2 != 0;
        f.waitSeconds = g.Next() % (LEAVE_WAIT_SECONDS + 50);
        LeaveAnswer const before = LeaveStep(f);
        f.clear = true;
        f.shortened = true;
        LeaveAnswer const after = LeaveStep(f);
        changed += before.act != after.act || before.end != after.end || after.end == LeaveEnd::Clear;
    }
    Check(!changed, "player: a rise's leaving reads none of it");
    Check(
        std::string(LeaveWord(LeaveCause::Player)) == "player" && std::string(LeaveEndWord(LeaveEnd::Clear)) == "clear",
        "player: the rows' words");
}

void TestLeaveStep()
{
    struct Named
    {
        LeaveStepFacts facts;
        LeaveAct act;
        LeaveEnd end;
        char const* what;
    };
    auto facts = [](Ground ground, float yards, bool ready, std::uint32_t casts, bool recovering, bool place,
                    bool failed, std::uint32_t wait, std::uint32_t since)
    {
        LeaveStepFacts f;
        f.ground = ground;
        f.riseYards = yards;
        f.hearthReady = ready;
        f.hearthCasts = casts;
        f.recovering = recovering;
        f.placeKnown = place;
        f.walkFailed = failed;
        f.waitSeconds = wait;
        f.sinceRiseSeconds = since;
        return f;
    };
    LeaveStepFacts taken = facts(Ground::Deadly, 0, true, 0, false, true, false, 0, 5);
    taken.taken = true;
    LeaveStepFacts otherMap = facts(Ground::Passable, 0, false, 0, false, true, false, 0, 30);
    otherMap.otherMap = true;
    // AW55, AW46's cause A: the walk arrived at its place (within LEAVE_ARRIVED_YARDS) 149 yd from the rise (Loboothe:
    // node 151.1 yd off, arrived at 149.3; Calen: 152.6, 147.7)
    LeaveStepFacts arrived = facts(Ground::Passable, 149.0f, false, 0, false, true, true, 0, 90);
    arrived.walkArrived = true;
    LeaveStepFacts arrivedDeadly = arrived;
    arrivedDeadly.ground = Ground::Deadly;
    LeaveStepFacts shortOfIt = arrived;
    shortOfIt.walkArrived = false;
    // AW55, AW46's cause B: the stone due under the global cooldown (a druid's Rejuvenation just cast) or another cast
    LeaveStepFacts blocked = facts(Ground::Deadly, 0, true, 0, false, true, false, 0, 8);
    blocked.castBlocked = true;
    LeaveStepFacts blockedSpent = blocked;
    blockedSpent.hearthCasts = LEAVE_HEARTH_TRIES;
    Named const NAMED[] = {
        {facts(Ground::Quiet, 0, true, 0, true, true, false, 0, 5), LeaveAct::Done, LeaveEnd::Quiet,
         "V4: quiet ground lets go at once, by the rise too"},
        {facts(Ground::Passable, 160, false, 0, true, true, false, 0, 40), LeaveAct::Done, LeaveEnd::Away,
         "line 1: passable ground away from the rise lets go"},
        {otherMap, LeaveAct::Done, LeaveEnd::Away, "line 1: another map (the hearth's end) lets go"},
        {facts(Ground::Deadly, 400, true, 0, false, true, false, 0, 40), LeaveAct::Hearth, LeaveEnd::None,
         "line 1: deadly ground far from the rise still holds"},
        {facts(Ground::Passable, 20, true, 0, false, true, false, 0, LEAVE_BOUND_SECONDS), LeaveAct::Done,
         LeaveEnd::Bound, "line 2: the bound"},
        {facts(Ground::Deadly, 0, true, 1, true, true, false, 0, 8), LeaveAct::Hearth, LeaveEnd::None,
         "line 3: the hearthstone out of deadly ground before the recovery"},
        {facts(Ground::Deadly, 0, true, LEAVE_HEARTH_TRIES, true, true, false, 0, 30), LeaveAct::Yield, LeaveEnd::None,
         "line 3: no third cast; the recovery"},
        {facts(Ground::Passable, 0, true, 0, false, true, false, 0, 8), LeaveAct::Walk, LeaveEnd::None,
         "line 3: no hearthstone out of passable ground: the walk"},
        {facts(Ground::Deadly, 0, false, 0, true, true, false, 0, 8), LeaveAct::Yield, LeaveEnd::None,
         "line 4: the stone on cooldown: the recovery first"},
        {facts(Ground::Deadly, 0, false, 0, false, true, false, 0, 70), LeaveAct::Walk, LeaveEnd::None,
         "line 5: recovered, the walk"},
        {facts(Ground::Deadly, 0, false, 0, false, true, true, 0, 90), LeaveAct::Wait, LeaveEnd::None,
         "line 6: the walk failed: the wait"},
        {facts(Ground::Passable, 0, false, 0, false, false, false, 10, 90), LeaveAct::Wait, LeaveEnd::None,
         "line 6: no place: the wait"},
        {facts(Ground::Deadly, 0, false, 0, false, false, false, LEAVE_WAIT_SECONDS, 400), LeaveAct::Done,
         LeaveEnd::WaitEnded, "line 6: the wait's end says so"},
        {taken, LeaveAct::Done, LeaveEnd::Taken, "a player who takes the bot ends the leaving"},
        {arrived, LeaveAct::Done, LeaveEnd::Away, "AW55 A: a walk arrived at its place 149 yd from the rise is away"},
        {arrivedDeadly, LeaveAct::Wait, LeaveEnd::None, "AW55 A: arrived in deadly ground it stays a failed walk"},
        {shortOfIt, LeaveAct::Wait, LeaveEnd::None, "AW55 A: a walk that ended short of its place is a failed walk"},
        {blocked, LeaveAct::Hold, LeaveEnd::None, "AW55 B: the stone under the cooldown or a cast: the tick is held"},
        {blockedSpent, LeaveAct::Walk, LeaveEnd::None, "AW55 B: no hold once the tries are spent: the walk"},
    };
    for (Named const& n : NAMED)
    {
        LeaveAnswer const answer = LeaveStep(n.facts);
        Check(answer.act == n.act && answer.end == n.end, n.what);
    }

    Generator g;
    g.state = SEED ^ 0x38bb;
    int v2 = 0;
    int v3 = 0;
    int v4 = 0;
    int v6 = 0;
    int arrivals = 0;
    int holds = 0;
    int ends[6] = {};
    int acts[6] = {};
    constexpr int RUNS = INVARIANT_CASES;
    for (int run = 0; run < RUNS; ++run)
    {
        // A run's world: how often the ground is each kind, how often the bot is taken, whether a place is known
        std::uint32_t const deadlyShare = g.Next() % 101;
        std::uint32_t const quietShare = g.Next() % 4;  // in hundreds of a percent per step: rare, so runs last
        bool const place = g.Next() % 2 != 0;
        std::uint32_t const startSeconds = g.Next() % 20;
        std::uint32_t casts = 0;
        std::uint32_t wait = 0;
        bool failed = false;
        bool arrived = false;
        bool done = false;
        std::uint32_t steps = 0;
        for (std::uint32_t since = startSeconds; since <= LEAVE_BOUND_SECONDS + 1; ++since)
        {
            ++steps;
            LeaveStepFacts f;
            std::uint32_t const draw = g.Next() % 10000;
            f.ground = draw < quietShare              ? Ground::Quiet
                       : g.Next() % 100 < deadlyShare ? Ground::Deadly
                                                      : Ground::Passable;
            f.sinceRiseSeconds = since;
            f.riseYards = static_cast<float>(g.Next() % 100) * (g.Next() % 50 == 0 ? 4.0f : 1.0f);
            f.otherMap = g.Next() % 500 == 0;
            f.hearthReady = g.Next() % 3 != 0;
            f.hearthCasts = casts;
            f.recovering = since < 60 && g.Next() % 2 != 0;
            f.placeKnown = place;
            f.walkFailed = failed;
            f.walkArrived = arrived;
            f.castBlocked = g.Next() % 4 == 0;
            f.waitSeconds = wait;
            f.taken = g.Next() % 20000 == 0;
            LeaveAnswer const answer = LeaveStep(f);
            ++acts[static_cast<int>(answer.act)];
            v4 += f.ground == Ground::Quiet && answer.act != LeaveAct::Done;
            v6 += answer.act == LeaveAct::Hearth && !(f.hearthReady && f.ground == Ground::Deadly && !f.castBlocked);
            // AW55 B: a hold only where the stone is due and a try would be refused; it counts no try (below)
            v6 += answer.act == LeaveAct::Hold &&
                  !(f.hearthReady && f.ground == Ground::Deadly && f.castBlocked && f.hearthCasts < LEAVE_HEARTH_TRIES);
            // AW55 A: an arrived walk in ground the bot survives lets go as away (unless taken or quiet first)
            bool const arrivedAway = f.walkFailed && f.walkArrived && f.ground == Ground::Passable && !f.taken;
            v6 += arrivedAway && !(answer.act == LeaveAct::Done && answer.end == LeaveEnd::Away);
            arrivals += arrivedAway;
            holds += answer.act == LeaveAct::Hold;
            v6 += answer.act == LeaveAct::Walk && !(f.placeKnown && !f.walkFailed);
            if (answer.act == LeaveAct::Done)
            {
                ++ends[static_cast<int>(answer.end)];
                bool const letGo = answer.end == LeaveEnd::Quiet || answer.end == LeaveEnd::Away;
                v3 += letGo && f.ground == Ground::Deadly;
                v3 += !letGo && answer.end != LeaveEnd::Bound && answer.end != LeaveEnd::WaitEnded &&
                      answer.end != LeaveEnd::Taken;
                done = true;
                break;
            }
            if (answer.act == LeaveAct::Hearth)
                ++casts;
            else if (answer.act == LeaveAct::Wait)
                ++wait;
            else if (answer.act == LeaveAct::Walk)
            {
                // The trip ends some steps later without letting go, at its place or short of it (line 1 decides)
                failed = g.Next() % 400 == 0;
                arrived = failed && g.Next() % 2 == 0;
            }
            v2 += casts > LEAVE_HEARTH_TRIES;
            v2 += wait > LEAVE_WAIT_SECONDS;
        }
        v2 += !done;
        v2 += steps > LEAVE_BOUND_SECONDS + 1;
    }
    Check(!v2, "V2: every leaving ends within the bound plus one step, at most two casts and the wait's seconds");
    Check(!v3, "V3: let go as quiet or away only out of deadly ground; every other end is bound, wait_ended, taken");
    Check(!v4, "V4: never held in quiet ground");
    std::printf("AW55 invariant leave-step (V2 to V6, A, B): %d runs, %d counterexamples, %d arrivals, %d holds\n",
                RUNS, v2 + v3 + v4 + v6, arrivals, holds);
    Check(!v6,
          "V6: Hearth only ready, unblocked and in deadly ground, Hold only blocked, Walk only to a known place "
          "whose walk has not failed; an arrived walk out of deadly ground is away");
    Check(arrivals > 0 && holds > 0, "AW55: the draws reach arrived walks and held tries");
    Check(ends[static_cast<int>(LeaveEnd::Quiet)] && ends[static_cast<int>(LeaveEnd::Away)] &&
              ends[static_cast<int>(LeaveEnd::Bound)] && ends[static_cast<int>(LeaveEnd::WaitEnded)],
          "the draws reach quiet, away, the bound and the wait's end");
    Check(acts[static_cast<int>(LeaveAct::Hearth)] && acts[static_cast<int>(LeaveAct::Yield)] &&
              acts[static_cast<int>(LeaveAct::Walk)] && acts[static_cast<int>(LeaveAct::Wait)] &&
              acts[static_cast<int>(LeaveAct::Hold)],
          "the draws reach every step");
    // V5 holds by construction: LeaveEffectsOf starts no leaving for a sick bot (no End, so no state: TestLeave)
    Check(std::string_view(LeaveEndWord(LeaveEnd::WaitEnded)) == "wait_ended" &&
              std::string_view(LeaveActWord(LeaveAct::Hearth)) == "hearth" &&
              std::string_view(LeaveActWord(LeaveAct::Hold)) == "hold",
          "the step rows' words");
}

// The leaving's walk is the trip to its place, not any trip while the leaving lasts (AW38b review, N2: after a failed
// walk a trip the planner starts is the bot's own, judged by the way and not named `leave`)
void TestLeaveWalk()
{
    Check(IsLeaveWalk(true, 0, -400.0f, 120.0f, 0, -400.0f, 120.0f), "the walk begun, the trip to its place: leave");
    Check(IsLeaveWalk(true, 0, -400.0f, 120.0f, 0, -400.5f, 120.5f), "within the reach of the place: leave");
    Check(!IsLeaveWalk(false, 0, -400.0f, 120.0f, 0, -400.0f, 120.0f), "no walk begun: no leave trip");
    Check(!IsLeaveWalk(true, 0, -400.0f, 120.0f, 0, -900.0f, -500.0f),
          "a trip elsewhere after the walk: the bot's own");
    Check(!IsLeaveWalk(true, 0, -400.0f, 120.0f, 1, -400.0f, 120.0f), "the same spot on another map: the bot's own");
    Check(!IsLeaveWalk(true, 0, -400.0f, 120.0f, 0, -400.0f, 120.0f + 2.0f * LEAVE_TRIP_YARDS),
          "just beyond the reach: the bot's own");
    // AS33 (AS32 fault 4): a death drops the leave's walk while it is walked, and after the leaving's `done` the same
    // trip (the walk goes on to its place, ASL1); another trip or none is not dropped
    Check(TripDeathDrops(41, true, 0) == 41, "death drop: the leave's walk under way is dropped");
    Check(TripDeathDrops(41, false, 41) == 41, "death drop: the leave's walk after its done is dropped too");
    Check(TripDeathDrops(52, false, 41) == 0, "death drop: another trip after a done is the bot's own: kept");
    Check(TripDeathDrops(0, false, 41) == 0 && TripDeathDrops(0, true, 0) == 0, "death drop: no trip, none dropped");
    Check(TripDeathDrops(52, false, 0) == 0, "death drop: no leave at all: none dropped");
}

// AS33 (AS32 fault 6): the points a corpse walk MoveTo refused tries, and what counts as a way to the corpse
void TestCorpseNear()
{
    Spot const corpse = CorpseNearPoint(10.0f, -1940.0f, 160.0f, -1700.0f, 0);
    Check(corpse.x == 10.0f && corpse.y == -1940.0f, "corpse near: the first point is the corpse");
    for (std::uint32_t n = 1; n < CORPSE_NEAR_POINTS; ++n)
    {
        Spot const at = CorpseNearPoint(10.0f, -1940.0f, 160.0f, -1700.0f, n);
        float const fromCorpse = PlanarDistance(at.x, at.y, 10.0f, -1940.0f);
        Check(std::fabs(fromCorpse - CORPSE_NEAR_STEP_YARDS * static_cast<float>(n)) < 0.01f,
              "corpse near: each point a step further from the corpse");
        Check(std::fabs(fromCorpse + PlanarDistance(at.x, at.y, 160.0f, -1700.0f) -
                        PlanarDistance(10.0f, -1940.0f, 160.0f, -1700.0f)) < 0.01f,
              "corpse near: on the line to the ghost");
        Check(fromCorpse <= CORPSE_NEAR_YARDS, "corpse near: within the reclaim's reach");
    }
    Spot const past = CorpseNearPoint(0.0f, 0.0f, 4.0f, 0.0f, 3);
    Check(past.x == 4.0f && past.y == 0.0f, "corpse near: never past the ghost");
    Spot const here = CorpseNearPoint(5.0f, 5.0f, 5.0f, 5.0f, 2);
    Check(here.x == 5.0f && here.y == 5.0f, "corpse near: a ghost at the corpse keeps the corpse");
    Check(ReachesCorpse(true, 0.0f) && ReachesCorpse(true, CORPSE_NEAR_YARDS), "corpse near: a path to it reaches");
    Check(!ReachesCorpse(true, CORPSE_NEAR_YARDS + 0.5f), "corpse near: a path ending beyond the reach does not");
    Check(!ReachesCorpse(false, 0.0f), "corpse near: no path, no way");
}

// AW55: care after a death, leaving at the third (INTERFACE.md §3.5, §3.6, §3.9 part 5; AW.36, AW.41). Each unit
// its own seed; each invariant over INVARIANT_CASES generated cases
void ReportAw55(char const* name, int cases, int counterexamples, std::uint32_t seed)
{
    std::printf("AW55 invariant %s: %d cases, %d counterexamples (seed %u)\n", name, cases, counterexamples, seed);
    Check(cases >= INVARIANT_CASES && counterexamples == 0, name);
}

// The rise's one line (AW.41): W x sqrt(RISE_HEALTH_PCT / 100 - RESERVE), the bot's own worth, for every way
void TestAw55RiseLine()
{
    auto near = [](double worth)
    {
        double const exact = 1000.0 * worth * std::sqrt(RISE_HEALTH_PCT / 100.0 - RESERVE);
        return std::fabs(static_cast<double>(RiseLine(worth)) - exact) <= 1.0;
    };
    Check(near(STRENGTH.otherPlayer) && near(WORTH_START) && near(WORTH_FLOOR) && near(WORTH_TOP) &&
              RiseLine(STRENGTH.otherPlayer) / 10 == 102 && RiseLine(WORTH_START) / 10 == 81 &&
              RiseLine(WORTH_FLOOR) / 10 == 51,
          "AW55 rise line: 1.02 at 2.5, 0.82 at the start 2.0, 0.51 at the floor");
    Check(TakeableAtRise(OneTakeable(), WORTH_START) && CreatureStrength(Rank::Normal, 0) > RiseLine(WORTH_START) &&
              CreatureStrength(Rank::Normal, 0) <= RiseLine(STRENGTH.otherPlayer),
          "AW55 rise line: one creature two below at the start worth; one of its level only from 2.5");

    std::uint32_t const seed = SEED ^ 0x55a1;
    Generator generator;
    generator.state = seed;
    int bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        double const worth =
            static_cast<double>(generator.Range(static_cast<float>(WORTH_FLOOR), static_cast<float>(WORTH_TOP)));
        double const more = worth + static_cast<double>(generator.Range(0.0f, static_cast<float>(WORTH_TOP - worth)));
        PointAnswer const answer = RandomAnswer(generator);
        bool const takes = TakeableAtRise(answer, worth);
        bad += takes != (answer.inView && answer.reaching > 0 && answer.weight <= RiseLine(worth));
        bad += !near(worth) || RiseLine(more) < RiseLine(worth);
        bad += takes && !TakeableAtRise(answer, more);
        // RisesAt: clear in view at once, else within the line after the wait only
        bad += RisesAt(answer, false, worth) != (answer.inView && answer.clear);
        bad += RisesAt(answer, true, worth) != (answer.inView && (answer.clear || takes));
    }
    ReportAw55("rise-line: takeable exactly within W sqrt(0.5 - RESERVE), growing with W", INVARIANT_CASES, bad, seed);

    // The rule of the dead: a rise after the wait (reached_one, reached_holds) only at the point and within the line
    // at the facts' worth; the word by ClosedRise alone; the same facts at a higher worth rise too (the worth is the
    // line's only input; the lines before 7 do not read it)
    bad = 0;
    int reached = 0;
    int holds = 0;
    int draws = 0;
    while (reached < INVARIANT_CASES && draws < 400 * INVARIANT_CASES)
    {
        ++draws;
        DeadFacts facts = RandomDeadFacts(generator);
        TowardRise(facts, generator);
        facts.worth =
            static_cast<double>(generator.Range(static_cast<float>(WORTH_FLOOR), static_cast<float>(WORTH_TOP)));
        // Half the draws past the wait at the point, where line 8's rise is decided
        if (generator.Next() % 2)
        {
            facts.unclearSeconds = UNCLEAR_WAIT_SECONDS + generator.Next() % UNCLEAR_WAIT_SECONDS;
            facts.atBest = true;
        }
        DeadStep const step = NextOfDead(facts);
        if (step.act != DeadAct::Rise ||
            (step.reason != DeadReason::ReachedOne && step.reason != DeadReason::ReachedHolds))
            continue;
        ++reached;
        holds += step.reason == DeadReason::ReachedHolds;
        bad += !(facts.atBest && facts.best.found && RisesAt(facts.best.answer, true, facts.worth));
        bad += (step.reason == DeadReason::ReachedHolds) != ClosedRise(facts);
        DeadFacts higher = facts;
        higher.worth = WORTH_TOP;
        bad += NextOfDead(higher).act != DeadAct::Rise;
    }
    std::printf("AW55 reading: rise-dead %d draws, %d rises after the wait, %d reached_holds\n", draws, reached, holds);
    Check(holds > 0 && holds < reached, "AW55 rise-dead: the draws rise on open and closed ways");
    ReportAw55("rise-dead: a rise after the wait within the line, the word by the way, a higher worth rises too",
               reached, bad, seed);
}

// The row at the death's place (§3.5) and the leave at the third (AW.36); AW.24 rule 1 unchanged
void TestAw55Row()
{
    // AW49's reading: the rise lies about 31 yd from the corpse. A next death 10 yd from the last one and 35 yd from
    // the rise is in the row; one 35 yd from the last death and 10 yd from the rise beyond 40 yd of it is not
    RowDeath near;
    near.rose = true;
    near.sinceRiseSeconds = 60;
    near.sameMap = true;
    near.deathYards = 10.0f;
    RowDeath far = near;
    far.deathYards = ROW_YARDS + 1.0f;
    RowDeath unplaced = near;
    unplaced.sameMap = false;  // a bot risen without a death since the login (dead at login): no place
    Check(RowAfterDeath(1, near) == 2 && RowAfterDeath(2, near) == 3 && RowAfterDeath(2, far) == 1 &&
              RowAfterDeath(1, unplaced) == 1,
          "AW55 row: anchored at the last death's place; no place, no row");
    LeaveFacts third;
    third.ground = Ground::Passable;
    third.deathsInRow = 3;
    LeaveFacts second = third;
    second.deathsInRow = 2;
    LeaveFacts deadly = second;
    deadly.ground = Ground::Deadly;
    deadly.deathsInRow = 1;
    Check(LEAVE_ROW_AT == 3 && LeaveAtRise(third) == LeaveCause::Row && LeaveAtRise(second) == LeaveCause::Stay &&
              LeaveAtRise(deadly) == LeaveCause::Ground,
          "AW55 leave: the third death in a row leaves, the second stays; deadly ground leaves at once (rule 1)");

    // Over a bot's deaths at places drawn near each other: the row is the oracle's run of deaths each within the limits
    // of the death before, and a bot leaves at its rise exactly when its run reaches three (out of deadly ground)
    std::uint32_t const seed = SEED ^ 0x55a2;
    Generator generator;
    generator.state = seed;
    int bad = 0;
    int deaths = 0;
    int thirds = 0;
    while (deaths < INVARIANT_CASES)
    {
        std::uint32_t row = 0;
        std::uint32_t run = 0;
        bool rose = false;
        std::uint32_t roseAt = 0;
        bool placed = false;
        float deathX = 0.0f;
        float deathY = 0.0f;
        float x = generator.Range(-50.0f, 50.0f);
        float y = generator.Range(-50.0f, 50.0f);
        std::uint32_t now = 0;
        for (int death = 0; death < 8; ++death)
        {
            // The rise about 31 yd from the corpse, then a walk; the next death some seconds later, somewhere near
            now += 1 + generator.Next() % 400;
            x += generator.Range(-45.0f, 45.0f);
            y += generator.Range(-45.0f, 45.0f);
            RowDeath edge;
            edge.rose = rose;
            edge.sinceRiseSeconds = now - roseAt;
            edge.sameMap = placed;
            edge.deathYards = PlanarDistance(deathX, deathY, x, y);
            row = RowAfterDeath(row, edge);
            bool const inRun = rose && now - roseAt < ROW_SECONDS && placed &&
                               (x - deathX) * (x - deathX) + (y - deathY) * (y - deathY) <= ROW_YARDS * ROW_YARDS;
            run = inRun ? run + 1 : 1;
            bad += row != run;
            placed = true;
            deathX = x;
            deathY = y;
            ++deaths;
            row = RowAtRise(row);
            rose = true;
            now += 1 + generator.Next() % 60;
            roseAt = now;
            LeaveFacts leave;
            leave.ground = generator.Next() % 3 == 0 ? Ground::Quiet : Ground::Passable;
            leave.deathsInRow = row;
            bool const leaves = LeaveAtRise(leave) == LeaveCause::Row;
            bad += leaves != (run >= 3);
            thirds += leaves;
        }
    }
    std::printf("AW55 reading: row-third %d deaths, %d leaves at the third or later\n", deaths, thirds);
    Check(thirds > 0, "AW55 row-third: the draws reach a third death in a row");
    ReportAw55("row-third: the row runs from the last death's place; the leave exactly at the third", deaths, bad,
               seed);
}

// The careful stretch (§3.9 part 5) fed from the store as Awareness::CareStretch feeds it: it holds exactly where and
// when a next death would count in the row, and every state after a rise leaves it by time or by yards
void TestAw55Care()
{
    std::uint32_t const seed = SEED ^ 0x55a3;
    Generator generator;
    generator.state = seed;
    int bad = 0;
    int asks = 0;
    int inside = 0;
    while (asks < INVARIANT_CASES)
    {
        // The store's fields: the rise, the row, the last death's place (none while the bot was dead at login)
        std::uint32_t row = 0;
        bool rose = false;
        std::uint32_t roseAt = 0;
        bool placed = false;
        std::uint32_t deathMap = 0;
        float deathX = 0.0f;
        std::uint32_t now = 0;
        bool dead = generator.Next() % 4 == 0;
        for (int step = 0; step < 40; ++step)
        {
            now += generator.Next() % 120;
            std::uint32_t const map = generator.Next() % 10 == 0 ? 1 : 0;
            float const x = generator.Range(-80.0f, 80.0f);
            std::uint32_t const draw = generator.Next() % 6;
            if (dead)
            {
                row = RowAtRise(row);
                rose = true;
                roseAt = now;
                dead = false;
                continue;
            }
            if (draw == 0)
            {
                RowDeath death;
                death.rose = rose;
                death.sinceRiseSeconds = now - roseAt;
                death.sameMap = placed && deathMap == map;
                death.deathYards = std::fabs(x - deathX);
                row = RowAfterDeath(row, death);
                placed = true;
                deathMap = map;
                deathX = x;
                dead = true;
                continue;
            }
            // A target's choice here and now: careful exactly when a death here would count in the row
            CareFacts care;
            care.rose = rose;
            care.sinceRiseSeconds = rose ? now - roseAt : 0;
            care.sameMap = placed && deathMap == map;
            care.deathYards = std::fabs(x - deathX);
            RowDeath here;
            here.rose = care.rose;
            here.sinceRiseSeconds = care.sinceRiseSeconds;
            here.sameMap = care.sameMap;
            here.deathYards = care.deathYards;
            bool const careful = InCareStretch(care);
            bad += careful != (RowAfterDeath(std::max<std::uint32_t>(row, 1), here) > 1);
            // The exit: past ROW_SECONDS, or ROW_YARDS from the death's place, or on another map, never careful
            bad += careful && (care.sinceRiseSeconds >= ROW_SECONDS || care.deathYards > ROW_YARDS || !care.sameMap);
            CareFacts later = care;
            later.sinceRiseSeconds = care.sinceRiseSeconds + ROW_SECONDS;
            bad += InCareStretch(later);
            inside += careful;
            ++asks;
        }
    }
    std::printf("AW55 reading: care %d asks, %d inside the stretch\n", asks, inside);
    Check(inside > 0 && inside < asks, "AW55 care: the draws ask inside and outside the stretch");
    ReportAw55("care: careful exactly where a next death would count in the row; it ends by time or yards", asks, bad,
               seed);
}

// AW56: the retreat's rules (INTERFACE.md §3.10). Each generated invariant searches a counterexample over at least
// INVARIANT_CASES cases and prints its name and its number of cases
void ReportAw56(char const* name, int cases, int counterexamples, std::uint32_t seed)
{
    std::printf("AW56 invariant %s: %d cases, %d counterexamples (seed %u)\n", name, cases, counterexamples, seed);
    Check(cases >= INVARIANT_CASES && counterexamples == 0, name);
}

// A creature that fights the bot: 5 levels below to 8 above (one in sixteen 15 to 25 away, past the table's span),
// one in four not normal, 1 to 100 % health, a home up to 40 yd from the bot on each axis
FightUnit RandomFightUnit(Generator& generator, std::uint64_t guid)
{
    FightUnit unit;
    unit.guid = guid;
    int diff = static_cast<int>(generator.Next() % 14) - 5;
    if (generator.Next() % 16 == 0)
        diff = (generator.Next() % 2 ? 1 : -1) * static_cast<int>(15 + generator.Next() % 11);
    unit.levelDiff = static_cast<std::int16_t>(diff);
    unit.rank = generator.Next() % 4 == 0 ? static_cast<Rank>(1 + generator.Next() % 3) : Rank::Normal;
    unit.healthPct = generator.Range(1.0f, 100.0f);
    unit.homeX = generator.Range(-40.0f, 40.0f);
    unit.homeY = generator.Range(-40.0f, 40.0f);
    return unit;
}

// A fight in scope: 1 to 100 % health, a worth within its bounds, any class id, level 1 to 80, `least` to 6 units
FightInput RandomFightInput(Generator& generator, std::uint64_t& guid, int least = 0)
{
    FightInput fight;
    fight.why = static_cast<FightWhy>(generator.Next() % static_cast<std::uint32_t>(FightWhy::Count));
    fight.healthPct = generator.Range(1.0f, 100.0f);
    fight.worth = generator.Range(static_cast<float>(WORTH_FLOOR), static_cast<float>(WORTH_TOP));
    fight.playerClass = static_cast<std::uint8_t>(generator.Next() % 12);
    fight.level = static_cast<std::uint8_t>(1 + generator.Next() % 80);
    fight.count = static_cast<std::uint8_t>(least + static_cast<int>(generator.Next() % (7 - least)));
    for (std::uint8_t i = 0; i < fight.count; ++i)
        fight.units[i] = RandomFightUnit(generator, guid++);
    return fight;
}

// §3.10 part 1 written out again: the class's rate by name, the timer, the ends in doubles
struct FightReference
{
    std::uint32_t theirs = 0;
    std::uint32_t ours = 0;
    std::uint32_t timer = 0;
    double stayEnd = 0.0;
    double leaveEnd = 0.0;
    bool leave = false;
    bool fixedLeave = false;  // by the fixed flight price per class AS.27 replaced (C = rate x T x the strengths)
};

// AT4a (§3.3): the price written out again from the table's numbers, squared (thousandths squared): every order of
// the acting units tried and the cheapest kept, each costing its strength until its own kill; a unit that does not act
// after them, for its own kill alone
double ReferencePriceSquared(FightInput const& fight)
{
    std::vector<double> full;
    std::vector<double> share;
    double held = 0.0;
    for (std::uint8_t i = 0; i < fight.count; ++i)
    {
        FightUnit const& unit = fight.units[i];
        double const b = 1000.0 * STRENGTH.rank[static_cast<std::size_t>(unit.rank)] *
                         std::pow(1.2, std::clamp(static_cast<int>(unit.levelDiff), -20, 20));
        double const e = std::clamp(static_cast<double>(unit.healthPct), 0.0, 100.0) / 100.0;
        if (unit.acting == Acting::Acts)
        {
            full.push_back(b);
            share.push_back(e);
        }
        else
            held += b * b * e;
    }
    std::vector<std::size_t> order(full.size());
    for (std::size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    double best = order.empty() ? 0.0 : std::numeric_limits<double>::infinity();
    if (!order.empty())
    {
        do
        {
            double killed = 0.0;
            double sum = 0.0;
            for (std::size_t i : order)
            {
                killed += full[i] * share[i];
                sum += full[i] * killed;
            }
            best = std::min(best, sum);
        } while (std::next_permutation(order.begin(), order.end()));
    }
    return best + held;
}

FightReference ReferenceFight(FightInput const& fight)
{
    FightReference ref;
    double const worth = std::clamp(fight.worth, WORTH_FLOOR, WORTH_TOP);
    double const h = std::clamp(static_cast<double>(fight.healthPct), 0.0, 100.0) / 100.0;
    std::uint64_t full = 0;
    ref.theirs = static_cast<std::uint32_t>(std::lround(std::sqrt(ReferencePriceSquared(fight))));
    for (std::uint8_t i = 0; i < fight.count; ++i)
    {
        FightUnit const& unit = fight.units[i];
        full += CreatureStrength(unit.rank, unit.levelDiff);
        int const level = std::max(1, fight.level + unit.levelDiff);
        ref.timer = std::max<std::uint32_t>(ref.timer, static_cast<std::uint32_t>(11 + std::max(0, level / 10 - 2)));
    }
    // By class id as measured from the nights' flights (AU.14, AU6a), written out again here as the reference; any
    // other id the mage's
    constexpr std::array<double, 12> REFERENCE_RATE{12.2, 10.8, 9.7, 7.7, 14.1, 11.0, 10.8, 12.2, 12.2, 7.8, 12.2, 8.8};
    double const rate = fight.playerClass < REFERENCE_RATE.size() ? REFERENCE_RATE[fight.playerClass] : 12.2;
    double const stay = (ref.theirs / 1000.0 / worth) * (ref.theirs / 1000.0 / worth);
    // AS.27: each unit costs its rate until its own reset, its timer from now (the bot struck it); within 30 yd of its
    // home at the run pace the lead (at most 30 / 7 s) is shorter than every timer
    double cost = 0.0;
    for (std::uint8_t i = 0; i < fight.count; ++i)
    {
        FightUnit const& unit = fight.units[i];
        int const level = std::max(1, fight.level + unit.levelDiff);
        std::uint32_t const timer = static_cast<std::uint32_t>(11 + std::max(0, level / 10 - 2));
        cost += rate / 1000.0 * (CreatureStrength(unit.rank, unit.levelDiff) / 1000.0) * timer;
    }
    double const fixedCost = rate / 1000.0 * ref.timer * (static_cast<double>(full) / 1000.0);
    ref.stayEnd = h - stay;
    ref.leaveEnd = h - cost;
    ref.ours = StrengthKept(worth, 0, fight.healthPct, RESERVE);
    bool const scoped = fight.player || fight.helped || fight.instanced || fight.fled;
    // AT5a: staying lost at or below the margin (rule (a), the reserve not kept, is gone)
    bool const lost = !scoped && fight.count > 0 && ref.stayEnd <= LEAVE_MARGIN;
    ref.leave = lost && ref.leaveEnd > 0.0 && std::max(0.0, ref.leaveEnd) > std::max(0.0, ref.stayEnd);
    ref.fixedLeave = lost && std::max(0.0, h - fixedCost) > std::max(0.0, ref.stayEnd);
    return ref;
}

// The fight as `target` sees it: the bot at its health and worth, each unit fighting it, the first its target
Picture FightPicture(FightInput const& fight)
{
    std::vector<Seen> units;
    for (std::uint8_t i = 0; i < fight.count; ++i)
    {
        Seen unit = At(2.0f + static_cast<float>(i), 1.0f, 0.0f, 10.0f);
        unit.guid = fight.units[i].guid;
        unit.side = Side::Enemy;
        unit.type = UnitType::Creature;
        unit.levelDiff = fight.units[i].levelDiff;
        unit.rank = fight.units[i].rank;
        unit.healthPct = fight.units[i].healthPct;
        unit.busy = Busy::Fighting;
        unit.fightsGuid = BOT;
        unit.fightsIndex = THE_BOT;
        units.push_back(unit);
    }
    Picture picture = Pictured(units);
    picture.self.worth = std::clamp(fight.worth, WORTH_FLOOR, WORTH_TOP);
    picture.self.healthPct = fight.healthPct;
    picture.self.fightsGuid = fight.count ? fight.units[0].guid : 0;
    picture.self.fightsIndex = fight.count ? 0 : NOT_IN_PICTURE;
    return picture;
}

FightInput ShuffledFight(FightInput fight, Generator& generator)
{
    std::vector<FightUnit> units(fight.units.begin(), fight.units.begin() + fight.count);
    Shuffle(units, generator);
    std::copy(units.begin(), units.end(), fight.units.begin());
    return fight;
}

// AW17: the moment a change of the units asks, and the `Retreat` end row's fields
void TestAw17Rows()
{
    Check(UnitsChanged(2, 3, false) == FightWhy::Joined && UnitsChanged(2, 2, true) == FightWhy::Joined &&
              UnitsChanged(3, 2, true) == FightWhy::Joined && UnitsChanged(3, 2, false) == FightWhy::Fewer &&
              UnitsChanged(2, 2, false) == FightWhy::Count && !std::strcmp(Word(FightWhy::Fewer), "fewer"),
          "AW17 moments: an entry or more references is a join, fewer with nobody new a drop (`fewer`), else none");
    Check(MomentsOf(FleeFacts{false, true}) == FleeMoments{} &&
              MomentsOf(FleeFacts{true, true}) == FleeMoments{true, true} &&
              MomentsOf(FleeFacts{true, false}) == FleeMoments{true, false},
          "AW17 moments: fleeing and caught (a chaser in reach) only inside a flight (CF.210: no held moment)");
    Check(RetreatEndId(41.6f, 12999) == (42u | (12u << 16)) && RetreatEndId(-1.0f, 0) == 0 &&
              RetreatEndId(1e6f, 0xFFFFFFFFu) == 0xFFFFFFFFu,
          "AW17 rows: the end's id, yards | seconds << 16, both capped at 65535");
    Check(RetreatLostPct(1000, 750, 1000) == 25 && RetreatLostPct(1000, 0, 2000) == 50 &&
              RetreatLostPct(500, 600, 1000) == 0 && RetreatLostPct(100, 0, 0) == 0 &&
              RetreatLostPct(1000, 994, 1000) == 1,
          "AW17 rows: the health lost in whole % of the maximum, none for a rise or without a maximum");
    // AT5b: the refused row's amount gives its four parts back, negative ends and caps too
    auto const refused = [](double leave, double stay, std::uint32_t theirs, double worth, int leavePct, int stayPct,
                            std::uint32_t price, std::uint32_t hundredths)
    {
        std::int64_t const amount = RetreatRefusedAmount(leave, stay, theirs, worth);
        return static_cast<int>(amount & 0xFFFF) - 32768 == leavePct &&
               static_cast<int>((amount >> 16) & 0xFFFF) - 32768 == stayPct &&
               static_cast<std::uint32_t>((amount >> 32) & 0xFFFF) == price &&
               static_cast<std::uint32_t>(amount >> 48) == hundredths && amount >= 0;
    };
    Check(refused(0.184, -0.25, 1732, 2.0, 18, -25, 1732, 200) && refused(-4.2, 1.0, 0, 2.9, -420, 100, 0, 290) &&
              refused(1e9, -1e9, 100000, 99.0, 32767, -32768, 65535, 4095),
          "AT5b: the Retreat refused amount");
}

// Named cases (§3.10 part 1): one creature of the warrior's level at W 2.0 costs 25 % to kill and 8.5 % to flee
void TestAw56Named()
{
    Check(AllWordsDistinct<FightVerdict>() && AllWordsDistinct<FightWhy>() && AllWordsDistinct<FightScope>() &&
              AllWordsDistinct<FlightOutcome>(),
          "AW56 values: every verdict, moment, scope and flight end has its own word");
    FightInput fight;
    fight.worth = 2.0;
    fight.playerClass = 1;
    fight.level = 20;
    fight.count = 1;
    fight.units[0].guid = 7;
    FightAnswer answer = JudgeFight(fight);
    Check(
        answer.verdict == FightVerdict::Stay && std::fabs(answer.stayEnd - 0.75) < 1e-9 &&
            std::fabs(answer.leaveEnd - (1.0 - 0.0108 * 11)) < 1e-9 && answer.timerSeconds == 11 &&
            answer.chaserCount == 1 && answer.chasers[0] == 7 && answer.theirs == 1000,
        "AW56 named: a warrior at full health stays against one creature of its level (25 % to kill, 11.9 % to flee)");
    fight.healthPct = 40.0f;
    answer = JudgeFight(fight);
    Check(answer.verdict == FightVerdict::Stay && answer.scope == FightScope::Judged && !LeaveRefused(answer),
          "AW56 named: at 40 % it stays: staying keeps 15 %, above the margin (AT5a; before, rule (a) left: `target` "
          "would not take it)");
    fight.healthPct = 20.0f;
    fight.units[0].levelDiff = 3;
    fight.units[0].rank = Rank::Elite;
    answer = JudgeFight(fight);
    Check(answer.verdict == FightVerdict::Stay && answer.stayEnd < 0.0 && answer.leaveEnd < 0.0,
          "AW56 named: two deaths are equal, a flight expected to kill is not taken");
    fight.level = 60;
    fight.units[0].levelDiff = 2;
    Check(FlightTimerSeconds(fight) == 15 && LeashTimerSeconds(0) == 11 && LeashTimerSeconds(29) == 11 &&
              LeashTimerSeconds(83) == 17,
          "AW56 named: the leash timer by level");
    Check(FallJudged(80.0f, 75.0f) && !FallJudged(80.0f, 75.5f) && !FallJudged(80.0f, 85.0f),
          "AW56 named: a fall of 5 points is a new moment");
}

// The ends, the line, better, the scope, order and flips
void TestAw56Fight()
{
    constexpr std::uint32_t seed = SEED + 56;
    Generator generator;
    generator.state = seed;
    std::uint64_t guid = 56000;

    int bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput const fight = RandomFightInput(generator, guid, 1);
        FightAnswer const before = JudgeFight(fight);
        auto lower = [&before](FightAnswer const& after)
        { return after.stayEnd <= before.stayEnd && after.leaveEnd <= before.leaveEnd; };
        std::size_t const j = generator.Next() % fight.count;
        FightInput more = fight;
        more.units[more.count++] = RandomFightUnit(generator, guid++);
        FightInput higher = fight;
        higher.units[j].levelDiff = static_cast<std::int16_t>(higher.units[j].levelDiff + 1 + generator.Next() % 3);
        FightInput ranked = fight;
        int const rank = static_cast<int>(fight.units[j].rank);
        ranked.units[j].rank =
            static_cast<Rank>(rank + (rank < 3 ? 1 + static_cast<int>(generator.Next() % (3 - rank)) : 0));
        FightInput healthier = fight;
        healthier.units[j].healthPct = generator.Range(fight.units[j].healthPct, 100.0f);
        FightInput stronger = fight;
        stronger.healthPct = std::min(100.0f, fight.healthPct + generator.Range(0.0f, 100.0f - fight.healthPct));
        bad += !lower(JudgeFight(more)) || !lower(JudgeFight(higher)) || !lower(JudgeFight(ranked));
        FightAnswer const healed = JudgeFight(healthier);
        bad += healed.stayEnd > before.stayEnd || healed.leaveEnd != before.leaveEnd;
        double const gain = (static_cast<double>(stronger.healthPct) - static_cast<double>(fight.healthPct)) / 100.0;
        FightAnswer const raised = JudgeFight(stronger);
        bad += std::fabs(raised.stayEnd - before.stayEnd - gain) > 1e-9 ||
               std::fabs(raised.leaveEnd - before.leaveEnd - gain) > 1e-9;
    }
    ReportAw56(
        "fight-ends: one more enemy, a higher level or rank never raise either end, an enemy's health never "
        "the stay end, the bot's health raises both alike",
        INVARIANT_CASES, bad, seed);

    bad = 0;
    int leaves = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput const fight = RandomFightInput(generator, guid, 1);
        FightAnswer const answer = JudgeFight(fight);
        Picture const picture = FightPicture(fight);
        TargetAnswer const take = JudgeTarget(picture, THE_BOT, 0, UnitList{});
        TargetAnswer const careful = JudgeTarget(picture, THE_BOT, 0, UnitList{}, true);
        bool const leave = answer.verdict == FightVerdict::Leave;
        bad += (leave && (take.take || careful.take)) || take.ours != answer.ours || take.weight != answer.theirs;
        leaves += leave;
    }
    std::printf("AW56 reading: line %d of %d fights left\n", leaves, INVARIANT_CASES);
    Check(leaves > 0 && leaves < INVARIANT_CASES, "AW56 line: the draws leave and stay");
    ReportAw56(
        "fight-line: never left where `target` (RESERVE, or the careful CARE_RESERVE) takes the same units at "
        "the same health; one predicate for both",
        INVARIANT_CASES, bad, seed);

    bad = 0;
    int fixedChanged = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput const fight = RandomFightInput(generator, guid);
        FightAnswer const answer = JudgeFight(fight);
        FightReference const ref = ReferenceFight(fight);
        fixedChanged += ref.leave != ref.fixedLeave;
        bool const leave = answer.verdict == FightVerdict::Leave;
        bad += leave && !(std::max(0.0, answer.leaveEnd) > std::max(0.0, answer.stayEnd));
        bad += leave != ref.leave || std::fabs(answer.stayEnd - ref.stayEnd) > 1e-9 ||
               std::fabs(answer.leaveEnd - ref.leaveEnd) > 1e-9 || answer.theirs != ref.theirs ||
               answer.ours != ref.ours || answer.timerSeconds != ref.timer || answer.why != fight.why;
        bad += fight.count == 0 && leave;
    }
    std::printf("AS11b reading: %d of %d fights judged otherwise than by the fixed flight price\n", fixedChanged,
                INVARIANT_CASES);
    ReportAw56(
        "fight-better: leave exactly when staying ends at or below the margin and max(0, h - C) > max(0, h - S); no "
        "unit, stay",
        INVARIANT_CASES, bad, seed);

    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput fight = RandomFightInput(generator, guid, 1);
        std::uint32_t const flags = 1 + generator.Next() % 15;
        fight.player = flags & 1;
        fight.helped = flags & 2;
        fight.instanced = flags & 4;
        fight.fled = flags & 8;
        FightScope const first = fight.player      ? FightScope::Player
                                 : fight.helped    ? FightScope::Helped
                                 : fight.instanced ? FightScope::Instance
                                                   : FightScope::Fled;
        FightAnswer const answer = JudgeFight(fight);
        bad += answer.verdict != FightVerdict::Stay || answer.scope != first;
        FightInput alone = fight;
        alone.player = alone.helped = alone.instanced = alone.fled = false;
        FightInput helped = alone;
        helped.helped = true;
        bad += JudgeFight(alone).verdict == FightVerdict::Stay && JudgeFight(helped).verdict == FightVerdict::Leave;
    }
    ReportAw56(
        "fight-scope: a player, a helper, an instanced map or a flight taken give stay (no flight on an "
        "instanced map); one more helper never turns stay into leave",
        INVARIANT_CASES, bad, seed);

    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput const fight = RandomFightInput(generator, guid);
        FightAnswer const answer = JudgeFight(fight);
        bad += !(answer == JudgeFight(ShuffledFight(fight, generator))) || !(answer == JudgeFight(fight));
        bad += !std::is_sorted(answer.chasers.begin(), answer.chasers.begin() + answer.chaserCount) ||
               answer.chaserCount != fight.count;
        FightInput fled = fight;
        fled.fled = true;
        FightAnswer const held = JudgeFight(fled);
        bad += held.verdict != FightVerdict::Stay || held.scope != FightScope::Fled;
    }
    ReportAw56("fight-order: the answer does not depend on the units' order, repeats itself, and is held after a take",
               INVARIANT_CASES, bad, seed);
}

// AU22a: JudgeFight as it was before the cooldowns' term (0be23bbe2), written out again: the lone bot's reference
FightAnswer JudgeFightToday(FightInput const& fight)
{
    FightAnswer answer;
    answer.why = fight.why;
    double const worth = std::clamp(fight.worth, WORTH_FLOOR, WORTH_TOP);
    float const sidePct = SidePct(fight.healthPct, fight.petShare, fight.petPct);
    double const health = static_cast<double>(sidePct) / 100.0;
    double const petShare = std::clamp(static_cast<double>(fight.petShare), 0.0, 1.0);
    answer.ownShare = 1.0 - petShare;
    answer.petPart = petShare * std::clamp(static_cast<double>(fight.petPct), 0.0, 100.0) / 100.0;
    answer.theirs = PriceOf(fight);
    answer.timerSeconds = FlightTimerSeconds(fight);
    answer.chaserCount = ChasersOf(fight, answer.chasers);
    double const stay = (answer.theirs / 1000.0 / worth) * (answer.theirs / 1000.0 / worth);
    FlightForecast const forecast = ForecastFlight(JudgedChasers(fight), JudgedSelf(fight), FlightTools{}, 0);
    answer.cost = forecast.lost;
    answer.stayEnd = health - stay;
    answer.leaveEnd = SideLeaveEnd(answer, forecast);
    answer.ours = StrengthKept(worth, 0, sidePct, RESERVE);
    if (fight.player)
        answer.scope = FightScope::Player;
    else if (fight.helped)
        answer.scope = FightScope::Helped;
    else if (fight.instanced)
        answer.scope = FightScope::Instance;
    else if (fight.fled)
        answer.scope = FightScope::Fled;
    answer.still = StillOf(fight, answer);
    if (TakesFlight(answer, forecast))
    {
        answer.finishing = Finishing(fight);
        answer.verdict = answer.finishing ? FightVerdict::Stay : FightVerdict::Leave;
    }
    return answer;
}

static_assert(static_cast<std::uint8_t>(spec::CooldownUse::Damage) == COOLDOWN_USE_DAMAGE,
              "AU22a: the fight's cooldown kind is the table row's CooldownUse");

// AU22a: an entry that counts nothing, the n-th of a cycle through the ways not to count: not ready, not castable,
// running, held by the rule, a kind other than Damage
FightCooldown HeldCooldown(std::uint32_t n)
{
    FightCooldown cooldown{COOLDOWN_USE_DAMAGE, true, true, false, true};
    switch (n % 5)
    {
        case 0:
            cooldown.ready = false;
            break;
        case 1:
            cooldown.castable = false;
            break;
        case 2:
            cooldown.running = true;
            break;
        case 3:
            cooldown.presses = false;
            break;
        default:
            cooldown.use = static_cast<std::uint8_t>(spec::CooldownUse::Guard);
            break;
    }
    return cooldown;
}

// `most`: the entries filled at most, so that counted ones still fit after them
FightInput WithHeld(FightInput fight, std::uint32_t seed, std::size_t most = FIGHT_COOLDOWNS_MAX)
{
    fight.cooldownCount = static_cast<std::uint8_t>(1 + seed % most);
    for (std::uint8_t i = 0; i < fight.cooldownCount; ++i)
        fight.cooldowns[i] = HeldCooldown(seed + i);
    return fight;
}

FightCooldown const COUNTED_COOLDOWN{COOLDOWN_USE_DAMAGE, true, true, false, true};

FightInput WithCooldown(FightInput fight, FightCooldown const& cooldown)
{
    if (fight.cooldownCount < FIGHT_COOLDOWNS_MAX)
        fight.cooldowns[fight.cooldownCount++] = cooldown;
    return fight;
}

// AU51a: a unit beside the bot, drawn: mostly a group member (a worth within the floor and the top, or 0: not
// known), else another player; alive or dead; fighting, standing by (members only), both or neither
std::uint32_t RandomHundredths(Generator& generator)
{
    return static_cast<std::uint32_t>(
        std::lround(generator.Range(static_cast<float>(WORTH_FLOOR), static_cast<float>(WORTH_TOP)) * 100.0f));
}

FightMember RandomMember(Generator& generator)
{
    FightMember member;
    member.inGroup = generator.Next() % 4 != 0;
    member.worthHundredths = generator.Next() % 6 == 0 ? 0 : RandomHundredths(generator);
    member.healthPct = generator.Next() % 8 == 0 ? 0.0f : generator.Range(1.0f, 100.0f);
    member.fights = generator.Next() % 2 == 0;
    member.standsBy = member.inGroup && generator.Next() % 2 == 0;
    return member;
}

// One that counts in nothing: dead, or neither fighting nor standing by
FightMember IdleMember(Generator& generator)
{
    FightMember member = RandomMember(generator);
    if (generator.Next() % 2)
        member.healthPct = 0.0f;
    else
        member.fights = member.standsBy = false;
    return member;
}

template <typename Fight>
Fight WithMember(Fight fight, FightMember const& member)
{
    if (fight.memberCount < FIGHT_MEMBERS_MAX)
        fight.members[fight.memberCount++] = member;
    return fight;
}

// 1 to FIGHT_MEMBERS_MAX idle units, drawn from `seed`
template <typename Fight>
Fight WithIdle(Fight fight, std::uint32_t seed)
{
    Generator generator;
    generator.state = seed * 2654435761u | 1u;
    std::uint32_t const count = 1 + generator.Next() % FIGHT_MEMBERS_MAX;
    for (std::uint32_t i = 0; i < count; ++i)
        fight = WithMember(fight, IdleMember(generator));
    return fight;
}

// AU22a: the judgements the replays make, each also judged by today's rule, with held entries filled in and (AU51a)
// with idle units beside the bot
struct Au22aTwin
{
    int judged = 0;
    int differ = 0;
};
Au22aTwin au22aTwin;

// AU23b: the factor of a set with nothing broken, drawn from `seed`
double WholeGear(std::uint32_t seed)
{
    Generator generator;
    generator.state = seed * 2654435761u | 1u;
    GearLevelRules::Worn worn;
    for (GearLevelRules::Slot& slot : worn.slots)
        slot = {generator.Next() % 5 != 0, generator.Next() % 280, false, false};
    return GearLevelRules::GearFactor(
        worn, GearLevelRules::WeaponSlotOf(generator.Next() % 2 == 0, static_cast<std::uint8_t>(seed % 12)));
}

FightAnswer JudgeTwinned(FightInput const& fight)
{
    FightAnswer const answer = JudgeFight(fight);
    ++au22aTwin.judged;
    std::uint32_t const seed = static_cast<std::uint32_t>(au22aTwin.judged);
    FightInput whole = fight;
    whole.gear = WholeGear(seed);
    au22aTwin.differ += !(answer == JudgeFightToday(fight)) || !(answer == JudgeFight(whole)) ||
                        !(answer == JudgeFight(WithHeld(fight, seed))) ||
                        !(answer == JudgeFight(WithIdle(fight, seed)));
    return answer;
}

// AU22a: the stay's worth written out again: the learned worth held, times (1 + g) per counted entry, held at the top
double Au22aWorth(FightInput const& fight, bool capped = true)
{
    double worth = std::clamp(fight.worth, WORTH_FLOOR, WORTH_TOP);
    for (std::uint8_t i = 0; i < fight.cooldownCount; ++i)
    {
        FightCooldown const& cooldown = fight.cooldowns[i];
        if (cooldown.use == COOLDOWN_USE_DAMAGE && cooldown.ready && cooldown.castable && !cooldown.running &&
            cooldown.presses)
            worth *= 1.0 + COOLDOWN_DAMAGE_GAIN;
    }
    return capped ? std::min(worth, WORTH_TOP) : worth;
}

// AU22a: an entry as the caller would read it, `presses` from the cooldown rule itself on drawn facts
FightCooldown RandomCooldown(Generator& generator)
{
    CooldownRules::Facts facts;
    facts.danger = generator.Range(0.0f, 1.0f);
    facts.fightS = generator.Range(0.0f, 40.0f);
    facts.effectMs = (generator.Next() % 4) * 10000;
    facts.skill = generator.Next() % 100;
    facts.guid = generator.Next();
    facts.serial = generator.Next();
    facts.caution = generator.Range(-1.0f, 1.0f);
    facts.instance = generator.Next() % 4 == 0;
    facts.recentHard = generator.Next() % 4 == 0;
    bool const deadly = generator.Next() % 4 == 0;
    bool const guarded = generator.Next() % 4 == 0;
    FightCooldown cooldown;
    cooldown.use =
        generator.Next() % 4 == 0 ? static_cast<std::uint8_t>(1 + generator.Next() % 6) : COOLDOWN_USE_DAMAGE;
    cooldown.ready = generator.Next() % 4 != 0;
    cooldown.castable = generator.Next() % 4 != 0;
    cooldown.running = generator.Next() % 4 == 0;
    cooldown.presses = CooldownRules::Decide(facts, [deadly]() { return deadly; }, [guarded]() { return guarded; }).use;
    return cooldown;
}

void ReportAu22a(char const* name, int cases, int counterexamples, std::uint32_t seed)
{
    std::printf("au22a invariant %s: %d cases, %d counterexamples (seed %u)\n", name, cases, counterexamples, seed);
    Check(cases >= INVARIANT_CASES && counterexamples == 0, name);
}

// AU22a I4 against a judge: an entry that does not count changes nothing; the counterexamples over the draws, and how
// many of the draws the cooldown rule itself held (else castable, ready and not running)
int Au22aHeldBreaks(std::function<FightAnswer(FightInput const&)> const& judge, std::uint32_t seed, int& ruleHeld)
{
    Generator generator;
    generator.state = seed;
    std::uint64_t guid = 22100000;
    int bad = 0;
    ruleHeld = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput const fight = RandomFightInput(generator, guid, 1);
        FightCooldown const cooldown = RandomCooldown(generator);
        bool const counts = cooldown.use == COOLDOWN_USE_DAMAGE && cooldown.ready && cooldown.castable &&
                            !cooldown.running && cooldown.presses;
        ruleHeld += cooldown.use == COOLDOWN_USE_DAMAGE && cooldown.ready && cooldown.castable && !cooldown.running &&
                    !cooldown.presses;
        bad += CooldownCounts(cooldown) != counts;
        if (!counts)
            bad += !(judge(WithCooldown(fight, cooldown)) == judge(fight));
    }
    return bad;
}

void TestAu22aCooldowns()
{
    constexpr std::uint32_t seed = SEED + 2201;
    Generator generator;
    generator.state = seed;
    std::uint64_t guid = 22000000;

    // I1: no entry, or only held ones, judges as today's rule
    int bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput const fight = RandomFightInput(generator, guid);
        FightAnswer const today = JudgeFightToday(fight);
        FightInput const held = WithHeld(fight, generator.Next());
        bad += !(JudgeFight(fight) == today) || !(JudgeFight(held) == today) || CountedCooldowns(fight) != 0 ||
               CountedCooldowns(held) != 0;
    }
    ReportAu22a("none: with no cooldown ready (no entry, or entries that count nothing) the judgement equals today's",
                INVARIANT_CASES, bad, seed);

    // I3: a counted entry never lowers the stay end, raises it below the top, two at least as one; nothing else moves
    bad = 0;
    int turned = 0;
    int raised = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput const fight = RandomFightInput(generator, guid, 1);
        FightInput const one =
            WithCooldown(WithHeld(fight, generator.Next(), FIGHT_COOLDOWNS_MAX - 2), COUNTED_COOLDOWN);
        FightInput const two = WithCooldown(one, COUNTED_COOLDOWN);
        FightAnswer const none = JudgeFight(fight);
        FightAnswer const once = JudgeFight(one);
        FightAnswer const twice = JudgeFight(two);
        bool const below = std::clamp(fight.worth, WORTH_FLOOR, WORTH_TOP) < WORTH_TOP;
        bad += once.stayEnd < none.stayEnd || twice.stayEnd < once.stayEnd;
        bad += none.theirs > 0 && below && !(once.stayEnd > none.stayEnd);
        bad += CountedCooldowns(one) != 1 || CountedCooldowns(two) != 2 || CountedCooldowns(fight) != 0;
        for (FightAnswer const& with : {once, twice})
        {
            bad += with.leaveEnd != none.leaveEnd || with.cost != none.cost || with.theirs != none.theirs ||
                   with.scope != none.scope || with.chasers != none.chasers || with.chaserCount != none.chaserCount ||
                   with.timerSeconds != none.timerSeconds || with.why != none.why || with.still != none.still;
            bad += with.verdict == FightVerdict::Leave && none.verdict != FightVerdict::Leave;
            bad += with.ours < none.ours;
        }
        turned += none.verdict == FightVerdict::Leave && once.verdict == FightVerdict::Stay;
        raised += once.stayEnd > none.stayEnd;
    }
    std::printf(
        "au22a reading: one counted cooldown raised the stay end in %d of %d fights, turned %d leaves to stay\n",
        raised, INVARIANT_CASES, turned);
    Check(turned > 0 && raised > 0, "au22a: the draws see a counted cooldown raise the stay end and turn a leave");
    ReportAu22a(
        "ready: a counted cooldown never lowers the stay end, raises it below the top, two at least as one; the "
        "leave end, price, scope and chasers stay; never stay to leave",
        INVARIANT_CASES, bad, seed);

    // I4: the one predicate; an entry not ready, not castable, running, held by the rule or not Damage counts nothing
    int ruleHeld = 0;
    bad = Au22aHeldBreaks([](FightInput const& fight) { return JudgeFight(fight); }, seed + 1, ruleHeld);
    std::printf("au22a reading: the cooldown rule held %d of %d drawn entries that were otherwise counted\n", ruleHeld,
                INVARIANT_CASES);
    Check(ruleHeld > 0, "au22a: the draws reach entries the cooldown rule holds");
    ReportAu22a(
        "held: an entry not ready, not castable, running, held by CooldownRules::Decide or not Damage counts "
        "nothing; one predicate",
        INVARIANT_CASES, bad, seed + 1);

    // I5: the stay's worth is min(WORTH_TOP, clamp(W) x (1 + g)^n), written out again; never above the top
    bad = 0;
    int capped = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput fight = RandomFightInput(generator, guid);
        std::uint32_t const entries = generator.Next() % (FIGHT_COOLDOWNS_MAX + 1);
        for (std::uint32_t k = 0; k < entries; ++k)
            fight = WithCooldown(fight, generator.Next() % 2 ? COUNTED_COOLDOWN : RandomCooldown(generator));
        double const worth = Au22aWorth(fight);
        double const health = static_cast<double>(SidePct(fight.healthPct, fight.petShare, fight.petPct)) / 100.0;
        FightAnswer const answer = JudgeFight(fight);
        double const stay = (answer.theirs / 1000.0 / worth) * (answer.theirs / 1000.0 / worth);
        bad += std::fabs(FoughtWorth(fight) - worth) > 1e-12 || FoughtWorth(fight) > WORTH_TOP ||
               std::fabs(answer.stayEnd - (health - stay)) > 1e-12 ||
               answer.ours != StrengthKept(worth, 0, SidePct(fight.healthPct, fight.petShare, fight.petPct), RESERVE);
        capped += Au22aWorth(fight, false) > WORTH_TOP;
    }
    std::printf("au22a reading: %d of %d fights reached the top with their cooldowns\n", capped, INVARIANT_CASES);
    Check(capped > 0, "au22a: the draws reach the top");
    ReportAu22a("cap: the stay is fought with min(WORTH_TOP, clamp(W) x (1 + g)^n), and so is `ours`", INVARIANT_CASES,
                bad, seed);

    // Mutants: each wrong rule is caught by the invariant it breaks
    auto pressed = [](FightInput fight)
    {
        for (FightCooldown& cooldown : fight.cooldowns)
            cooldown.presses = true;
        return JudgeFight(fight);
    };
    auto unrun = [](FightInput fight)
    {
        for (FightCooldown& cooldown : fight.cooldowns)
            cooldown.running = false;
        return JudgeFight(fight);
    };
    int mutantHeld = 0;
    int const pressedBreaks = Au22aHeldBreaks(pressed, seed + 1, mutantHeld);
    int const runningBreaks = Au22aHeldBreaks(unrun, seed + 1, mutantHeld);
    int uncapped = 0;
    generator.state = seed + 2;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput fight = RandomFightInput(generator, guid);
        for (std::size_t k = 0; k < FIGHT_COOLDOWNS_MAX; ++k)
            fight = WithCooldown(fight, COUNTED_COOLDOWN);
        uncapped += Au22aWorth(fight, false) > WORTH_TOP;
    }
    std::printf("au22a mutants: counts a held cooldown %d, counts a running one %d, no cap %d counterexamples\n",
                pressedBreaks, runningBreaks, uncapped);
    Check(pressedBreaks > 0 && runningBreaks > 0 && uncapped > 0, "au22a: every mutant is caught");
}

// AU22a: the fled fights (AU3c's file) judged at each row's opening and, where known, at the take, at the floor, the
// start and the top worth, through JudgeTwinned
void TestAu22aFled(char const* file)
{
    std::vector<WorthRow> rows;
    if (!ReadWorthRows(file, rows))
    {
        Check(false, "au22a replay: tests/data/aw-fights-fled.tsv is read");
        return;
    }
    for (WorthRow const& row : rows)
        for (double const worth : {WORTH_FLOOR, WORTH_START, WORTH_TOP})
            for (float const health : {row.hp, row.takePct})
            {
                if (health < 0.0f)
                    continue;
                FightInput fight;
                fight.worth = worth;
                fight.healthPct = health;
                for (ReplayEnemy const& enemy : row.enemies)
                {
                    if (fight.count >= FIGHT_UNITS_MAX)
                        break;
                    FightUnit& unit = fight.units[fight.count];
                    unit.guid = ++fight.count;
                    unit.levelDiff = static_cast<std::int16_t>(enemy.diff);
                    unit.rank = enemy.rank;
                }
                JudgeTwinned(fight);
            }
}

void ReportAu22aTwin(int fights, int multi)
{
    int const fled = au22aTwin.judged - fights - multi;
    std::printf(
        "au22a replay: %d judgements (aw-fights %d, aw-fights-multi %d, aw-fights-fled %d), %d differ from "
        "today's rule, with held cooldowns or (au51a) with idle units beside\n",
        au22aTwin.judged, fights, multi, fled, au22aTwin.differ);
    Check(fights > 0 && multi > 0 && fled > 0 && au22aTwin.differ == 0,
          "au22a replay: with no cooldown ready and nobody beside the recorded fights judge exactly as before");
}

// AU22b (design note 2026-12-22): the leave asks the cooldown rule on the press's facts, except that a fight item use
// has not sampled yet is asked at the rule's floor length; `owed` names a stay the counted cooldowns make
CooldownRules::Facts Au22bFacts(Generator& generator, bool sampled, bool& deadly, bool& guarded)
{
    CooldownRules::Facts facts;
    facts.danger = generator.Range(0.0f, 1.0f);
    facts.fightS =
        sampled ? generator.Range(0.001f, 40.0f) : (generator.Next() % 2 ? 0.0f : -generator.Range(0.0f, 5.0f));
    facts.effectMs = (generator.Next() % 5) * 10000;
    facts.skill = generator.Next() % 100;
    facts.guid = generator.Next();
    facts.serial = generator.Next();
    facts.caution = generator.Range(-1.0f, 1.0f);
    facts.instance = generator.Next() % 4 == 0;
    facts.recentHard = generator.Next() % 4 == 0;
    deadly = generator.Next() % 4 == 0;
    guarded = generator.Next() % 4 == 0;
    return facts;
}

void ReportAu22b(char const* name, int cases, int counterexamples, std::uint32_t seed)
{
    std::printf("au22b invariant %s: %d cases, %d counterexamples (seed %u)\n", name, cases, counterexamples, seed);
    Check(cases >= INVARIANT_CASES && counterexamples == 0, name);
}

void TestAu22bLeave()
{
    constexpr std::uint32_t seed = SEED + 2202;
    Generator generator;
    generator.state = seed;
    using CooldownRules::Facts;
    using CooldownRules::Result;
    auto same = [](Result const& a, Result const& b) { return a.use == b.use && a.reason == b.reason; };
    auto press = [](Facts const& facts, bool deadly, bool guarded)
    { return CooldownRules::Decide(facts, [deadly]() { return deadly; }, [guarded]() { return guarded; }); };
    auto leave = [](Facts const& facts, bool deadly, bool guarded)
    { return CooldownRules::DecideForLeave(facts, [deadly]() { return deadly; }, [guarded]() { return guarded; }); };

    // I1: a sampled fight: the leave's answer is the press's
    int bad = 0;
    int shortHeld = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        bool deadly = false;
        bool guarded = false;
        Facts const facts = Au22bFacts(generator, true, deadly, guarded);
        Result const pressed = press(facts, deadly, guarded);
        bad += !same(leave(facts, deadly, guarded), pressed);
        shortHeld += pressed.reason == CooldownRules::Reason::Short;
    }
    Check(shortHeld > 0, "au22b: the draws reach sampled fights the rule holds as short");
    ReportAu22b("sampled: for fightS > 0 the leave's answer is CooldownRules::Decide's on the same facts",
                INVARIANT_CASES, bad, seed);

    // I2 (rule 3'): an unsampled fight is asked as the shortest hard fight the rule presses in, Decide at
    // FloorS(effectMs) and danger 1: Hard (use) exactly when the target is not guarded, else Guarded (hold), for every
    // skill, caution, serial and place; with a search over the effect's length
    bad = 0;
    int cases = 0;
    int todayShort = 0;
    int halfShort = 0;
    int round2Instance = 0;
    int round2RecentHard = 0;
    int round2Deadly = 0;
    auto hardOrGuarded = [](Result const& asked, bool guarded)
    {
        return guarded ? !asked.use && asked.reason == CooldownRules::Reason::Guarded
                       : asked.use && asked.reason == CooldownRules::Reason::Hard;
    };
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        bool deadly = false;
        bool guarded = false;
        Facts const facts = Au22bFacts(generator, false, deadly, guarded);
        Facts filled = facts;
        filled.fightS = CooldownRules::FloorS(facts.effectMs);
        filled.danger = 1.0f;
        Result const asked = leave(facts, deadly, guarded);
        bad += !same(asked, press(filled, deadly, guarded)) || !hardOrGuarded(asked, guarded);
        todayShort += press(facts, deadly, guarded).reason == CooldownRules::Reason::Short;
        Facts half = filled;
        half.fightS = filled.fightS / 2.0f;
        halfShort += press(half, deadly, guarded).reason == CooldownRules::Reason::Short;
        // mutant: the round-2 rule, the length filled and the danger left as an unsampled fight has it (0)
        Facts round2 = filled;
        round2.danger = 0.0f;
        Result const old = press(round2, deadly, guarded);
        if (!hardOrGuarded(old, guarded))
        {
            round2Instance += old.reason == CooldownRules::Reason::Instance;
            round2RecentHard += old.reason == CooldownRules::Reason::RecentHard;
            round2Deadly += old.reason == CooldownRules::Reason::Deadly;
        }
        ++cases;
    }
    for (std::uint32_t effectMs = 0; effectMs <= 120000; effectMs += 250)
        for (float const fightS : {0.0f, -0.5f, -30.0f})
        {
            Facts facts;
            facts.effectMs = effectMs;
            facts.fightS = fightS;
            bad += !hardOrGuarded(leave(facts, false, false), false) || !hardOrGuarded(leave(facts, true, true), true);
            ++cases;
        }
    ReportAu22b("unsampled: for fightS <= 0 the leave asks Decide at FloorS(effectMs), danger 1: Hard or Guarded",
                cases, bad, seed);

    // I3, I4: with nothing counted `owed` is false and the answer today's; `owed` implies stay and a leave without the
    // cooldowns, and changes nothing else of the answer
    std::uint64_t guid = 22200000;
    int none = 0;
    int owedSeen = 0;
    int mutantOwed = 0;
    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput const fight = RandomFightInput(generator, guid, 1);
        FightInput const held = WithHeld(fight, generator.Next(), FIGHT_COOLDOWNS_MAX - 2);
        none += JudgeFight(held).owed || !(JudgeFight(held) == JudgeFightToday(fight));
        FightInput counted = WithCooldown(held, COUNTED_COOLDOWN);
        if (generator.Next() % 2)
            counted = WithCooldown(counted, COUNTED_COOLDOWN);
        FightInput bare = counted;
        bare.cooldownCount = 0;
        FightAnswer const answer = JudgeFight(counted);
        FightAnswer const plain = JudgeFightPlain(counted);
        FightAnswer unnamed = answer;
        unnamed.owed = false;
        bool const leaves = JudgeFight(bare).verdict == FightVerdict::Leave;
        bool const expected = plain.verdict == FightVerdict::Stay && plain.scope == FightScope::Judged &&
                              !plain.finishing && CountedCooldowns(counted) > 0 && leaves;
        bad += !(unnamed == plain) || answer.owed != expected;
        bad += answer.owed && (answer.verdict != FightVerdict::Stay || !leaves);
        owedSeen += answer.owed;
        // mutant: owed for any stay with a counted cooldown
        mutantOwed += plain.verdict == FightVerdict::Stay && CountedCooldowns(counted) > 0 && !leaves;
    }
    std::printf("au22b reading: %d of %d fights with a counted cooldown stay owed to it\n", owedSeen, INVARIANT_CASES);
    Check(owedSeen > 0, "au22b: the draws reach a stay owed to the cooldowns");
    ReportAu22b("none: with no cooldown counted `owed` is false and the judgement equals today's", INVARIANT_CASES,
                none, seed);
    ReportAu22b("owed: `owed` implies stay and a leave without the cooldowns, and changes nothing else",
                INVARIANT_CASES, bad, seed);

    std::printf(
        "au22b mutants: the press's Decide for an unsampled fight %d, half the floor %d, owed for any counted "
        "stay %d, the round-2 rule (danger left 0) on instance %d, recent hard %d, deadly %d counterexamples\n",
        todayShort, halfShort, mutantOwed, round2Instance, round2RecentHard, round2Deadly);
    Check(todayShort > 0 && halfShort > 0 && mutantOwed > 0 && round2Instance > 0 && round2RecentHard > 0 &&
              round2Deadly > 0,
          "au22b: every mutant is caught");
}

// AU51a (§3.9; the formula note of 2026-12-22, which settled the brief's Unclear 1): the side's strength in the leave
// and the credit of a grouped fight. A unit's strength squared at its health is e = W^2 h (StrengthOf's W h^0.5).
// Judgement: A = the sum of e over the bot (FoughtWorth, the side's health), the units that fight and the members that
// stand by; the stay is (T / W)^2 e_0 / A, so every unit of one side ends at h (1 - T^2 / A). Credit: the bot's share
// sigma = e_0 / the sum of e over the bot (learned worth, start health) and the units that fought; won F^2 sigma, lost
// min(max(0, (F^2 - T^2) sigma), W^2 cost). With nobody beside, both are the rules before, bit for bit

// Learned and LearnsFrom before AU51a (9edc1d6e5), written out again: the lone lesson's reference
Worth Au51aLearnedToday(Worth const& worth, FightLesson const& fight)
{
    bool learns = fight.closed && !fight.beside && fight.enemies > 0 && fight.creaturesOnly;
    if (learns)
        learns = Lost(fight) ? LossCost(fight) >= LOSS_COST_MIN
                             : fight.startPct >= LEARN_FROM_PCT && fight.lowestPct >= 0.0f;
    if (!learns)
        return worth;
    double const w = WorthOf(worth);
    double const f = static_cast<double>(fight.strength) / 1000.0;
    double cost = 0.0;
    double beaten = f * f;
    if (Lost(fight))
    {
        double const t = fight.fled ? static_cast<double>(fight.still) / 1000.0 : 0.0;
        cost = LossCost(fight);
        beaten = std::min(std::max(0.0, f * f - t * t), w * w * cost);
    }
    else
    {
        double const start = std::clamp(static_cast<double>(fight.startPct), 0.0, 100.0) / 100.0;
        double const lowest = std::clamp(static_cast<double>(fight.lowestPct), 0.0, 100.0) / 100.0;
        cost = std::max(0.0, start - lowest);
    }
    Worth next;
    next.beaten = WORTH_DECAY * worth.beaten + beaten;
    next.spent = WORTH_DECAY * worth.spent + cost;
    return next;
}

void ReportAu51a(char const* name, int cases, int counterexamples, std::uint32_t seed)
{
    std::printf("au51a invariant %s: %d cases, %d counterexamples (seed %u)\n", name, cases, counterexamples, seed);
    Check(cases >= INVARIANT_CASES && counterexamples == 0, name);
}

// A unit's worth as the bot: a member's (MemberWorth), another player's
double Au51aWorthOf(FightMember const& unit)
{
    return unit.inGroup ? MemberWorth(unit.worthHundredths) : STRENGTH.otherPlayer;
}

// Sums holding the worth `w` exactly (beaten w^2 over spent 1)
Worth WorthAt(double w)
{
    Worth worth;
    worth.beaten = w * w;
    worth.spent = 1.0;
    return worth;
}

// A side of 2 to 5 units at 1 to 100 % health, the first fighting, each other one fighting or not
std::vector<FightMember> RandomSide(Generator& generator)
{
    std::vector<FightMember> side(2 + generator.Next() % 4);
    for (FightMember& unit : side)
    {
        unit = RandomMember(generator);
        unit.healthPct = generator.Range(1.0f, 100.0f);
        unit.worthHundredths = RandomHundredths(generator);
    }
    side[0].fights = true;
    return side;
}

// The fight as unit k of `side` judges it: k is the bot, at its worth and health with no pet and no cooldown, the
// others beside it
FightInput Rotated(FightInput fight, std::vector<FightMember> const& side, std::size_t k)
{
    fight.worth = Au51aWorthOf(side[k]);
    fight.healthPct = side[k].healthPct;
    fight.petShare = 0.0f;
    fight.petPct = 0.0f;
    fight.cooldownCount = 0;
    fight.memberCount = 0;
    for (std::size_t j = 0; j < side.size(); ++j)
        if (j != k)
            fight = WithMember(fight, side[j]);
    return fight;
}

// And its lesson: `lesson` at k's start health with the others beside it
FightLesson RotatedLesson(FightLesson lesson, std::vector<FightMember> const& side, std::size_t k)
{
    lesson.startPct = side[k].healthPct;
    lesson.memberCount = 0;
    for (std::size_t j = 0; j < side.size(); ++j)
        if (j != k)
            lesson = WithMember(lesson, side[j]);
    return lesson;
}

void TestAu51aSide()
{
    constexpr std::uint32_t seed = SEED + 5101;
    Generator generator;
    generator.state = seed;
    std::uint64_t guid = 51000000;
    auto health = [](FightInput const& fight)
    { return static_cast<double>(SidePct(fight.healthPct, fight.petShare, fight.petPct)) / 100.0; };

    // I1: nobody beside (no unit, or only idle ones): the judgement and the lesson are the rules before, bit for bit;
    // the plan's literal "h - (T / W)^2 / h" would not be
    int bad = 0;
    int literal = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput const fight = RandomFightInput(generator, guid);
        FightAnswer const today = JudgeFightToday(fight);
        bad += !(JudgeFight(fight) == today) || !(JudgeFight(WithIdle(fight, generator.Next())) == today);
        double const w = std::clamp(fight.worth, WORTH_FLOOR, WORTH_TOP);
        double const h = health(fight);
        literal +=
            today.theirs > 0 && h < 1.0 &&
            std::fabs((h - (today.theirs / 1000.0 / w) * (today.theirs / 1000.0 / w) / h) - today.stayEnd) > 1e-12;
        Worth const state = RandomState(generator);
        FightLesson lesson = generator.Next() % 2 ? RandomLesson(generator) : RandomLoss(generator);
        FightMember stood = RandomMember(generator);
        stood.fights = false;
        Worth const before = Au51aLearnedToday(state, lesson);
        bad += !SameWorth(Learned(state, lesson), before) ||
               !SameWorth(Learned(state, WithIdle(lesson, generator.Next())), before) ||
               !SameWorth(Learned(state, WithMember(lesson, stood)), before) || LessonShare(state, lesson) != 1.0;
    }
    ReportAu51a("lone: with nobody beside the judgement and the lesson equal the rules before, bit for bit",
                INVARIANT_CASES, bad, seed);
    Check(literal > 0, "au51a mutant: the plan's literal h - (T / W)^2 / h is caught by the lone invariant");

    // I2: one side judged by each of its units in turn ends each at the same share of its health, 1 - T^2 / A; the
    // brief's proposal (the bot's own term W^2, unweighted by its health) is caught
    bad = 0;
    int unweighted = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput const fight = RandomFightInput(generator, guid, 1);
        std::vector<FightMember> side = RandomSide(generator);
        for (FightMember& unit : side)
            unit.fights = true;
        double first = 0.0;
        double firstMutant = 0.0;
        for (std::size_t k = 0; k < side.size(); ++k)
        {
            FightInput const rotated = Rotated(fight, side, k);
            FightAnswer const answer = JudgeFight(rotated);
            double const h = health(rotated);
            double const ratio = answer.stayEnd / h;
            double const w = Au51aWorthOf(side[k]);
            double others = 0.0;
            for (std::uint8_t j = 0; j < rotated.memberCount; ++j)
                others += MemberTerm(rotated.members[j]);
            double const t = answer.theirs / 1000.0;
            double const mutant = (h - (t / w) * (t / w) * (w * w / (w * w + others))) / h;
            if (k == 0)
            {
                first = ratio;
                firstMutant = mutant;
            }
            // relative: 1 - T^2 / A reaches thousands against a strong pull
            bad += std::fabs(ratio - first) > 1e-12 * std::max(1.0, std::fabs(first)) || answer.stayEnd > h;
            unweighted += std::fabs(mutant - firstMutant) > 1e-12 * std::max(1.0, std::fabs(firstMutant));
        }
    }
    ReportAu51a("symmetry: each unit of one side, judging it, ends at the same share of its health", INVARIANT_CASES,
                bad, seed);
    Check(unweighted > 0, "au51a mutant: the bot's own term unweighted by its health is caught by the symmetry");

    // I3, I4: a unit that fights (a member at its worth, another player at otherPlayer) never lowers the stay end and
    // raises it when there is a price, a stronger one more; a dead or idle one adds exactly nothing; the end never
    // passes the bot's own health; nothing but the stay end moves, and never stay to leave
    bad = 0;
    int turned = 0;
    int leaves = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput fight = RandomFightInput(generator, guid, 1);
        std::uint32_t const already = generator.Next() % 4;
        for (std::uint32_t k = 0; k < already; ++k)
            fight = WithMember(fight, RandomMember(generator));
        fight.helped = false;
        FightMember add = RandomMember(generator);
        add.fights = !add.inGroup || generator.Next() % 3 != 0;
        add.standsBy = add.inGroup && !add.fights;
        add.healthPct = generator.Range(1.0f, 50.0f);
        FightMember stronger = add;
        stronger.healthPct = add.healthPct + generator.Range(1.0f, 50.0f);
        FightMember dead = add;
        dead.healthPct = 0.0f;
        FightMember idle = add;
        idle.fights = idle.standsBy = false;
        FightAnswer const base = JudgeFight(fight);
        FightAnswer const with = JudgeFight(WithMember(fight, add));
        FightAnswer const more = JudgeFight(WithMember(fight, stronger));
        double const h = health(fight);
        bad += with.stayEnd < base.stayEnd || more.stayEnd < with.stayEnd;
        bad += base.theirs > 0 && (!(with.stayEnd > base.stayEnd) || !(more.stayEnd > with.stayEnd));
        bad += !(JudgeFight(WithMember(fight, dead)) == base) || !(JudgeFight(WithMember(fight, idle)) == base);
        for (FightAnswer const& answer : {base, with, more})
            bad += answer.stayEnd > h;
        for (FightAnswer const& answer : {with, more})
        {
            bad += answer.leaveEnd != base.leaveEnd || answer.cost != base.cost || answer.theirs != base.theirs ||
                   answer.scope != base.scope || answer.chasers != base.chasers || answer.ours != base.ours ||
                   answer.timerSeconds != base.timerSeconds || answer.still != base.still;
            bad += answer.verdict == FightVerdict::Leave && base.verdict != FightVerdict::Leave;
        }
        turned += base.verdict == FightVerdict::Leave && with.verdict == FightVerdict::Stay;
        leaves += with.verdict == FightVerdict::Leave;
    }
    std::printf("au51a reading: a unit beside turned %d of %d leaves to stay; %d fights with one beside still left\n",
                turned, INVARIANT_CASES, leaves);
    Check(turned > 0 && leaves > 0,
          "au51a: the draws see a unit beside turn a leave, and a bot with a known ally beside still leave");
    ReportAu51a(
        "help: a unit beside never lowers the stay end, raises it, a stronger more, a dead or idle one "
        "nothing; the end stays at or below the bot's health; never stay to leave",
        INVARIANT_CASES, bad, seed);

    // I5: no credit is created: over one side, the shares of the units that fought sum to 1; the members' F_i^2 sum
    // to F^2 at most, exactly with no other player among them. Mutants: credited whole to each, a member counted twice
    bad = 0;
    int whole = 0;
    int twice = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        std::vector<FightMember> const side = RandomSide(generator);
        FightLesson const lesson = Lesson(1 + generator.Next() % 8000, 100.0f, generator.Range(0.0f, 90.0f));
        double const f = lesson.strength / 1000.0;
        double sum = 0.0;
        double members = 0.0;
        double doubled = 0.0;
        int credited = 0;
        bool other = false;
        for (std::size_t k = 0; k < side.size(); ++k)
        {
            if (!side[k].fights)
                continue;
            FightLesson const rotated = RotatedLesson(lesson, side, k);
            Worth const state = WorthAt(Au51aWorthOf(side[k]));
            double const share = LessonShare(state, rotated);
            sum += share;
            ++credited;
            other = other || !side[k].inGroup;
            if (side[k].inGroup)
            {
                members += f * f * share;
                if (rotated.startPct >= LEARN_FROM_PCT)
                    bad += std::fabs((Learned(state, rotated).beaten - WORTH_DECAY * state.beaten) - f * f * share) >
                           1e-9 * std::max(1.0, f * f);
            }
            doubled += LessonShare(state, WithMember(rotated, side[(k + 1) % side.size()]));
        }
        bad += std::fabs(sum - 1.0) > 1e-12 || members > f * f * (1.0 + 1e-12) ||
               (!other && std::fabs(members - f * f) > 1e-12 * std::max(1.0, f * f));
        whole += credited > 1 && std::fabs(credited - 1.0) > 1e-12;
        twice += std::fabs(doubled - 1.0) > 1e-12;
    }
    ReportAu51a("credit: the shares of the units that fought sum to 1, the members' F_i^2 to F^2 at most",
                INVARIANT_CASES, bad, seed);
    std::printf("au51a mutants: credited whole to each %d, a member counted twice %d counterexamples\n", whole, twice);
    Check(whole > 0 && twice > 0, "au51a mutants: whole credit to each and a member counted twice are caught");

    // I6: two equal bots at equal health each learn against F^2 / 2
    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        std::uint32_t const hundredths = RandomHundredths(generator);
        float const pct = generator.Range(90.0f, 100.0f);
        FightLesson const lesson = WithMember(Lesson(1 + generator.Next() % 8000, pct, generator.Range(0.0f, pct)),
                                              FightMember{hundredths, pct, true, true, false});
        Worth const state = WorthAt(MemberWorth(hundredths));
        double const f = lesson.strength / 1000.0;
        bad += std::fabs(LessonShare(state, lesson) - 0.5) > 1e-12 ||
               std::fabs((Learned(state, lesson).beaten - WORTH_DECAY * state.beaten) - f * f / 2.0) >
                   1e-9 * std::max(1.0, f * f);
    }
    ReportAu51a("pair: two equal bots at equal health each learn against F^2 / 2", INVARIANT_CASES, bad, seed);

    // I7 (AU3c's I2 and I1, per member): a fight spent as the side's strength predicts, c_k = h_k F^2 / A won or
    // h_k (F^2 - T^2) / A lost, leaves each member's worth where it was, at unequal healths (within 1e-6: the lesson
    // holds its healths in float percent); a loss never raises a worth. The brief's credit over the unweighted W^2 is
    // caught
    bad = 0;
    int checked = 0;
    int plain = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        std::vector<FightMember> side = RandomSide(generator);
        for (FightMember& unit : side)
            unit.fights = true;
        double sum = 0.0;
        double squares = 0.0;
        for (FightMember const& unit : side)
        {
            sum += MemberTerm(unit);
            squares += Au51aWorthOf(unit) * Au51aWorthOf(unit);
        }
        std::uint32_t const strength = std::max<std::uint32_t>(
            1, static_cast<std::uint32_t>(
                   std::lround(1000.0 * std::sqrt(static_cast<double>(generator.Range(0.1f, 0.9f)) * sum))));
        double const f = strength / 1000.0;
        std::uint32_t const still = static_cast<std::uint32_t>(
            std::lround(1000.0 * f * std::sqrt(static_cast<double>(generator.Range(0.0f, 0.9f)))));
        double const t = still / 1000.0;
        for (std::size_t k = 0; k < side.size(); ++k)
        {
            if (!side[k].inGroup)
                continue;
            double const w = Au51aWorthOf(side[k]);
            double const h = side[k].healthPct / 100.0;
            Worth const state = WorthAt(w);
            double const won = h * f * f / sum;
            FightLesson wonLesson = Lesson(strength, side[k].healthPct, side[k].healthPct - 100.0f * won);
            wonLesson = RotatedLesson(wonLesson, side, k);
            if (LearnsFrom(wonLesson))
            {
                ++checked;
                bad += std::fabs(WorthOf(Learned(state, wonLesson)) - w) > 1e-6 * w;
                double const share = w * w / squares;
                double const mutant = std::sqrt((WORTH_DECAY * w * w + f * f * share) / (WORTH_DECAY + won));
                plain += std::fabs(mutant - w) > 1e-6 * w;
            }
            double const lost = h * (f * f - t * t) / sum;
            FightLesson lostLesson = Lesson(strength, side[k].healthPct, 0.0f);
            lostLesson.fled = true;
            lostLesson.still = still;
            lostLesson.takePct = side[k].healthPct - 100.0f * static_cast<float>(lost);
            lostLesson = RotatedLesson(lostLesson, side, k);
            if (LearnsFrom(lostLesson))
            {
                ++checked;
                bad += std::fabs(WorthOf(Learned(state, lostLesson)) - w) > 1e-6 * w;
            }
        }
        Worth const state = RandomState(generator);
        FightLesson loss = RandomLoss(generator);
        std::uint32_t const beside = 1 + generator.Next() % 4;
        for (std::uint32_t k = 0; k < beside; ++k)
            loss = WithMember(loss, RandomMember(generator));
        bad += WorthOf(Learned(state, loss)) > WorthOf(state) + 1e-12;
    }
    std::printf("au51a reading: %d member lessons spent as predicted; the unweighted credit moved %d of them\n",
                checked, plain);
    Check(checked > INVARIANT_CASES && plain > 0,
          "au51a: the draws reach member lessons, and the unweighted credit mutant is caught");
    ReportAu51a("predicted: a fight spent as the side predicts leaves each member's worth; a loss never raises one",
                INVARIANT_CASES, bad, seed);

    // I8: a member that stands by counts in the judgement and not in the credit; an ally of unknown strength
    // (`helped`) keeps the scope; a fight in an instance and one with a player among the enemies teach nothing
    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput fight = RandomFightInput(generator, guid, 1);
        fight.helped = false;
        FightMember stood = RandomMember(generator);
        stood.inGroup = true;
        stood.fights = false;
        stood.standsBy = true;
        stood.healthPct = generator.Range(1.0f, 100.0f);
        FightAnswer const lone = JudgeFight(fight);
        FightAnswer const beside = JudgeFight(WithMember(fight, stood));
        bad += lone.theirs > 0 && !(beside.stayEnd > lone.stayEnd);
        FightInput helped = WithMember(fight, stood);
        helped.helped = true;
        FightAnswer const unknown = JudgeFight(helped);
        bad += !fight.player && (unknown.scope != FightScope::Helped || unknown.verdict == FightVerdict::Leave);
        Worth const state = RandomState(generator);
        FightLesson lesson = generator.Next() % 2 ? RandomLesson(generator) : RandomLoss(generator);
        bad += !SameWorth(Learned(state, WithMember(lesson, stood)), Learned(state, lesson));
        lesson.beside = false;
        lesson.creaturesOnly = true;
        FightMember fought = stood;
        fought.fights = true;
        FightLesson grouped = WithMember(lesson, fought);
        grouped.beside = false;
        FightLesson instanced = grouped;
        instanced.instanced = true;
        FightLesson player = grouped;
        player.creaturesOnly = false;
        bad += LearnsFrom(instanced) || LearnsFrom(player) || !SameWorth(Learned(state, instanced), state) ||
               !SameWorth(Learned(state, player), state);
        bad += LearnsFrom(grouped) != LearnsFrom(lesson);
    }
    FightLesson const won = WithMember(Lesson(2000, 100.0f, 60.0f), FightMember{300, 100.0f, true, true, false});
    FightLesson instancedWon = won;
    instancedWon.instanced = true;
    bad += std::strcmp(LessonWord(won, false, false, false), "learned") != 0 ||
           std::strcmp(LessonWord(instancedWon, false, false, false), "instance") != 0;
    ReportAu51a(
        "sets: standing by counts in the judgement, not the credit; unknown help keeps the scope; an instance "
        "and a player teach nothing",
        INVARIANT_CASES, bad, seed);
}

// AU51a over the recorded fights (aw-fights.tsv, aw-fights-fled.tsv), each bot's fights in time order: every lesson
// as the rows record it (nobody beside: the members only as `beside`) learns as before, bit for bit. Grouped rows (a
// member in the scene) are counted apart: judged with the members at the prior worth and full health, and taught
// with them, against the rules before (helped: never left; beside: never learned)
void TestAu51aReplay(char const* file, char const* fledFile)
{
    int lessons = 0;
    int differ = 0;
    int grouped = 0;
    int leaveNow = 0;
    int raised = 0;
    int learnNow = 0;
    for (char const* path : {file, fledFile})
    {
        std::vector<WorthRow> rows;
        if (!ReadWorthRows(path, rows))
        {
            Check(false, "au51a replay: the recorded-fight files are read");
            return;
        }
        std::stable_sort(rows.begin(), rows.end(), [](WorthRow const& a, WorthRow const& b)
                         { return std::tie(a.segment, a.bot, a.t) < std::tie(b.segment, b.bot, b.t); });
        Worth now;
        std::pair<int, long long> who{-1, -1};
        for (WorthRow const& row : rows)
        {
            if (std::make_pair(row.segment, row.bot) != who)
            {
                now = Worth{};
                who = {row.segment, row.bot};
            }
            for (bool const sceneOnly : {true, false})
            {
                FightLesson lesson = ReplayLesson(row, sceneOnly);
                lesson.gear = WholeGear(static_cast<std::uint32_t>(++lessons));
                differ += !SameWorth(Learned(now, lesson), Au51aLearnedToday(now, lesson));
            }
            FightLesson const lesson = ReplayLesson(row, true);
            if (row.members > 0)
            {
                ++grouped;
                FightInput fight;
                fight.worth = WorthOf(now);
                fight.healthPct = row.hp;
                for (ReplayEnemy const& enemy : row.enemies)
                {
                    if (fight.count >= FIGHT_UNITS_MAX)
                        break;
                    FightUnit& unit = fight.units[fight.count];
                    unit.guid = ++fight.count;
                    unit.levelDiff = static_cast<std::int16_t>(enemy.diff);
                    unit.rank = enemy.rank;
                }
                fight.player = !lesson.creaturesOnly;
                FightInput side = fight;
                FightLesson taught = lesson;
                taught.beside = false;
                for (int k = 0; k < row.members; ++k)
                {
                    side = WithMember(side, FightMember{0, 100.0f, true, true, false});
                    taught = WithMember(taught, FightMember{0, row.hp, true, true, false});
                }
                fight.helped = true;
                FightAnswer const sided = JudgeFight(side);
                leaveNow += sided.verdict == FightVerdict::Leave;
                fight.helped = false;
                raised += sided.stayEnd > JudgeFight(fight).stayEnd;
                learnNow += LearnsFrom(taught) && !LearnsFrom(lesson);
            }
            now = Learned(now, lesson);
        }
    }
    std::printf(
        "au51a replay: %d lessons, %d differ from the rule before; grouped apart: %d rows with a member in the "
        "scene, %d would leave now (helped: none did), %d judge a higher stay end, %d lessons learn now\n",
        lessons, differ, grouped, leaveNow, raised, learnNow);
    Check(lessons > 0 && differ == 0, "au51a replay: with nobody beside the recorded lessons learn exactly as before");
}

// AU23b (AU.25): the gear's factor on the worth the bot fights with, and its square out of the lesson. The recorded
// fights carry it too: JudgeTwinned and TestAu51aReplay judge and teach each with a whole set's factor
template <typename LearnFn>
int Au23bPredictedBreaks(LearnFn learn, std::uint32_t seed)
{
    Generator generator;
    generator.state = seed;
    int bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        // A state held at an end is drawn again: its sums are not W's
        Worth state = RandomState(generator);
        while (std::fabs(std::sqrt(state.beaten / state.spent) - WorthOf(state)) > 1e-9)
            state = RandomState(generator);
        double const w = WorthOf(state);
        double const gear = generator.Range(static_cast<float>(GearLevelRules::GEAR_FACTOR_FLOOR), 0.99f);
        // Priced so that the fight costs 6 to 90 % at the worth fought with; every other one beside a member
        double const cost = generator.Range(0.06f, 0.9f);
        FightLesson fight = Lesson(0, 100.0f, static_cast<float>(100.0 * (1.0 - cost)));
        if (i % 2)
            fight = WithMember(fight, FightMember{RandomHundredths(generator), 100.0f, true, true, false});
        double side = w * gear * w * gear;
        for (std::uint8_t k = 0; k < fight.memberCount; ++k)
            side += MemberTerm(fight.members[k]);
        fight.strength = static_cast<std::uint32_t>(std::lround(1000.0 * std::sqrt(cost * side)));
        fight.gear = gear;
        FightLesson fled = fight;
        fled.fled = true;
        fled.takePct = fight.lowestPct;
        // The strength is whole thousandths, so the worth may move by that rounding
        double const slack = 2.0 * w / fight.strength;
        bad +=
            std::fabs(WorthOf(learn(state, fight)) - w) > slack || std::fabs(WorthOf(learn(state, fled)) - w) > slack;
    }
    return bad;
}

void ReportAu23b(char const* name, int cases, int counterexamples, std::uint32_t seed)
{
    std::printf("au23b invariant %s: %d cases, %d counterexamples (seed %u)\n", name, cases, counterexamples, seed);
    Check(cases >= INVARIANT_CASES && counterexamples == 0, name);
}

void TestAu23bGear()
{
    constexpr std::uint32_t seed = SEED + 232;
    Generator generator;
    generator.state = seed;
    std::uint64_t guid = 1;
    int whole = 0;
    int taught = 0;
    int raises = 0;
    int below = 0;
    int clampedAway = 0;
    int above = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        std::uint32_t const draw = generator.Next();
        FightInput fight = RandomFightInput(generator, guid, 1);
        whole += !(JudgeFightToday(fight) ==
                   [&]
                   {
                       FightInput geared = fight;
                       geared.gear = WholeGear(draw);
                       return JudgeFight(geared);
                   }());
        std::uint32_t const entries = generator.Next() % (FIGHT_COOLDOWNS_MAX + 1);
        for (std::uint32_t k = 0; k < entries; ++k)
            fight = WithCooldown(fight, generator.Next() % 2 ? COUNTED_COOLDOWN : RandomCooldown(generator));
        for (std::uint32_t k = generator.Next() % 3; k > 0; --k)
            fight = WithMember(fight, RandomMember(generator));
        fight.gear = WholeGear(draw);
        whole += FoughtWorth(fight) != Au22aWorth(fight);

        Worth const state = RandomState(generator);
        FightLesson lesson = generator.Next() % 2 ? RandomLesson(generator) : RandomLoss(generator);
        lesson.gear = WholeGear(draw);
        taught += !SameWorth(Learned(state, lesson), Au51aLearnedToday(state, lesson));

        FightInput higher = fight;
        FightInput lower = fight;
        higher.gear = generator.Range(static_cast<float>(GearLevelRules::GEAR_FACTOR_FLOOR), 1.0f);
        lower.gear =
            generator.Range(static_cast<float>(GearLevelRules::GEAR_FACTOR_FLOOR), static_cast<float>(higher.gear));
        FightAnswer const high = JudgeFight(higher);
        FightAnswer const low = JudgeFight(lower);
        raises += low.stayEnd > high.stayEnd + 1e-12 || low.ours > high.ours;
        below += std::fabs(FoughtWorth(lower) - Au22aWorth(lower) * lower.gear) > 1e-12;
        clampedAway += FoughtWorth(lower) < WORTH_FLOOR;
        lesson.gear = lower.gear;
        above += Lost(lesson) && WorthOf(Learned(state, lesson)) > WorthOf(state) + 1e-12;
    }
    ReportAu23b("whole gear: every judgement and the worth fought with equal the rule before", INVARIANT_CASES, whole,
                seed);
    ReportAu23b("whole gear: every lesson equals the rule before", INVARIANT_CASES, taught, seed);
    ReportAu23b("a lower factor never raises the stay end or `ours`", INVARIANT_CASES, raises, seed);
    ReportAu23b("the factor applies after the worth's holds", INVARIANT_CASES, below, seed);
    Check(clampedAway > 0, "au23b: the draws reach worths below the learned worth's floor");
    ReportAu23b("a fight lost in broken gear never raises the learned worth", INVARIANT_CASES, above, seed);
    ReportAu23b("a fight in broken gear that went as predicted leaves the learned worth", INVARIANT_CASES,
                Au23bPredictedBreaks(Learned, seed + 1), seed + 1);
    int const caught = Au23bPredictedBreaks(
        [](Worth const& worth, FightLesson fight)
        {
            fight.gear = 1.0;
            return Learned(worth, fight);
        },
        seed + 1);
    Check(caught > 0, "au23b mutant: a lesson that ignores the gear is caught");
}

// The judgement with the price before AT4a, each unit's strength summed whatever its state, and otherwise as
// JudgeFight: the replay compares the two prices (AT4b). `before`: also the leave before AT5a (rule (a): the units not
// taken at the reserve, no margin), as retreat.py judged
FightAnswer JudgeFightSummed(FightInput const& fight, bool before = false)
{
    FightAnswer answer = JudgeFight(fight);
    answer.theirs = 0;
    for (std::uint8_t i = 0; i < fight.count; ++i)
    {
        FightUnit const& unit = fight.units[i];
        double const base = STRENGTH.rank[std::min(static_cast<std::size_t>(unit.rank), STRENGTH.rank.size() - 1)];
        answer.theirs += Strength(base, unit.levelDiff, unit.healthPct);
    }
    double const worth = std::clamp(fight.worth, WORTH_FLOOR, WORTH_TOP);
    double const health = static_cast<double>(SidePct(fight.healthPct, fight.petShare, fight.petPct)) / 100.0;
    double const stay = (answer.theirs / 1000.0 / worth) * (answer.theirs / 1000.0 / worth);
    answer.stayEnd = health - stay;
    FlightForecast const forecast = ForecastFlight(JudgedChasers(fight), JudgedSelf(fight), FlightTools{}, 0);
    answer.verdict = TakesFlight(answer, forecast) ? FightVerdict::Leave : FightVerdict::Stay;
    if (before)
    {
        answer.finishing = false;
        bool const lost =
            answer.scope == FightScope::Judged && answer.chaserCount > 0 && !Takes(answer.ours, answer.theirs);
        answer.verdict = lost && forecast.lives && std::max(0.0, answer.leaveEnd) > std::max(0.0, answer.stayEnd)
                             ? FightVerdict::Leave
                             : FightVerdict::Stay;
    }
    return answer;
}

void ReportAt4(char const* name, int cases, int counterexamples, std::uint32_t seed)
{
    std::printf("AT4a invariant %s: %d cases, %d counterexamples (seed %u)\n", name, cases, counterexamples, seed);
    Check(cases >= INVARIANT_CASES && counterexamples == 0, name);
}

// One unit in four does not act: it flees or a control effect holds it, priced alike
FightUnit WithActing(FightUnit unit, Generator& generator)
{
    if (generator.Next() % 4 == 0)
        unit.acting = generator.Next() % 2 ? Acting::Flees : Acting::Held;
    return unit;
}

FightInput WithActing(FightInput fight, Generator& generator)
{
    for (std::uint8_t i = 0; i < fight.count; ++i)
        fight.units[i] = WithActing(fight.units[i], generator);
    return fight;
}

double SquaredOf(FightInput const& fight)
{
    std::array<PricedUnit, FIGHT_UNITS_MAX> units{};
    for (std::uint8_t i = 0; i < fight.count; ++i)
        units[i] = PricedOf(fight.units[i]);
    return PriceSquared(units.data(), fight.count);
}

bool SameSquare(double a, double b) { return std::fabs(a - b) <= 1e-9 * std::max(1.0, std::fabs(b)); }

// AT4a (§3.3, AT.6): the fight's price by numbers worked by hand
void TestAt4aNamed()
{
    FightInput fight;
    fight.worth = 2.0;
    fight.count = 2;
    fight.units[0].guid = 1;
    fight.units[1].guid = 2;
    Check(PriceOf(fight) == 1732 && JudgeFightSummed(fight).theirs == 2000,
          "AT4a named: two creatures of level at full health weigh the root of 1 + 2, not 2: the first lives through "
          "both kills");
    fight.count = 3;
    fight.units[2].guid = 3;
    Check(PriceOf(fight) == 2449, "AT4a named: three weigh the root of 1 + 2 + 3");
    fight.count = 2;
    fight.units[0].rank = Rank::Elite;
    fight.units[0].healthPct = 50.0f;
    FightInput swapped = fight;
    std::swap(swapped.units[0], swapped.units[1]);
    Check(PriceOf(fight) == 2000 && PriceOf(swapped) == 2000,
          "AT4a named: an elite at half health dies first (the lower share): 2 x 1 + 1 x 2 = 4, not the other order's "
          "5, in either input order");
    fight.units[0] = FightUnit{};
    fight.units[0].guid = 1;
    fight.units[1].acting = Acting::Held;
    bool held = PriceOf(fight) == 1414;
    fight.units[1].acting = Acting::Flees;
    held = held && PriceOf(fight) == 1414;
    fight.units[0].acting = Acting::Held;
    held = held && PriceOf(fight) == 1414;
    Check(held, "AT4a named: one that cannot act (held or fleeing) costs its own kill alone, after the others: 1 + 1");
    fight.count = 1;
    fight.units[0].healthPct = 37.0f;
    Check(PriceOf(fight) == Strength(1.0, 0, 37.0f) && PriceOf(FightInput{}) == 0,
          "AT4a named: one unit prices as its strength, held or not; no unit 0");
}

// AT4a: the price's invariants over generated fights
void TestAt4aPrice()
{
    constexpr std::uint32_t seed = SEED + 4001;
    Generator generator;
    generator.state = seed;
    std::uint64_t guid = 4001000;

    int bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput fight = RandomFightInput(generator, guid, 1);
        fight.count = 1;
        fight.units[0] = WithActing(fight.units[0], generator);
        FightUnit const& unit = fight.units[0];
        std::uint32_t const strength =
            Strength(STRENGTH.rank[static_cast<std::size_t>(unit.rank)], unit.levelDiff, unit.healthPct);
        bad += PriceOf(fight) != strength || !(JudgeFight(fight) == JudgeFightSummed(fight));
        fight.units[0].acting = Acting::Acts;
        Picture const picture = FightPicture(fight);
        bad += JudgeTarget(picture, THE_BOT, 0, UnitList{}).weight != StrengthAt(picture, 0) ||
               JudgeTarget(picture, THE_BOT, 0, UnitList{}, true).weight != StrengthAt(picture, 0);
    }
    ReportAt4(
        "price-one: one enemy prices as its strength at every health and state; the judgement and `target` "
        "answer as with the summed price",
        INVARIANT_CASES, bad, seed);

    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput const fight = WithActing(RandomFightInput(generator, guid, 1), generator);
        std::uint32_t const before = PriceOf(fight);
        std::size_t const j = generator.Next() % fight.count;
        FightInput more = fight;
        more.units[more.count++] = WithActing(RandomFightUnit(generator, guid++), generator);
        FightInput healthier = fight;
        healthier.units[j].healthPct = generator.Range(fight.units[j].healthPct, 100.0f);
        FightInput acting = fight;
        acting.units[j].acting = Acting::Acts;
        FightInput held = fight;
        held.units[j].acting = Acting::Held;
        bad +=
            PriceOf(more) < before || PriceOf(healthier) < before || PriceOf(acting) < before || PriceOf(held) > before;
        bad += JudgeFight(more).stayEnd > JudgeFight(fight).stayEnd;
    }
    ReportAt4(
        "price-rises: one more enemy, more health or an enemy that acts again never lowers the price; one that "
        "stops acting never raises it",
        INVARIANT_CASES, bad, seed);

    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput const fight = WithActing(RandomFightInput(generator, guid), generator);
        FightUnit unit = RandomFightUnit(generator, guid++);
        unit.acting = generator.Next() % 2 ? Acting::Flees : Acting::Held;
        FightInput with = fight;
        with.units[with.count++] = unit;
        double const own = PricedOf(unit).strength;
        FightInput acts = with;
        acts.units[acts.count - 1].acting = Acting::Acts;
        bad += !SameSquare(SquaredOf(with), SquaredOf(fight) + own * own) || PriceOf(with) > PriceOf(acts);
    }
    ReportAt4("price-held: an enemy that cannot act adds only its own kill, and never more than acting would",
              INVARIANT_CASES, bad, seed);

    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput const fight = WithActing(RandomFightInput(generator, guid), generator);
        FightInput const shuffled = ShuffledFight(fight, generator);
        bad += PriceOf(fight) != PriceOf(shuffled) || !(JudgeFight(fight) == JudgeFight(shuffled));
    }
    ReportAt4("price-order: the order of the input units changes neither the price nor the judgement", INVARIANT_CASES,
              bad, seed);

    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput const fight = WithActing(RandomFightInput(generator, guid), generator);
        double const reference = ReferencePriceSquared(fight);
        bad +=
            !SameSquare(SquaredOf(fight), reference) || std::fabs(PriceOf(fight) - std::sqrt(reference)) > 0.5 + 1e-6;
    }
    ReportAt4(
        "price-cheapest: the price is the cheapest of every kill order (the lowest health share first), with the "
        "units that cannot act last, each for its own kill",
        INVARIANT_CASES, bad, seed);
}

// AW15's replay (§3.10 *The replay*), retreat.py's staged row with the take at 0 s, rule `paid`, health by `damage`,
// line RESERVE: each bot's fights in time order, its worth from the earlier ones (Learned); retreat.py's estimates
// (kill_k, trajectory, maybe_left) here only, and the real JudgeFight at each moment
struct RetreatEnemy
{
    int diff = 0;
    Rank rank = Rank::Normal;
    int utype = 0;
    double secs = 0.0;
};

struct RetreatRow
{
    long long bot = 0;
    long long t = 0;
    bool alive = false;
    bool died = false;
    double length = 0.0;
    int level = 0;
    int playerClass = 0;
    double hp = 0.0;
    bool helped = false;
    double lowest = 0.0;
    std::vector<RetreatEnemy> enemies;
    double worth = 0.0;
    int casters = 0;  // the fixture's casters (the mana reading); which enemies they were is not recorded
};

// worth.py's unit() at full health, retreat.py's full(): what a creature's blows weigh
double RetreatFull(RetreatEnemy const& enemy)
{
    return STRENGTH.rank[static_cast<std::size_t>(enemy.rank)] * std::pow(1.2, std::clamp(enemy.diff, -20, 20));
}

double RetreatMedian(std::vector<double> values)
{
    std::sort(values.begin(), values.end());
    std::size_t const n = values.size();
    return n % 2 ? values[n / 2] : (values[n / 2 - 1] + values[n / 2]) / 2.0;
}

// retreat.py's trajectory and decide: the fight's moments (the open, each join, each fall of FIGHT_JUDGE_STEP) under
// the health spread over the enemies' damage seconds and the kill order of K; the answer at the first moment the rule
// leaves, else a stay
// AS28: `casterPace` above 0 makes the row's first `casters` enemies in joining order casters of 30 yd reach at that
// pace, the bot 5 yd from them (the fixture names neither which enemies cast nor any place)
// AT4a: `summed` judges by the price before AT4a and the leave before AT5a (JudgeFightSummed), as retreat.py did
FightAnswer RetreatDecide(RetreatRow const& row, double k, float casterPace = 0.0f, bool summed = false)
{
    constexpr double DT = 0.25;
    std::vector<RetreatEnemy> en = row.enemies;
    std::stable_sort(en.begin(), en.end(),
                     [](RetreatEnemy const& a, RetreatEnemy const& b) { return a.secs < b.secs; });
    double const length = std::max(DT, row.length);
    std::vector<double> u0;
    double total = 0.0;
    for (RetreatEnemy const& enemy : en)
    {
        u0.push_back(RetreatFull(enemy));
        total += u0.back() * u0.back();
    }
    if (total > 0.0)
        k = row.died ? std::max(k, 1.2 * length / total) : std::min(k, length / total);
    std::vector<double> life;
    for (double u : u0)
        life.push_back(k * u * u);
    std::vector<double> rem = life;
    struct Step
    {
        double t;
        double a;
        std::vector<std::pair<std::size_t, double>> here;  // an enemy and its health share
    };
    std::vector<Step> steps;
    double a = 0.0;
    for (double t = 0.0; t < length + 1e-9; t += DT)
    {
        Step step{t, a, {}};
        for (std::size_t i = 0; i < en.size(); ++i)
            if (en[i].secs <= t + 1e-9 && rem[i] > 0.0)
                step.here.emplace_back(i, life[i] > 0.0 ? std::max(0.0, rem[i]) / life[i] : 0.0);
        if (!step.here.empty())
        {
            rem[step.here[0].first] -= DT;
            double sum = 0.0;
            for (auto const& [i, share] : step.here)
                sum += RetreatFull(en[i]);
            a += DT * sum;
        }
        steps.push_back(step);
    }
    double const h0 = row.hp / 100.0;
    double const hEnd = row.died ? 0.0 : std::max(0.0, row.lowest) / 100.0;
    double const aEnd = std::max(a, 1e-9);
    double lastH = 0.0;
    bool any = false;
    std::size_t seen = 0;
    for (Step const& step : steps)
    {
        double const h = h0 - (h0 - hEnd) * (step.a / aEnd);
        std::size_t joined = 0;
        for (RetreatEnemy const& enemy : en)
            joined += enemy.secs <= step.t + 1e-9;
        if (any && joined <= seen && lastH - h < FIGHT_JUDGE_STEP)
            continue;
        FightInput fight;
        fight.why = !any ? FightWhy::Open : joined > seen ? FightWhy::Joined : FightWhy::Hurt;
        any = true;
        lastH = h;
        seen = joined;
        fight.healthPct = static_cast<float>(h * 100.0);
        fight.worth = row.worth;
        fight.playerClass = static_cast<std::uint8_t>(row.playerClass);
        fight.level = static_cast<std::uint8_t>(row.level);
        for (auto const& [i, share] : step.here)
        {
            if (fight.count >= FIGHT_UNITS_MAX)
                break;
            FightUnit& unit = fight.units[fight.count++];
            unit.guid = i + 1;
            unit.levelDiff = static_cast<std::int16_t>(en[i].diff);
            unit.rank = en[i].rank;
            unit.healthPct = static_cast<float>(share * 100.0);
            if (casterPace > 0.0f && static_cast<int>(i) < row.casters)
            {
                unit.casts = true;
                unit.reachYards = 30.0f;
                unit.pace = casterPace;
                fight.x = 5.0f;
            }
        }
        FightAnswer const answer = summed ? JudgeFightSummed(fight, true) : JudgeTwinned(fight);
        if (answer.verdict == FightVerdict::Leave)
            return answer;
    }
    return FightAnswer{};
}

void TestAw56Replay(char const* file)
{
    std::ifstream in(file);
    std::string line;
    if (!in || !std::getline(in, line))
    {
        Check(false, "AW56 replay: tests/data/aw-fights.tsv is read");
        return;
    }
    std::vector<std::string> const head = Cells(line, '\t');
    std::array<char const*, 12> const names{"bot",        "t",           "outcome",   "length_s",   "level", "class",
                                            "group_size", "scene_group", "lowest_hp", "enemy_list", "hp",    "casters"};
    std::array<std::size_t, 12> col{};
    for (std::size_t k = 0; k < names.size(); ++k)
    {
        int const at = ColumnOf(head, names[k]);
        if (at < 0)
        {
            Check(false, "AW56 replay: the fixture names the columns the replay reads");
            return;
        }
        col[k] = static_cast<std::size_t>(at);
    }
    std::vector<RetreatRow> rows;
    while (std::getline(in, line))
    {
        std::vector<std::string> const cells = Cells(line, '\t');
        if (cells.size() != head.size())
            continue;
        RetreatRow row;
        row.bot = std::atoll(cells[col[0]].c_str());
        row.t = std::atoll(cells[col[1]].c_str());
        row.alive = cells[col[2]] == "alive";
        row.died = cells[col[2]] == "died";
        row.length = std::atof(cells[col[3]].c_str());
        row.level = std::atoi(cells[col[4]].c_str());
        row.playerClass = std::atoi(cells[col[5]].c_str());
        row.helped = std::atoi(cells[col[7]].c_str()) > 0 || std::atoi(cells[col[6]].c_str()) > 1;
        row.lowest = std::atof(cells[col[8]].c_str());
        row.hp = std::atof(cells[col[10]].c_str());
        row.casters = std::atoi(cells[col[11]].c_str());
        for (std::string const& cell : Cells(cells[col[9]], ';'))
        {
            std::vector<std::string> const field = Cells(cell, ':');
            if (field.size() != 7)
                continue;
            RetreatEnemy enemy;
            enemy.diff = std::atoi(field[0].c_str());
            enemy.rank = static_cast<Rank>(std::clamp(std::atoi(field[1].c_str()), 0, 3));
            enemy.utype = std::atoi(field[4].c_str());
            enemy.secs = std::atof(field[6].c_str());
            row.enemies.push_back(enemy);
        }
        rows.push_back(row);
    }
    std::stable_sort(rows.begin(), rows.end(), [](RetreatRow const& a, RetreatRow const& b)
                     { return a.bot != b.bot ? a.bot < b.bot : a.t < b.t; });

    // kill_k: seconds a unit of strength 1 lasts, from won fights alone against one creature, by class and level band
    using Band = std::pair<int, int>;
    std::map<Band, std::vector<double>> byBand;
    for (RetreatRow const& row : rows)
        if (row.alive && row.enemies.size() == 1 && !row.helped && row.hp >= 90.0 && row.enemies[0].utype == 0 &&
            row.length > 0.0)
        {
            double const u = RetreatFull(row.enemies[0]);
            for (Band const& key : {Band{row.playerClass, row.level / 10}, Band{row.playerClass, -1}, Band{-1, -1}})
                byBand[key].push_back(row.length / (u * u));
        }
    std::map<Band, double> ks;
    for (auto const& [key, values] : byBand)
        if (values.size() >= 20)
            ks[key] = RetreatMedian(values);
    auto kOf = [&ks](RetreatRow const& row)
    {
        for (Band const& key : {Band{row.playerClass, row.level / 10}, Band{row.playerClass, -1}})
            if (auto const it = ks.find(key); it != ks.end())
                return it->second;
        return ks.at(Band{-1, -1});
    };

    // The worth before each fight, the fights in scope kept
    std::vector<RetreatRow> keep;
    Worth worth;
    long long bot = -1;
    for (RetreatRow const& row : rows)
    {
        if (row.bot != bot)
        {
            worth = Worth{};
            bot = row.bot;
        }
        bool creatures = !row.enemies.empty();
        std::uint32_t whole = 0;
        for (RetreatEnemy const& enemy : row.enemies)
        {
            creatures = creatures && enemy.utype == 0;
            whole += Strength(STRENGTH.rank[static_cast<std::size_t>(enemy.rank)], enemy.diff, 100.0f);
        }
        if ((row.alive || row.died) && creatures && !row.helped && (row.died || row.lowest >= 0.0))
        {
            keep.push_back(row);
            keep.back().worth = WorthOf(worth);
        }
        FightLesson fight;
        fight.closed = row.alive || row.died;
        fight.died = row.died;
        fight.startPct = static_cast<float>(row.hp);
        fight.lowestPct = static_cast<float>(row.lowest);
        fight.beside = row.helped;
        fight.enemies = static_cast<std::uint8_t>(std::min<std::size_t>(255, row.enemies.size()));
        fight.creaturesOnly = creatures;
        fight.strength = whole;
        // retreat.py's record learned by the rule before AU3c (a death under 90 % taught nothing): its reference
        worth = OldLearned(worth, fight);
    }

    int lost = 0;
    int lostLeft = 0;
    int wonLeft = 0;
    double survived = 0.0;
    // AT4a: the same by the price before AT4a, which retreat.py's numbers are
    int lostLeftSummed = 0;
    int wonLeftSummed = 0;
    double survivedSummed = 0.0;
    constexpr double REFUSED = 7.0 / 156.0;  // AW16: walks MoveTo refused, fought on as recorded
    // AS28: the judged fights with casters again, the casters slower than the bot (AS28a's 5.8 yd/s) or as fast (8.0)
    constexpr std::array<float, 2> CASTER_PACES{5.8f, 8.0f};
    int withCasters = 0;
    std::array<int, 2> turnedStay{}, turnedLeave{}, turnedLostLeave{};
    for (RetreatRow const& row : keep)
    {
        lost += row.died;
        survived += row.alive;
        survivedSummed += row.alive;
        if (row.alive)
        {
            // maybe_left: a won fight whose lowest health less the whole fight's stay loss holds is never left
            double sum = 0.0;
            for (RetreatEnemy const& enemy : row.enemies)
                sum += RetreatFull(enemy);
            if (row.lowest / 100.0 - (sum / row.worth) * (sum / row.worth) >= RESERVE)
                continue;
        }
        FightAnswer const answer = RetreatDecide(row, kOf(row));
        if (row.casters > 0)
        {
            ++withCasters;
            for (std::size_t p = 0; p < CASTER_PACES.size(); ++p)
            {
                bool const castLeaves = RetreatDecide(row, kOf(row), CASTER_PACES[p]).verdict == FightVerdict::Leave;
                bool const leaves = answer.verdict == FightVerdict::Leave;
                turnedStay[p] += leaves && !castLeaves;
                turnedLeave[p] += !leaves && castLeaves;
                turnedLostLeave[p] += !leaves && castLeaves && row.died;
            }
        }
        FightAnswer const summed = RetreatDecide(row, kOf(row), 0.0f, true);
        if (summed.verdict == FightVerdict::Leave)
        {
            ++(row.alive ? wonLeftSummed : lostLeftSummed);
            survivedSummed += (1.0 - REFUSED) * (summed.leaveEnd > 0.0) + REFUSED * row.alive - row.alive;
        }
        if (answer.verdict != FightVerdict::Leave)
            continue;
        ++(row.alive ? wonLeft : lostLeft);
        survived += (1.0 - REFUSED) * (answer.leaveEnd > 0.0) + REFUSED * row.alive - row.alive;
    }
    int const n = static_cast<int>(keep.size());
    double const share = 100.0 * survived / std::max(1, n);
    double const shareSummed = 100.0 * survivedSummed / std::max(1, n);
    std::printf(
        "AW56 replay, the summed price: %d judged (%d lost); lost left %d, won left %d, survived %.2f %% (retreat.py, "
        "take 0, AW17's rates: 9174 (222), 189, 528, 99.55; AU6b's table above)\n",
        n, lost, lostLeftSummed, wonLeftSummed, shareSummed);
    std::printf("AW56 replay, AT4a's price and AT5a's leave: lost left %d, won left %d, survived %.2f %%\n", lostLeft,
                wonLeft, share);
    std::printf(
        "AS28 replay (AW56's judged fights with casters, the first ones joining casting, reach 30, the bot 5 yd "
        "off): %d fights; casters at 5.8 yd/s: %d leaves turn to stay, %d stays turn to leave (%d of them lost "
        "fights); at 8.0 yd/s: %d and %d (%d)\n",
        withCasters, turnedStay[0], turnedLeave[0], turnedLostLeave[0], turnedStay[1], turnedLeave[1],
        turnedLostLeave[1]);
    Check(withCasters > 0 && turnedStay[0] == 0 && turnedStay[1] == 0 && turnedLeave[1] == 0,
          "AS28 replay: a slower caster turns no leave to stay (it costs no more), one as fast as the bot changes no "
          "verdict (it costs as a melee chaser)");
    // AU6b: the rates are the measured table's (before it, AW17's: 189 of 222 lost fights left, 528 won ones, 99.55 %
    // survived, which retreat.py's numbers were; AT4a's price and AT5a's leave: 158, 193, 99.23 %)
    Check(n == 9174 && lost == 222 && lostLeftSummed == 182 && wonLeftSummed == 605 &&
              std::fabs(shareSummed - 99.47) < 0.005,
          "AW56 replay: the staged record with AU6b's measured table (182 of 222 lost fights left, 605 of 8,952 won "
          "ones, 99.47 % survived)");
    Check(lostLeft == 157 && wonLeft == 212 && std::fabs(share - 99.21) < 0.005,
          "AW56 replay, AT4a's price and AT5a's leave (margin, no rule (a)) with AU6b's table: 157 of 222 lost fights "
          "left, 212 won ones, 99.21 % survived");
}

// LT1b: the trail the bot keeps as it walks (it feeds the flight's entry)
// AT61 (§3.13 rule 2, AU.8): the bot's own fight time is the plain mean of its closed fights against one creature
// (won, died or fled), 10 s before the first; a split or logout, a second enemy or a player teach it nothing
void TestAt61FightTime()
{
    FightTime time;
    Check(FightSecondsOf(time) == FIGHT_SECONDS_FIRST, "AT61: before any fight the fight time is not 10 s");
    FightLesson won;
    won.closed = true;
    won.enemies = 1;
    won.lowestPct = 60.0f;
    time = Timed(time, won, 6000);
    Check(FightSecondsOf(time) == 6.0f, "AT61: one won fight of 6 s does not give 6 s");
    FightLesson died = won;
    died.died = true;
    FightLesson fled = won;
    fled.fled = true;
    FightLesson split = won;
    split.closed = false;
    FightLesson two = won;
    two.enemies = 2;
    FightLesson player = won;
    player.creaturesOnly = false;
    FightTime const kept = time;
    for (FightLesson const& fight : {split, two, player})
        time = Timed(time, fight, 30000);
    Check(time.fights == kept.fights && time.seconds == kept.seconds,
          "AT61: a split, a second enemy or a player counts toward the fight time");
    time = Timed(time, died, 12000);
    Check(FightSecondsOf(time) == 9.0f, "AT61: a won fight of 6 s and a death after 12 s do not give 9 s");
    time = Timed(time, fled, 30000);
    Check(FightSecondsOf(time) == 16.0f, "AT61: with a fled fight of 30 s (its flight in it) the mean is not 16 s");
}

// AV4a (AV.25): the health a fight costs, a share of the side's at full health, and the price in seconds
void TestAv4aPrice()
{
    auto const same = [](float a, float b) { return std::abs(a - b) < 0.001f; };
    // A bot of worth 2.5 against 1.0: (1 / 2.5)^2
    TargetAnswer const one = TargetAt(Linked({Foe(101)}), 101);
    Check(one.take && same(one.healthLost, 0.16f), "AV4a: an ordinary creature does not cost worth 2.5 0.16");
    TargetAnswer const hurt = TargetAt(Linked({Foe(101)}, 60.0f), 101);
    Check(hurt.ours < one.ours && hurt.healthLost == one.healthLost,
          "AV4a: health already missing counts as a cost of the fight");
    Check(TargetAt(Linked({Foe(101)}), 101).healthLost < TargetAt(Linked({Foe(101, 2)}), 101).healthLost,
          "AV4a: a creature 2 levels above does not cost more");
    Seen half = Foe(101);
    half.healthPct = 50.0f;
    Check(same(TargetAt(Linked({half}), 101).healthLost, 0.08f), "AV4a: a creature at half health does not cost half");
    TargetAnswer const joined = TargetAt(Linked({Foe(101), Foe(102)}), 101, {102});
    Check(joined.weight == 1732 && same(joined.healthLost, 1.732f * 1.732f / 6.25f),
          "AV4a: a joiner's strength is not in the cost");
    // A member of worth 2.5 beside the bot: (1 / 5)^2, also when it is hurt
    Seen mate = Friend(201, Kind::Group, 5.0f, 0.0f);
    Check(same(TargetAt(Linked({Foe(101), mate}), 101).healthLost, 0.04f), "AV4a: a member beside does not share it");
    mate.healthPct = 30.0f;
    Check(same(TargetAt(Linked({Foe(101), mate}), 101).healthLost, 0.04f),
          "AV4a: a hurt member's missing health counts as a cost of the fight");
    TargetAnswer const boss = TargetAt(Linked({Foe(101, 0, 0, Rank::Boss)}), 101);
    Check(!boss.take && boss.healthLost == 1.0f, "AV4a: more than the whole health is lost");
    Check(TargetAt(Linked({Foe(101)}), 999).healthLost == 0.0f, "AV4a: an unknown target costs health");

    Check(FightPriceOf(10.0f, 0.16f, 0.02f) == 18.0f, "AV4a: 10 s and 16 of 100 health at 2 a second are not 18 s");
    Check(FightPriceOf(10.0f, 0.0f, 0.0f) == 10.0f && std::isfinite(FightPriceOf(10.0f, 1.0f, 0.0f)),
          "AV4a: without regeneration a fight has no price");

    // The route's heights: from the nodes, cut as the place is; without them the unit's own
    Seen walker = Foe(301);
    walker.z = 10.0f;
    float const xs[] = {20.0f, 40.0f};
    float const ys[] = {0.0f, 0.0f};
    float const zs[] = {14.0f, 24.0f};
    SetRouteAhead(walker, xs, ys, 2, 30.0f, zs);
    Check(walker.aheadCount == 2 && walker.aheadZ[0] == 14.0f && walker.aheadZ[1] == 19.0f,
          "AV4a: the route's heights are not its nodes', the last cut halfway");
    SetRouteAhead(walker, xs, ys, 2, 30.0f);
    Check(walker.aheadZ[0] == 10.0f && walker.aheadZ[1] == 10.0f, "AV4a: a route without heights leaves the unit's");
}

void TestLt1bTrail()
{
    // The walk in from 60 yd south; a step under TRAIL_STEP_YARDS keeps nothing
    Trail trail;
    float const walkIn[8] = {-60.0f, -55.0f, -50.0f, -40.0f, -30.0f, -20.0f, -10.0f, -3.0f};
    for (int i = 0; i < 8; ++i)
        KeepOnTrail(trail, 0, 0.0f, walkIn[i], 1000 + 1000 * static_cast<std::uint32_t>(i));
    Check(trail.count == 6, "LT1b trail: a place each 10 yd walked, the shorter steps kept nothing");

    // The ring holds the last TRAIL_POINTS places; another map starts it again
    Trail ring;
    for (int i = 0; i < 10; ++i)
        KeepOnTrail(ring, 0, 10.0f * static_cast<float>(i), 0.0f, static_cast<std::uint32_t>(i));
    Check(ring.count == TRAIL_POINTS && ring.points[(ring.next + TRAIL_POINTS - 1) % TRAIL_POINTS].x == 90.0f &&
              ring.points[ring.next].x == 20.0f,
          "LT1b trail: the ring keeps the last 8 places, oldest dropped");
    KeepOnTrail(ring, 1, 0.0f, 0.0f, 11);
    Check(ring.count == 1 && ring.mapId == 1, "LT1b trail: another map starts the trail again");
}

// AS9: the wading bound and the end row of an order's wait clock
void TestWadeAndEnd()
{
    using namespace AwarenessRules;
    float const ground = 60.0f;
    Check(WadeOk(ground + 0.13f, ground), "wade: 0.13 yd accepted");
    Check(WadeOk(ground + 0.29f, ground), "wade: 0.29 yd accepted");
    Check(WadeOk(ground + 0.98f, ground), "wade: 0.98 yd accepted");
    Check(!WadeOk(ground + 1.55f, ground), "wade: 1.55 yd refused");
    Check(!WadeOk(ground + 2.83f, ground), "wade: 2.83 yd refused");
    Check(WadeOk(-200000.0f, ground), "wade: no water accepted");
    Check(WadeOk(ground - 3.0f, ground), "wade: water below the ground accepted");
    WaitClock const on{true, 100, 0.0f, 0.0f};
    WaitClock const none{};
    WaitClock const again{true, 130, 0.0f, 0.0f};
    std::uint32_t const order = HoldOwner(7);
    Check(EndRowDue(on, none, order, true), "end: cleared clock of an order");
    Check(EndRowDue(on, again, order, true), "end: replaced clock of an order");
    Check(!EndRowDue(on, on, order, true), "end: a running clock has no end");
    Check(!EndRowDue(none, none, order, true), "end: no clock, no end");
    Check(!EndRowDue(on, none, GRIND_WAIT, true), "end: the grind's clock has no order end");
    Check(!EndRowDue(on, none, order, false), "end: an order that wrote no wait row writes no end");
}

// AS11a: the flight on the layer (INTERFACE.md §19.2): its entries, the forecast of the chasers' reset, the take and
// the ends. The three wrong rules of PLAN AS11a are switched on in TestAs11aMutants; each must fail its case
FlightChaser FlightChaserAt(std::uint64_t guid, float x, float y, std::uint32_t timerSeconds,
                            std::uint32_t lastStrikeMs, double costPerSecond, float reach = 5.0f)
{
    FlightChaser chaser;
    chaser.guid = guid;
    chaser.x = x;
    chaser.y = y;
    chaser.reachYards = reach;
    chaser.timerSeconds = timerSeconds;
    chaser.lastStrikeMs = lastStrikeMs;
    chaser.costPerSecond = costPerSecond;
    return chaser;  // its home at 0, 0
}

FlightSelf FlightSelfOf(double health, float speed = 7.0f, float slowShare = 0.0f, std::uint32_t slowMs = 0)
{
    FlightSelf self;
    self.health = health;
    self.speed = speed;
    self.slowShare = slowShare;
    self.slowMs = slowMs;
    return self;
}

FlightChasers FlightChasersOf(std::initializer_list<FlightChaser> list)
{
    FlightChasers chasers;
    for (FlightChaser const& chaser : list)
        chasers.units[chasers.count++] = chaser;
    return chasers;
}

constexpr char const* FLIGHT_SLOW_CASE =
    "flight: a slow counts for its remaining seconds only (50 % for 4 s, the lead of 30 yd at 7 yd/s: 6.29 s, not "
    "8.57)";
constexpr char const* FLIGHT_TIMER_CASE =
    "flight: the timer counts from the bot's last strike, not the chaser's blows (struck 5 s ago, in reach: 6 s)";
constexpr char const* FLIGHT_RANK_CASE =
    "flight: every chaser's home is the filter (AwayFrom, no range) and leads, every strike-reach entry ranks above "
    "the trail (AS.26, AS.40)";
constexpr char const* FLIGHT_PULL_CASE =
    "flight: a pull costs from its catch-up to its reset (passed 13 yd off, reach 5, 8 yd/s: from 1 s to 11 s, 1 % a "
    "second; with a chaser's 22 %: 32 %)";
constexpr char const* FLIGHT_PULL_TABLE_CASE =
    "flight: AS27c's table, the five measured melee cells (16/12/8 yd, 5.9 and 8.0 yd/s, reach 5): each catch-up at "
    "most 0.5 s after the cell's earliest first blow";

bool FlightSlowCase()
{
    FlightChasers const chasers = FlightChasersOf({FlightChaserAt(1, 0.0f, 0.0f, 1, 0, 0.0)});
    return ForecastFlight(chasers, FlightSelfOf(1.0, 7.0f, 0.5f, 4000), FlightTools{}, 0).resetMs[0] == 6286;
}

bool FlightTimerCase()
{
    FlightChasers const chasers = FlightChasersOf({FlightChaserAt(1, 32.0f, 0.0f, 11, 5000, 0.0)});
    FlightSelf self = FlightSelfOf(1.0);
    self.x = 31.0f;
    return ForecastFlight(chasers, self, FlightTools{}, 10000).resetMs[0] == 6000;
}

// The entries' ranks against their shapes: a chaser's home is a point the bot flees from (AwayFrom, no range), a strike
// reach a unit, the trail a point within
bool FlightRanksHold(FlightEntries const& out)
{
    int homeLowest = -1;
    int reachHighest = static_cast<int>(FlightRank::Count);
    int reachLowest = -1;
    int trailHighest = static_cast<int>(FlightRank::Count);
    for (std::size_t i = 0; i < out.count; ++i)
    {
        FlightEntry const& entry = out.entries[i];
        int const rank = static_cast<int>(entry.rank);
        if (rank >= static_cast<int>(FlightRank::Count) || (i && entry.rank < out.entries[i - 1].rank))
            return false;
        if (entry.anchor == FlightAnchor::Unit)
        {
            reachHighest = std::min(reachHighest, rank);
            reachLowest = std::max(reachLowest, rank);
        }
        else if (entry.kind == FlightKind::AwayFrom && entry.range == 0.0f)
            homeLowest = std::max(homeLowest, rank);
        else if (entry.kind == FlightKind::Within)
            trailHighest = std::min(trailHighest, rank);
        else
            return false;  // a point farther than: a home kept as a range
    }
    return homeLowest < reachHighest && reachLowest < trailHighest;
}

Trail FlightTrailOf(std::uint32_t mapId, std::initializer_list<TrailPoint> points)
{
    Trail trail;
    for (TrailPoint const& point : points)
        KeepOnTrail(trail, mapId, point.x, point.y, point.ms);
    return trail;
}

bool FlightRankCase()
{
    FlightChasers chasers =
        FlightChasersOf({FlightChaserAt(1, 5.0f, 0.0f, 11, 0, 0.01), FlightChaserAt(2, 0.0f, 5.0f, 11, 0, 0.01, 30.0f),
                         FlightChaserAt(3, 5.0f, 5.0f, 11, 0, 0.01)});
    chasers.units[1].homeX = 40.0f;
    chasers.units[2].fightsBot = false;
    Trail const trail = FlightTrailOf(0, {{-40.0f, 0.0f, 1000}, {-20.0f, 0.0f, 2000}, {0.0f, 0.0f, 3000}});
    FlightEntries out;
    FlightEntriesOf(out, chasers, trail, 0, 0, 3000, 0);
    return out.count == 5 && FlightRanksHold(out) &&
           static_cast<int>(FlightRank::Home) < static_cast<int>(FlightRank::Reach) &&
           static_cast<int>(FlightRank::Reach) < static_cast<int>(FlightRank::Trail);
}

// AS27b, AS27c: a chaser at its home struck at the take (2 % for 11 s) and a creature (reach 5) the first step passed
// `yards` off, pulled at the take
FlightChasers FlightPullOf(float yards, float pace, bool casts)
{
    FlightChaser pull = FlightChaserAt(2, 0.0f, 0.0f, 11, 0, 0.01);
    pull.catchMs = FlightCatchMs(yards, pull.reachYards, pace, casts);
    return FlightChasersOf({pull});
}

bool FlightPullCase()
{
    FlightChasers const chasers = FlightChasersOf({FlightChaserAt(1, 0.0f, 0.0f, 11, 0, 0.02)});
    FlightChasers const pulls = FlightPullOf(13.0f, 8.0f, false);
    FlightForecast const forecast = ForecastFlight(chasers, FlightSelfOf(1.0), FlightTools{}, 0, &pulls);
    return pulls.units[0].catchMs == 1000 && std::fabs(forecast.lost - 0.32) < 1e-9 && forecast.pulled == 1 &&
           forecast.chasing == 1 && forecast.lastResetMs == 11000;
}

// AS27c's table (NOTES Facts, "A fresh creature's pull, measured"): the earliest measured first blow per melee cell, ms
// after the entry, against the pass yards (20 less the depth) and the creature's run pace
bool FlightPullTableCase()
{
    struct Cell
    {
        float yards;
        float pace;
        std::uint32_t earliestBlowMs;
    };
    constexpr Cell CELLS[] = {
        {16.0f, 5.9f, 1600}, {12.0f, 5.9f, 1400}, {8.0f, 5.9f, 1200}, {12.0f, 8.0f, 1100}, {8.0f, 8.0f, 2500}};
    for (Cell const& cell : CELLS)
        if (FlightCatchMs(cell.yards, 5.0f, cell.pace, false) > cell.earliestBlowMs + 500)
            return false;
    return true;
}

void TestAs27bNamed()
{
    Check(FlightPullCase(), FLIGHT_PULL_CASE);
    FlightChasers const chasers = FlightChasersOf({FlightChaserAt(1, 0.0f, 0.0f, 11, 0, 0.02)});
    Check(FlightPullTableCase(), FLIGHT_PULL_TABLE_CASE);
    FlightChasers const caster = FlightPullOf(30.0f, 0.0f, true);
    FlightChasers const slower = FlightPullOf(13.0f, 5.9f, false);
    Check(std::fabs(ForecastFlight(chasers, FlightSelfOf(1.0), FlightTools{}, 0, &caster).lost - 0.33) < 1e-9,
          "flight: a pull that casts costs at once, from its pull to its reset (22 % and 11 %)");
    FlightForecast const behind = ForecastFlight(chasers, FlightSelfOf(1.0), FlightTools{}, 0, &slower);
    Check(slower.units[0].catchMs == 1356 && std::fabs(behind.lost - (0.22 + 0.01 * (11000 - 1356) / 1000.0)) < 1e-9 &&
              behind.pulled == 1,
          "flight: a pull slower than the bot (5.9 against 7 yd/s) catches up after its run (8 yd: 1.36 s) and costs");
    FlightChasers const pulls = FlightPullOf(13.0f, 8.0f, false);
    double const steady = ForecastFlight(chasers, FlightSelfOf(1.0), FlightTools{}, 0, &pulls).lost;
    Check(
        std::fabs(ForecastFlight(chasers, FlightSelfOf(1.0, 7.0f, 0.5f, 4000), FlightTools{}, 0, &pulls).lost -
                  steady) < 1e-9 &&
            std::fabs(ForecastFlight(chasers, FlightSelfOf(1.0, 9.0f), FlightTools{}, 0, &pulls).lost - steady) < 1e-9,
        "flight: the bot's pace and a slow on it change no pull's catch-up (32 % slowed, at 7 and at 9 yd/s)");
    Check(FlightCatchMs(8.0f, 5.0f, 8.0f, false) <= FlightCatchMs(12.0f, 5.0f, 8.0f, false) &&
              FlightCatchMs(12.0f, 5.0f, 8.0f, false) <= FlightCatchMs(16.0f, 5.0f, 8.0f, false) &&
              FlightCatchMs(4.0f, 5.0f, 8.0f, false) == 0 && FlightCatchMs(40.0f, 5.0f, 8.0f, true) == 0 &&
              FlightCatchMs(3.0f, 5.0f, 0.0f, true) == 0 && FlightCatchMs(10.0f, 5.0f, 0.0f, false) == FLIGHT_NEVER_MS,
          "flight: a deeper pass catches up no later, one within the reach and a caster at once, an unmoving creature "
          "never");
    FlightChasers const far = FlightPullOf(19.0f, 2.0f, false);
    Check(far.units[0].catchMs == 7000 &&
              std::fabs(ForecastFlight(chasers, FlightSelfOf(1.0), FlightTools{}, 5000, &far).lost -
                        (0.02 * 6.0 + 0.01 * 4.0)) < 1e-9,
          "flight: 5 s on, a pull passed 19 yd off at 2 yd/s still catches up 7 s after its pull");
    // The pulls the forecast counts: not one that joined the chasers, not one pulled FLIGHT_PULL_KEEP_MS ago
    FlightChasers kept =
        FlightChasersOf({FlightChaserAt(1, 0.0f, 0.0f, 11, 9000, 0.01), FlightChaserAt(2, 0.0f, 0.0f, 11, 9000, 0.01),
                         FlightChaserAt(3, 0.0f, 0.0f, 11, 9000 - FLIGHT_PULL_KEEP_MS, 0.01)});
    FlightChasers const live = PullsLive(kept, chasers, 9500);
    Check(live.count == 1 && live.units[0].guid == 2, "flight: a joined or stale pull leaves the forecast");
    // The moves row
    Check(RetreatMovesId(3, 2) == (3u | (2u << 16)) && RetreatMovesId(70000, 70000) == 0xFFFFFFFFu &&
              RetreatNearestAmount(-1.0f) == RETREAT_NONE_ENTERED && RetreatNearestAmount(2.9f) == 2 &&
              RetreatNearestAmount(0.0f) == 0 && RetreatNearestAmount(300.0f) == 254,
          "flight: the moves row's id and nearest pass");
    // The watch: a straight run, a run back, a stand free, a stand held
    auto run = [](FlightWatch& watch, float fromX, float speedX, std::uint32_t fromMs, std::uint32_t toMs, bool held,
                  int& slows)
    {
        float advanced = 0.0f;
        for (std::uint32_t t = fromMs; t <= toMs; t += 200)
            slows +=
                WatchStep(watch, fromX + speedX * static_cast<float>(t - fromMs) / 1000.0f, 0.0f, t, held, advanced)
                    ? 1
                    : 0;
        return fromX + speedX * static_cast<float>(toMs - fromMs) / 1000.0f;
    };
    int slows = 0;
    FlightWatch straight = WatchFrom(0.0f, 0.0f, 1000);
    run(straight, 0.0f, 7.0f, 1000, 7000, false, slows);
    Check(straight.turns == 0 && slows == 0 && !straight.slow, "flight: a straight run turns never and is not slow");
    FlightWatch back = WatchFrom(0.0f, 0.0f, 1000);
    float const there = run(back, 0.0f, 7.0f, 1000, 3000, false, slows);
    run(back, there, -7.0f, 3000, 6000, false, slows);
    Check(back.turns == 1 && slows == 0, "flight: a run back is one turn of more than 90 degrees");
    FlightWatch stand = WatchFrom(0.0f, 0.0f, 1000);
    float advanced = 9.0f;
    bool early = false;
    for (std::uint32_t t = 1000; t < 4000; t += 200)
        early = early || WatchStep(stand, 0.5f, 0.0f, t, false, advanced);
    bool const atThree = WatchStep(stand, 0.5f, 0.0f, 4000, false, advanced);
    bool const again = WatchStep(stand, 0.5f, 0.0f, 4200, false, advanced);
    Check(!early && atThree && std::fabs(advanced - 0.5f) < 1e-4f && !again && stand.turns == 0,
          "flight: a bot free to move that advanced under 3 yd in 3 s is slow at that moment, once");
    FlightWatch held = WatchFrom(0.0f, 0.0f, 1000);
    int heldSlows = 0;
    run(held, 0.0f, 0.0f, 1000, 3000, true, heldSlows);
    run(held, 0.0f, 0.0f, 3200, 5800, false, heldSlows);
    bool const late = WatchStep(held, 0.0f, 0.0f, 6000, false, advanced);
    Check(heldSlows == 0 && late, "flight: a hold in the window keeps the slow off until 3 s free");
}

// water-movement WM13: water is the way of a flight only when nothing that chases the bot enters it, and only water the
// bot reaches before them, away from their homes
FlightChasers FlightLandbound()
{
    FlightChasers chasers =
        FlightChasersOf({FlightChaserAt(1, 8.0f, 0.0f, 11, 0, 0.01), FlightChaserAt(2, 0.0f, 9.0f, 11, 0, 0.01)});
    chasers.units[0].homeX = 20.0f;
    chasers.units[1].homeY = 20.0f;
    chasers.units[0].entersWater = false;
    chasers.units[1].entersWater = false;
    return chasers;
}

bool FlightShedCase()
{
    FlightChasers chasers = FlightLandbound();
    bool ok = ShedByWater(chasers) && !ShedByWater(FlightChasers{});
    chasers.units[1].entersWater = true;
    ok = ok && !ShedByWater(chasers);
    // One that fights someone else does not matter, whatever it can
    chasers.units[1].fightsBot = false;
    ok = ok && ShedByWater(chasers);
    chasers.units[0].fightsBot = false;
    return ok && !ShedByWater(chasers);
}

bool FlightWaterCase()
{
    FlightChasers const chasers = FlightLandbound();
    Spot const here{0.0f, 0.0f};
    auto const lake = [&](auto const& wet)
    {
        return WaterToShed(chasers, here, [&](float angle, float yards)
                           { return wet(yards * std::cos(angle), yards * std::sin(angle)); });
    };
    // Lakes to the west from 10 yd on, behind the first chaser from 9.5 yd on, 60 yd off, and none
    std::optional<Spot> const west = lake([](float x, float) { return x < -10.0f; });
    bool const found = west && west->x < -10.0f && std::hypot(west->x, west->y) < 12.1f;
    bool const behind = lake([](float x, float) { return x > 9.5f; }).has_value();
    bool const far = lake([](float x, float) { return x < -60.0f; }).has_value();
    // In place of the trail, last; without it the trail
    Trail const trail = FlightTrailOf(0, {{-40.0f, 0.0f, 1000}, {-20.0f, 0.0f, 2000}, {0.0f, 0.0f, 3000}});
    FlightEntries with;
    FlightEntriesOf(with, chasers, trail, 0, 0, 3000, 0, nullptr, west ? &*west : nullptr);
    FlightEntries without;
    FlightEntriesOf(without, chasers, trail, 0, 0, 3000, 0);
    FlightEntry const& last = with.entries[with.count - 1];
    return found && !behind && !far && with.count == 5 && without.count == 5 && FlightRanksHold(with) && west &&
           last.x == west->x && last.y == west->y && last.range == WATER_SPOT_YARDS &&
           without.entries[4].range == FLIGHT_TRAIL_YARDS;
}

// The bot between two homes north and south of it: a chaser that has run past it to the west is nearer to that water
bool FlightWaterPastCase()
{
    FlightChasers chasers = FlightLandbound();
    chasers.units[0].x = -8.0f;
    return !WaterServes(chasers, Spot{0.0f, 0.0f}, Spot{-12.0f, 0.0f}) &&
           WaterServes(chasers, Spot{0.0f, 0.0f}, Spot{0.0f, -12.0f});
}

void TestAs11aNamed()
{
    Check(FlightSlowCase(), FLIGHT_SLOW_CASE);
    Check(FlightTimerCase(), FLIGHT_TIMER_CASE);
    Check(FlightRankCase(), FLIGHT_RANK_CASE);
    Check(FlightShedCase(), "flight: water sheds the chasers when none that fights the bot enters it");
    Check(FlightWaterCase(), "flight: the nearest water away from the homes takes the trail's place");
    Check(FlightWaterPastCase(), "flight: no water that a chaser is nearer to");

    // The reset: the later of the lead and the timer
    FlightChasers beyond = FlightChasersOf({FlightChaserAt(1, 40.0f, 0.0f, 11, 0, 0.05)});
    FlightForecast forecast = ForecastFlight(beyond, FlightSelfOf(0.01), FlightTools{}, 20000);
    Check(forecast.resetMs[0] == 0 && forecast.lives,
          "flight: a chaser beyond the radius whose timer has run resets now and costs nothing");
    FlightChasers atHome = FlightChasersOf({FlightChaserAt(1, 0.0f, 0.0f, 11, 5000, 0.05)});
    Check(ForecastFlight(atHome, FlightSelfOf(1.0), FlightTools{}, 5000).resetMs[0] == 11000,
          "flight: struck at the take, a chaser at its home resets at its timer (11 s, the lead 4.29 s)");
    FlightChasers quick = FlightChasersOf({FlightChaserAt(1, 0.0f, 0.0f, 1, 0, 0.05)});
    Check(ForecastFlight(quick, FlightSelfOf(1.0), FlightTools{}, 0).resetMs[0] == 4286,
          "flight: a timer that ends first waits for the lead (30 yd at 7 yd/s: 4.29 s)");
    Check(ForecastFlight(quick, FlightSelfOf(1.0, 7.0f, 1.0f, 3000), FlightTools{}, 0).resetMs[0] == 7286,
          "flight: a 3 s root delays the lead by 3 s");
    Check(ForecastFlight(quick, FlightSelfOf(1.0, 0.0f), FlightTools{}, 0).resetMs[0] == FLIGHT_NEVER_MS &&
              !ForecastFlight(quick, FlightSelfOf(1.0, 0.0f), FlightTools{}, 0).lives,
          "flight: a bot that cannot move never leads its chaser away and is caught");
    // Lives against the cost per second over the seconds to the resets
    FlightChasers one = FlightChasersOf({FlightChaserAt(1, 0.0f, 0.0f, 11, 0, 0.05)});
    Check(!ForecastFlight(one, FlightSelfOf(0.5), FlightTools{}, 0).lives &&
              ForecastFlight(one, FlightSelfOf(0.6), FlightTools{}, 0).lives,
          "flight: 5 % a second for 11 s catches a bot at half health and spares one at 60 %");
    FlightChasers two =
        FlightChasersOf({FlightChaserAt(1, 0.0f, 0.0f, 11, 0, 0.02), FlightChaserAt(2, 0.0f, 0.0f, 15, 0, 0.02)});
    forecast = ForecastFlight(two, FlightSelfOf(1.0), FlightTools{}, 0);
    Check(std::fabs(forecast.lost - 0.52) < 1e-9 && forecast.nextResetMs == 11000 && forecast.lastResetMs == 15000 &&
              forecast.chasing == 2,
          "flight: each chaser costs until its own reset (2 % for 11 s and for 15 s: 52 %)");
    two.units[1].fightsBot = false;
    forecast = ForecastFlight(two, FlightSelfOf(1.0), FlightTools{}, 0);
    Check(forecast.resetMs[1] == 0 && forecast.chasing == 1 && std::fabs(forecast.lost - 0.22) < 1e-9,
          "flight: a creature that fights someone else counts in no forecast");
    // The tools' shape (AS12b fills the list)
    FlightTools tools;
    tools.tools[tools.count++] = FlightTool{FlightToolKind::Hold, 0, 4000, 0.0f};
    Check(std::fabs(ForecastFlight(one, FlightSelfOf(1.0), tools, 0).lost - 0.35) < 1e-9,
          "flight: a 4 s hold takes the chaser out for its length (5 % for 7 of its 11 s)");
    tools = FlightTools{};
    tools.tools[tools.count++] = FlightTool{FlightToolKind::Speed, 0, 2000, 1.0f};
    Check(ForecastFlight(quick, FlightSelfOf(1.0), tools, 0).resetMs[0] == 2286,
          "flight: a speed tool shortens the lead (twice the speed for 2 s: 28 yd, the rest at 7 yd/s)");
    tools = FlightTools{};
    tools.tools[tools.count++] = FlightTool{FlightToolKind::Health, 0, 0, 0.2f};
    forecast = ForecastFlight(one, FlightSelfOf(0.5), tools, 0);
    Check(forecast.lives && std::fabs(forecast.healthEnd - 0.15) < 1e-6, "flight: a shield or heal adds its health");
    Check(FlightTools{}.count == 0, "flight: the tool list starts empty");
    // The engine's timer by the creature template's minlevel (Creature::GetLeashTimer), as AS2 logged it
    Check(LeashTimerSeconds(8) == 11 && LeashTimerSeconds(43) == 13 && LeashTimerSeconds(69) == 15 &&
              LeashTimerSeconds(70) == 16,
          "flight: the leash timer by the template's minlevel is AS2's 11, 13, 15 and 16 s");
    Check(std::fabs(FlightCostEstimate(1, Rank::Normal, 0) - 0.0108) < 1e-9 &&
              std::fabs(FlightCostEstimate(2, Rank::Normal, 1) - 0.0097 * 1.2) < 1e-6,
          "flight: the estimate is the class's flight rate times the chaser's strength at full health");
    // The take: the judgement's leave with the forecast in place of the price per class
    FightAnswer judged;
    judged.chaserCount = 1;
    judged.ours = 500;
    judged.theirs = 2000;
    judged.stayEnd = -0.5;
    FlightForecast lives;
    lives.lives = true;
    lives.healthEnd = 0.3;
    FlightForecast caught;
    caught.healthEnd = -0.1;
    FightAnswer taken = judged;
    taken.ours = 2000;
    FightAnswer player = judged;
    player.scope = FightScope::Player;
    FightAnswer better = judged;
    better.stayEnd = 0.4;
    FightAnswer atMargin = judged;
    atMargin.stayEnd = LEAVE_MARGIN;
    FightAnswer aboveMargin = judged;
    aboveMargin.stayEnd = LEAVE_MARGIN + 0.001;
    Check(TakesFlight(judged, lives) && !TakesFlight(judged, caught) && TakesFlight(taken, lives) &&
              !TakesFlight(player, lives) && !TakesFlight(better, lives) && TakesFlight(atMargin, lives) &&
              !TakesFlight(aboveMargin, lives),
          "flight: taken only when staying ends at or below the margin (AT5a: the reserve no longer counts), forecast "
          "to live, and keeping more health than staying");
    // The refused leave's row: stay with staying at or below the margin, written once when the state turns true
    FightAnswer refusedStay = judged;
    FightAnswer wonStay = better;
    FightAnswer leaving = judged;
    leaving.verdict = FightVerdict::Leave;
    FightAnswer waiting = judged;
    waiting.finishing = true;
    Check(LeaveRefused(refusedStay) && !LeaveRefused(wonStay) && !LeaveRefused(leaving) && !LeaveRefused(player) &&
              !LeaveRefused(waiting) && !LeaveRefused(FightAnswer{}),
          "flight: a leave is refused when the answer is stay while staying ends at or below the margin, not while it "
          "waits for a kill");
    // The ends
    FlightNow now{false, 1, false, 1000, 30000, 2000};
    FlightNow dead = now;
    dead.dead = true;
    dead.fighting = 0;
    FlightNow reset = now;
    reset.fighting = 0;
    FlightNow groundNow = now;
    groundNow.noGround = true;
    FlightNow bound = now;
    bound.nowMs = 31000;
    reset.foughtMs = now.nowMs - FLIGHT_QUIET_MS;
    Check(FlightNext(now) == FlightOutcome::On && FlightNext(dead) == FlightOutcome::Died &&
              FlightNext(reset) == FlightOutcome::Reset && FlightNext(groundNow) == FlightOutcome::Ground &&
              FlightNext(bound) == FlightOutcome::Bound && !std::strcmp(Word(FlightOutcome::Ground), "ground") &&
              AllWordsDistinct<FlightOutcome>(),
          "flight: the ends died, reset, ground and bound, else on");
    // AS29 (AS.42): a reset takes one quiet second; within it the flight goes on, never ended by a lost way, and a
    // creature fighting again is judged as any other
    FlightNow quiet = now;
    quiet.fighting = 0;
    quiet.nowMs = 40000;
    quiet.foughtMs = quiet.nowMs - FLIGHT_QUIET_MS + 1;
    FlightNow noWay = quiet;
    noWay.noGround = true;
    FlightNow past = quiet;
    past.boundMs = 1000;
    FlightNow again = noWay;
    again.fighting = 1;
    FlightNow over = noWay;
    over.foughtMs = over.nowMs - FLIGHT_QUIET_MS;
    Check(FlightNext(quiet) == FlightOutcome::On && FlightNext(noWay) == FlightOutcome::On &&
              FlightNext(past) == FlightOutcome::On && FlightNext(again) == FlightOutcome::Ground &&
              FlightNext(over) == FlightOutcome::Reset,
          "flight: a reset takes one second without a fighting creature, and that second never ends at the ground");
    FlightChasers three =
        FlightChasersOf({FlightChaserAt(1, 0.0f, 0.0f, 11, 0, 0.0), FlightChaserAt(2, 0.0f, 0.0f, 15, 0, 0.0),
                         FlightChaserAt(3, 0.0f, 0.0f, 20, 0, 0.0)});
    three.units[2].fightsBot = false;
    Check(FlightBoundOf(three, 22000) == 37000 && FlightBoundOf(three, 0) == 15000 &&
              FlightBoundOf(three, FLIGHT_NEVER_MS) == 30000,
          "flight: the bound is the forecast's last reset plus the longest chaser's timer (22 + 15 s), a forecast that "
          "never resets counting the timer in its place");
    // The entries
    FlightChasers chasers = FlightChasersOf({FlightChaserAt(7, 5.0f, 0.0f, 11, 0, 0.01, 2.5f),
                                             FlightChaserAt(8, 0.0f, 5.0f, 11, 0, 0.01, 30.0f),
                                             FlightChaserAt(9, 5.0f, 5.0f, 11, 0, 0.01)});
    chasers.units[1].homeX = 40.0f;
    chasers.units[2].fightsBot = false;
    Trail const trail = FlightTrailOf(3, {{-40.0f, 0.0f, 1000}, {-20.0f, 0.0f, 2000}, {0.0f, 0.0f, 3000}});
    FlightEntries out;
    FlightEntriesOf(out, chasers, trail, 1, 3, 3000, 4500);
    bool named = out.count == 5;
    for (std::size_t i = 0; i < out.count; ++i)
        named = named && out.entries[i].unitId != 9 && out.entries[i].endsAtMs == 4500;
    named = named && out.entries[1].x == 40.0f && out.entries[1].kind == FlightKind::AwayFrom &&
            out.entries[1].range == 0.0f && out.entries[3].unitId == 8 && out.entries[3].range == 30.0f &&
            out.entries[4].x == -20.0f && out.entries[4].kind == FlightKind::Within &&
            out.entries[4].rank == FlightRank::Trail;
    Check(named, "flight: two chasers' homes as the filter, their strike reaches, then the trail's point");
    FlightEntriesOf(out, chasers, trail, 1, 4, 3000, 4500);
    Check(out.count == 4, "flight: no trail entry on another map");
    FlightEntriesOf(out, chasers, trail, 1, 3, 3000 + TRAIL_AGE_MS + 1000, 4500);
    Check(out.count == 4, "flight: no trail entry for a point kept too long before the take");
    FlightEntriesOf(out, chasers, trail, 3, 3, 3000, 4500);
    Check(out.count == 4, "flight: no trail entry past the trail's oldest point");
    Check(FlightTrailStep(trail, 0, 1.0f, 1.0f) == 1 && FlightTrailStep(trail, 1, -19.0f, 2.0f) == 2 &&
              FlightTrailStep(trail, 0, -10.0f, 0.0f) == 0,
          "flight: the trail's step moves past each point the bot reached, and only those");
}

FlightChasers FlightChasersRandom(Generator& generator, std::uint32_t nowMs)
{
    FlightChasers chasers;
    chasers.count = static_cast<std::uint8_t>(1 + generator.Next() % 4);
    for (std::uint8_t i = 0; i < chasers.count; ++i)
    {
        FlightChaser chaser =
            FlightChaserAt(100 + i, generator.Range(-60.0f, 60.0f), generator.Range(-60.0f, 60.0f),
                           LeashTimerSeconds(static_cast<int>(1 + generator.Next() % 83)),
                           nowMs - generator.Next() % 20000, generator.Range(0.0f, 0.1f), generator.Range(2.0f, 35.0f));
        chaser.homeX = generator.Range(-60.0f, 60.0f);
        chaser.homeY = generator.Range(-60.0f, 60.0f);
        chaser.fightsBot = generator.Next() % 5 != 0;
        chasers.units[i] = chaser;
    }
    return chasers;
}

FlightTool FlightToolRandom(Generator& generator, std::uint8_t chasers, bool speed)
{
    FlightToolKind kind = static_cast<FlightToolKind>(generator.Next() % 3);
    if (!speed && kind == FlightToolKind::Speed)
        kind = FlightToolKind::Hold;
    float const amount = kind == FlightToolKind::Health ? generator.Range(0.0f, 0.5f) : generator.Range(0.0f, 1.0f);
    return FlightTool{kind, static_cast<std::uint8_t>(generator.Next() % chasers), generator.Next() % 10000, amount};
}

FlightTools FlightToolsRandom(Generator& generator, std::uint8_t chasers, bool speed)
{
    FlightTools tools;
    tools.count = static_cast<std::uint8_t>(generator.Next() % 4);
    for (std::uint8_t i = 0; i < tools.count; ++i)
        tools.tools[i] = FlightToolRandom(generator, chasers, speed);
    return tools;
}

struct FlightBroken
{
    int health = 0;
    int tool = 0;
    int slow = 0;
    int beyond = 0;
    int bound = 0;
    int ranks = 0;
    int pull = 0;
};

// AS11a's invariants on 2000 generated flights (seed SEED); the first counterexample of each is printed when `print`
FlightBroken FlightGenerated(bool print)
{
    Generator generator;
    FlightBroken broken;
    auto show = [print](int& count, char const* what, int i)
    {
        if (print && !count)
            std::printf("flight %s: counterexample at case %d (seed %u)\n", what, i, SEED);
        ++count;
    };
    for (int i = 0; i < 2000; ++i)
    {
        std::uint32_t const nowMs = 100000 + generator.Next() % 100000;
        FlightChasers chasers = FlightChasersRandom(generator, nowMs);
        FlightSelf self = FlightSelfOf(generator.Range(0.01f, 1.0f), generator.Range(3.0f, 14.0f));
        self.x = generator.Range(-60.0f, 60.0f);
        self.y = generator.Range(-60.0f, 60.0f);
        if (generator.Next() % 2)
        {
            self.slowShare = generator.Range(0.0f, 1.0f);
            self.slowMs = generator.Next() % 10000;
        }
        FlightTools tools = FlightToolsRandom(generator, chasers.count, true);
        FlightForecast const base = ForecastFlight(chasers, self, tools, nowMs);

        // More health never turns "lives" into "caught"
        FlightSelf healthier = self;
        healthier.health += generator.Range(0.0f, 0.5f);
        if (base.lives && !ForecastFlight(chasers, healthier, tools, nowMs).lives)
            show(broken.health, "more health", i);

        // A tool never makes a forecast worse
        FlightTools more = tools;
        more.tools[more.count++] = FlightToolRandom(generator, chasers.count, true);
        FlightForecast const helped = ForecastFlight(chasers, self, more, nowMs);
        bool worse = helped.healthEnd < base.healthEnd - 1e-9 || (base.lives && !helped.lives);
        for (std::size_t c = 0; c < chasers.count; ++c)
            worse = worse || helped.resetMs[c] > base.resetMs[c];
        if (worse)
            show(broken.tool, "a tool", i);

        // A slow with t seconds left moves no reset by more than t (no speed tool spent under it)
        FlightTools const plain = FlightToolsRandom(generator, chasers.count, false);
        FlightSelf const unslowed = FlightSelfOf(self.health, self.speed);
        FlightSelf const slowed =
            FlightSelfOf(self.health, self.speed, generator.Range(0.01f, 1.0f), 1 + generator.Next() % 10000);
        FlightForecast const freeForecast = ForecastFlight(chasers, unslowed, plain, nowMs);
        FlightForecast const slowForecast = ForecastFlight(chasers, slowed, plain, nowMs);
        for (std::size_t c = 0; c < chasers.count; ++c)
            if (slowForecast.resetMs[c] < freeForecast.resetMs[c] ||
                slowForecast.resetMs[c] - freeForecast.resetMs[c] > slowed.slowMs + 1)
            {
                show(broken.slow, "a slow", i);
                break;
            }

        // A chaser beyond the radius whose timer has run counts 0 seconds to its reset
        FlightChasers gone = chasers;
        FlightChaser& out = gone.units[generator.Next() % gone.count];
        out.x = out.homeX + generator.Range(30.5f, 60.0f);
        out.y = out.homeY;
        out.lastStrikeMs = nowMs - out.timerSeconds * 1000 - generator.Next() % 5000;
        FlightForecast const goneForecast = ForecastFlight(gone, self, tools, nowMs);
        if (out.fightsBot && goneForecast.resetMs[&out - &gone.units[0]] != 0)
            show(broken.beyond, "beyond the radius", i);

        // Every flight ends: at the bound at the latest, for any input
        std::uint32_t const takeMs = nowMs - generator.Next() % 100000;
        std::uint32_t const lastResetMs = generator.Next() % 4 == 0 ? FLIGHT_NEVER_MS : generator.Next() % 30000;
        std::uint32_t const boundMs = FlightBoundOf(chasers, lastResetMs);
        std::uint32_t const lateMs = takeMs + boundMs + generator.Next() % 60000;
        FlightNow const late{generator.Next() % 2 == 0,
                             static_cast<std::uint8_t>(generator.Next() % 3),
                             generator.Next() % 2 == 0,
                             takeMs,
                             boundMs,
                             lateMs,
                             lateMs - generator.Next() % 3000};
        std::uint32_t const anyMs = takeMs + generator.Next() % 100000;
        FlightNow const any{generator.Next() % 2 == 0,
                            static_cast<std::uint8_t>(generator.Next() % 3),
                            generator.Next() % 2 == 0,
                            takeMs,
                            boundMs,
                            anyMs,
                            anyMs - generator.Next() % 3000};
        bool const lateQuiet = !late.dead && !late.fighting && late.nowMs - late.foughtMs < FLIGHT_QUIET_MS;
        FlightOutcome const anyEnd = FlightNext(any);
        bool const early =
            anyEnd == FlightOutcome::Reset && (any.fighting || any.nowMs - any.foughtMs < FLIGHT_QUIET_MS);
        if ((FlightNext(late) == FlightOutcome::On) != lateQuiet || anyEnd >= FlightOutcome::Count || early ||
            boundMs > 30000 + LeashTimerSeconds(83) * 1000)
            show(broken.bound, "the bound", i);

        // The entries' ranks; a creature that fights someone else gets none
        Trail trail;
        int const kept = static_cast<int>(generator.Next() % 12);
        for (int k = 0; k < kept; ++k)
            KeepOnTrail(trail, 0, generator.Range(-80.0f, 80.0f), generator.Range(-80.0f, 80.0f),
                        nowMs - generator.Next() % 200000);
        FlightEntries entries;
        FlightEntriesOf(entries, chasers, trail, static_cast<std::uint8_t>(generator.Next() % 9), 0, nowMs, nowMs);
        std::size_t fighting = 0;
        bool named = true;
        for (std::size_t c = 0; c < chasers.count; ++c)
            fighting += chasers.units[c].fightsBot ? 1 : 0;
        for (std::size_t e = 0; e < entries.count; ++e)
            for (std::size_t c = 0; c < chasers.count; ++c)
                if (!chasers.units[c].fightsBot && entries.entries[e].unitId == chasers.units[c].guid)
                    named = false;
        if (!FlightRanksHold(entries) || entries.count < 2 * fighting || entries.count > 2 * fighting + 1 || !named)
            show(broken.ranks, "the ranks", i);

        // AS27b: a pull never makes the forecast better
        FlightChasers pulls = FlightChasersRandom(generator, nowMs);
        for (std::size_t p = 0; p < pulls.count; ++p)
        {
            FlightChaser& pull = pulls.units[p];
            pull.lastStrikeMs = nowMs - generator.Next() % 3000;
            pull.catchMs = generator.Next() % 4 == 0 ? FLIGHT_NEVER_MS : generator.Next() % 15000;
        }
        FlightForecast const pulled = ForecastFlight(chasers, self, tools, nowMs, &pulls);
        if (pulled.lost < base.lost - 1e-9 || pulled.healthEnd > base.healthEnd + 1e-9 || (!base.lives && pulled.lives))
            show(broken.pull, "a pull", i);
    }
    return broken;
}

void TestAs11aGenerated()
{
    FlightBroken const broken = FlightGenerated(true);
    Check(!broken.health, "flight: 2000 generated flights, more health never turns lives into caught");
    Check(!broken.tool, "flight: 2000 generated flights, a tool never makes a forecast worse");
    Check(!broken.slow, "flight: 2000 generated flights, a slow with t seconds left moves no reset by more than t");
    Check(!broken.beyond, "flight: 2000 generated flights, a chaser beyond the radius whose timer has run resets now");
    Check(!broken.bound,
          "flight: 2000 generated flights, every flight ends at its bound and a quiet second at the latest, a reset "
          "never within it");
    Check(!broken.ranks, "flight: 2000 generated flights, the entries keep AS.26's ranks and skip other fights");
    Check(!broken.pull, "flight: 2000 generated flights, a pull never makes the forecast better");
}

// AU6b (AU.14): the table is measured from the nights' real flights (AU6a: the sum of the health lost, a death counted
// as all the health at the take, over the sum of seconds x strength, per class, 86,303 flights). Named: the numbers
// and the slots without a class of their own; generated: a higher rate never makes a leave more likely. The reversed
// mutant (a higher rate costs less) must be caught
bool FlightLeavesAtRate(double stayEnd, double health, std::array<float, 3> const& strength, std::size_t count,
                        double rate, bool reversed)
{
    FightAnswer judged;
    judged.chaserCount = static_cast<std::uint8_t>(count);
    judged.stayEnd = stayEnd;
    FlightChasers chasers;
    for (std::size_t i = 0; i < count; ++i)
        chasers.units[chasers.count++] =
            FlightChaserAt(i + 1, 0.0f, 0.0f, 11, 0, (reversed ? 25.0 - rate : rate) / 1000.0 * strength[i]);
    return TakesFlight(judged, ForecastFlight(chasers, FlightSelfOf(health), FlightTools{}, 0));
}

int FlightRateCounterexamples(bool reversed)
{
    Generator generator;
    int counterexamples = 0;
    for (int i = 0; i < 4000; ++i)
    {
        double const stayEnd = generator.Range(-1.0f, 0.05f);
        double const health = generator.Range(0.3f, 1.0f);
        std::size_t const count = 1 + generator.Next() % 3;
        std::array<float, 3> const strength{generator.Range(0.5f, 3.0f), generator.Range(0.5f, 3.0f),
                                            generator.Range(0.5f, 3.0f)};
        double const low = generator.Range(3.0f, 22.0f);
        double const high = generator.Range(static_cast<float>(low), 22.0f);
        counterexamples += FlightLeavesAtRate(stayEnd, health, strength, count, high, reversed) &&
                           !FlightLeavesAtRate(stayEnd, health, strength, count, low, reversed);
    }
    return counterexamples;
}

void TestAu6bRate()
{
    // Class ids as AU6a's record: 0 and 10 the mage's, 6 (death knight) the warrior's
    constexpr std::array<double, 12> measured{12.2, 10.8, 9.7, 7.7, 14.1, 11.0, 10.8, 12.2, 12.2, 7.8, 12.2, 8.8};
    bool same = true;
    for (std::uint8_t id = 0; id < measured.size(); ++id)
        same = same && FlightRate(id) == measured[id];
    Check(same, "AU6b named: the rate table is AU6a's measured one (pooled: loss over seconds x strength)");
    Check(FlightRate(200) == FlightRate(8), "AU6b named: an id without a class takes the mage's");
    Check(FlightRate(9) < FlightRate(5) && FlightRate(5) > 3.5,
          "AU6b named: the priest (dies in a third of its flights) is no longer the lowest, the warlock is");
    int const cases = FlightRateCounterexamples(false);
    std::printf("AU6b invariant rate-leave: 4000 cases, %d counterexamples\n", cases);
    Check(cases == 0, "AU6b: 4000 generated judgements, a higher rate never makes a leave more likely");
    Check(FlightRateCounterexamples(true) > 0, "AU6b: the mutant (a higher rate costs less) is caught");
}

// PLAN AS11a's three wrong rules: each must fail its named case (and the slow and the ranks their generated ones)
// AS28 (AS.43): a chaser that casts or shoots, priced from AS28a's table (scratchpad/awareness-2/AS28a-record.md): one
// slower than the bot stands and casts while the bot is within its reach and is led out once the bot is the leash
// radius plus its reach from its home; one as fast or faster (or of unknown pace) costs as a melee chaser
FlightChaser FlightCasterAt(float pace, float reach = 30.0f)
{
    FlightChaser chaser = FlightChaserAt(1, 0.0f, 0.0f, 11, 0, 0.02, reach);
    chaser.casts = true;
    chaser.pace = pace;
    return chaser;
}

FlightSelf FlightSelfAt(float x, float speed = 7.0f, float slowShare = 0.0f, std::uint32_t slowMs = 0)
{
    FlightSelf self = FlightSelfOf(1.0, speed, slowShare, slowMs);
    self.x = x;
    return self;
}

constexpr char const* FLIGHT_CASTER_CASE =
    "flight: a caster slower than the bot (5.8 against 7 yd/s, reach 30, the bot 5 yd off) costs only until the bot "
    "is out of its reach (25 yd: 3.57 s of 2 %) and resets at its timer (11 s)";

bool FlightCasterCase()
{
    FlightForecast const forecast =
        ForecastFlight(FlightChasersOf({FlightCasterAt(5.8f)}), FlightSelfAt(5.0f), FlightTools{}, 0);
    return forecast.resetMs[0] == 11000 && std::fabs(forecast.lost - 0.02 * 3572 / 1000.0) < 1e-9;
}

// AS28's marked case: a level-6 warrior at 85 % health against one normal creature three levels above it, 5 yd from
// the creature at its home; `casts` with a reach of 30 yd at `pace`, else a melee creature
FightAnswer As28Marked(bool casts, float pace)
{
    FightInput fight;
    fight.healthPct = 85.0f;
    fight.playerClass = 1;
    fight.level = 6;
    fight.x = 5.0f;
    FightUnit& unit = fight.units[fight.count++];
    unit.guid = 1;
    unit.levelDiff = 3;
    unit.casts = casts;
    unit.reachYards = casts ? 30.0f : 5.0f;
    unit.pace = pace;
    return JudgeFight(fight);
}

void TestAs28Caster()
{
    Check(FlightCasterCase(), FLIGHT_CASTER_CASE);
    FlightChaser const melee = FlightChaserAt(1, 0.0f, 0.0f, 11, 0, 0.02, 30.0f);
    auto same = [](FlightChaser const& a, FlightChaser const& b, FlightSelf const& self, std::uint32_t nowMs)
    {
        FlightForecast const one = ForecastFlight(FlightChasersOf({a}), self, FlightTools{}, nowMs);
        FlightForecast const two = ForecastFlight(FlightChasersOf({b}), self, FlightTools{}, nowMs);
        return one.resetMs[0] == two.resetMs[0] && std::fabs(one.lost - two.lost) < 1e-12;
    };
    Check(same(FlightCasterAt(8.0f), melee, FlightSelfAt(5.0f), 0) &&
              same(FlightCasterAt(7.0f), melee, FlightSelfAt(5.0f), 0) &&
              same(FlightCasterAt(0.0f), melee, FlightSelfAt(5.0f), 0),
          "flight: a caster as fast as the bot or faster (8.0, 7.0 yd/s), or of unknown pace, costs as a melee chaser "
          "(22 % until 11 s)");
    Check(same(FlightCasterAt(5.8f), melee, FlightSelfAt(5.0f, 7.0f, 0.5f, 4000), 0),
          "flight: a bot slowed below the caster's pace (3.5 against 5.8 yd/s) is chased as by a melee chaser");
    FlightForecast const out =
        ForecastFlight(FlightChasersOf({FlightCasterAt(5.8f)}), FlightSelfAt(40.0f), FlightTools{}, 20000);
    FlightForecast const meleeOut = ForecastFlight(FlightChasersOf({melee}), FlightSelfAt(40.0f), FlightTools{}, 20000);
    Check(out.lost == 0.0 && out.resetMs[0] == 2858 && meleeOut.resetMs[0] == 4286,
          "flight: past its timer, a caster that stands at its home is led out once the bot is 30 yd plus its reach "
          "from that home (20 yd more: 2.86 s, a melee chaser there 4.29 s), and costs nothing out of its reach");
    flightMutant = FlightMutant::CasterAsMelee;
    Check(!FlightCasterCase(), "mutant: a caster priced as a melee chaser fails its case");
    flightMutant = FlightMutant::None;

    // Invariants over generated chasers that cast, one per case, the bot anywhere within 80 yd, slowed or not
    Generator generator;
    int fastAsMelee = 0, capped = 0, outFree = 0, farther = 0, reach = 0, led = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        std::uint32_t const nowMs = 100000 + generator.Next() % 100000;
        FlightChaser chaser = FlightChaserAt(1, generator.Range(-40.0f, 40.0f), generator.Range(-40.0f, 40.0f),
                                             11 + generator.Next() % 6, nowMs - generator.Next() % 20000,
                                             generator.Range(0.001f, 0.05f), generator.Range(5.0f, 45.0f));
        chaser.homeX = chaser.x + generator.Range(-30.0f, 30.0f);
        chaser.homeY = chaser.y + generator.Range(-30.0f, 30.0f);
        chaser.casts = true;
        FlightSelf self = FlightSelfOf(1.0, generator.Range(3.0f, 14.0f));
        self.x = chaser.x + generator.Range(-80.0f, 80.0f);
        self.y = chaser.y + generator.Range(-80.0f, 80.0f);
        if (generator.Next() % 2)
        {
            self.slowShare = generator.Range(0.0f, 1.0f);
            self.slowMs = generator.Next() % 10000;
        }
        double const pace = FlightPaceAt(self, FlightTools{}, 0.0);
        auto forecastOf = [&](FlightChaser const& one, FlightSelf const& at)
        { return ForecastFlight(FlightChasersOf({one}), at, FlightTools{}, nowMs); };

        // As fast as the bot or faster: as the same creature in melee
        FlightChaser fast = chaser;
        fast.pace = static_cast<float>(pace) + generator.Range(0.01f, 3.0f);  // past the float rounding of `pace`
        FlightChaser asMelee = fast;
        asMelee.casts = false;
        FlightForecast const fastOne = forecastOf(fast, self);
        FlightForecast const meleeOne = forecastOf(asMelee, self);
        fastAsMelee += fastOne.resetMs[0] != meleeOne.resetMs[0] || std::fabs(fastOne.lost - meleeOne.lost) > 1e-12;

        if (!(pace > 0.5))
            continue;
        FlightChaser slow = chaser;
        slow.pace = generator.Range(0.1f, static_cast<float>(pace) - 0.01f);
        FlightForecast const base = forecastOf(slow, self);
        double const yards = PlanarDistance(slow.x, slow.y, self.x, self.y);
        // At most its rate until its reset; nothing once the bot is out of its reach
        capped += base.lost > slow.costPerSecond * base.resetMs[0] / 1000.0 + 1e-12;
        outFree += yards >= slow.reachYards && base.lost != 0.0;
        // Its reset: no earlier than its timer, nor (while it stands within its leash) than the bot's lead to the
        // leash radius plus its reach from its home
        double const home = PlanarDistance(slow.x, slow.y, slow.homeX, slow.homeY);
        std::int64_t const timer = static_cast<std::int64_t>(slow.lastStrikeMs) + slow.timerSeconds * 1000 - nowMs;
        led += base.resetMs[0] < std::max<std::int64_t>(0, timer) ||
               (home < FLIGHT_LEASH_RADIUS_YARDS &&
                base.resetMs[0] < FlightCoverMs(FLIGHT_LEASH_RADIUS_YARDS + slow.reachYards -
                                                    PlanarDistance(self.x, self.y, slow.homeX, slow.homeY),
                                                self, FlightTools{}));
        // A longer reach costs no less
        FlightChaser longer = slow;
        longer.reachYards += generator.Range(0.1f, 20.0f);
        reach += forecastOf(longer, self).lost < base.lost - 1e-12;
        // The bot farther from a caster that stands at its home costs no more
        FlightChaser atHome = slow;
        atHome.homeX = atHome.x;
        atHome.homeY = atHome.y;
        if (yards > 0.1)
        {
            float const more = generator.Range(0.1f, 30.0f);
            FlightSelf away = self;
            away.x = self.x + static_cast<float>((self.x - slow.x) / yards) * more;
            away.y = self.y + static_cast<float>((self.y - slow.y) / yards) * more;
            farther += forecastOf(atHome, away).lost > forecastOf(atHome, self).lost + 1e-12;
        }
    }
    std::printf(
        "AS28 invariants: %d cases, counterexamples: as melee %d, capped %d, out of reach %d, led %d, reach %d, "
        "farther %d (seed %u)\n",
        INVARIANT_CASES, fastAsMelee, capped, outFree, led, reach, farther, SEED);
    Check(fastAsMelee == 0,
          "AS28 invariant: a caster as fast as the bot or faster costs as the same creature in melee");
    Check(
        capped == 0 && outFree == 0,
        "AS28 invariant: a slower caster costs at most its rate until its reset, nothing once the bot is out of reach");
    Check(led == 0,
          "AS28 invariant: a slower caster resets no earlier than its timer and, within its leash, than the "
          "bot's lead to the leash radius plus its reach from its home");
    Check(reach == 0 && farther == 0,
          "AS28 invariant: a longer reach costs no less, a bot farther from a caster at its home no more");

    // The marked case (PLAN AS28's exit): what the judgement answers
    FightAnswer const asMelee = As28Marked(false, 0.0f);
    FightAnswer const slower = As28Marked(true, 5.8f);
    FightAnswer const faster = As28Marked(true, 8.0f);
    auto word = [](FightAnswer const& answer) { return answer.verdict == FightVerdict::Leave ? "leave" : "stay"; };
    std::printf(
        "AS28 marked case (level-6 warrior, 85 %%, one creature 3 levels above, 5 yd off): stay end %.3f; "
        "melee: leave end %.3f (cost %.3f) %s; caster 5.8 yd/s: leave end %.3f (cost %.3f) %s; caster 8.0 "
        "yd/s: leave end %.3f (cost %.3f) %s\n",
        asMelee.stayEnd, asMelee.leaveEnd, asMelee.cost, word(asMelee), slower.leaveEnd, slower.cost, word(slower),
        faster.leaveEnd, faster.cost, word(faster));
    Check(slower.cost < asMelee.cost && std::fabs(faster.cost - asMelee.cost) < 1e-12 &&
              std::fabs(slower.stayEnd - asMelee.stayEnd) < 1e-12,
          "AS28 marked case: the slower caster's flight costs less than the melee creature's, the faster one's the "
          "same; staying costs the same");
}

void TestAs11aMutants()
{
    flightMutant = FlightMutant::SlowForEver;
    Check(!FlightSlowCase() && FlightGenerated(false).slow, "mutant: a slow counted for ever fails its cases");
    flightMutant = FlightMutant::TimerFromBlow;
    Check(!FlightTimerCase(), "mutant: the timer counted from the chaser's own blow fails its case");
    flightMutant = FlightMutant::HomeAsRange;
    Check(!FlightRankCase() && FlightGenerated(false).ranks,
          "mutant: a chaser's home kept as a ranked range fails its cases");
    flightMutant = FlightMutant::WaterFromSwimmer;
    Check(!FlightShedCase(), "mutant: water taken to from one that follows into it fails its case");
    flightMutant = FlightMutant::WaterPastChaser;
    Check(!FlightWaterPastCase(), "mutant: water past a chaser fails its case");
    flightMutant = FlightMutant::PullFromNow;
    Check(!FlightPullCase(), "mutant: a pull that costs from its pull, its head start not counted, fails its case");
    flightMutant = FlightMutant::PullDelaysAll;
    Check(!FlightPullCase() && FlightGenerated(false).pull,
          "mutant: a pull's head start that delays every chaser fails its case and the invariant");
    flightMutant = FlightMutant::PullChasedFromBehind;
    Check(!FlightPullCase() && !FlightPullTableCase(),
          "mutant: a pull chased from behind at the pace difference (as built in AS27b) fails its case and the table");
    flightMutant = FlightMutant::None;
}

// The replay's other cost source, the one not taken: the health share lost since the take over its seconds (0 at the
// take, when nothing is seen yet)
double FlightCostSeen(double lostShare, std::uint32_t sinceTakeMs)
{
    return sinceTakeMs ? std::max(0.0, lostShare) * 1000.0 / sinceTakeMs : 0.0;
}

// AS11a step 4: AS2's measured chases through the forecast, the cost per second by the estimate and by the loss seen
// (the measure: scratchpad/awareness-2/AS11a-record.md). Prints the totals; the table per cell goes to `tableFile`
void TestAs11aReplay(char const* file, char const* tableFile)
{
    std::ifstream in(file);
    std::string line;
    if (!in || !std::getline(in, line))
    {
        std::printf("AS11a replay: no data (%s)\n", file);
        Check(false, "flight replay: tests/data/as-chase-cases.tsv is read");
        return;
    }
    std::vector<std::string> const head = Cells(line, '\t');
    char const* const names[] = {"case",   "arm",       "tool",   "class", "minlevel", "chasers", "hp_start",
                                 "hp_max", "speed_bot", "walked", "end",   "end_ms",   "blows"};
    std::array<int, 13> col{};
    bool header = true;
    for (std::size_t i = 0; i < col.size(); ++i)
        header = header && (col[i] = ColumnOf(head, names[i])) >= 0;
    Check(header, "flight replay: the header names its columns");
    if (!header)
        return;
    enum Column
    {
        Case,
        Arm,
        Tool,
        Class,
        MinLevel,
        ChaserCount,
        HpStart,
        HpMax,
        SpeedBot,
        Walked,
        End,
        EndMs,
        Blows
    };
    struct Cell
    {
        int scored = 0, deadline = 0, path = 0;
        std::array<int, 2> agree{}, falseCatch{}, miss{};
        std::vector<double> forecastS, measuredS;
    };
    std::map<std::string, Cell> cells;
    std::map<std::string, Cell> arms;
    int rows = 0;
    while (std::getline(in, line))
    {
        std::vector<std::string> const cell = Cells(line, '\t');
        if (cell.size() != head.size())
            continue;
        ++rows;
        auto const at = [&](Column c) { return cell[col[c]]; };
        Cell& row = cells[at(Case)];
        Cell& arm = arms[at(Arm)];
        if (std::atof(at(Walked).c_str()) < 5.0)
        {
            ++row.path;
            ++arm.path;
            continue;
        }
        std::string const end = at(End);
        if (end != "reset" && end != "died")
        {
            ++row.deadline;
            ++arm.deadline;
            continue;
        }
        int const chaserCount = std::max(1, std::atoi(at(ChaserCount).c_str()));
        double const hpMax = std::atof(at(HpMax).c_str());
        double const hpStart = std::atof(at(HpStart).c_str());
        float const speed = static_cast<float>(std::atof(at(SpeedBot).c_str()));
        float const walked = static_cast<float>(std::atof(at(Walked).c_str()));
        std::uint32_t const endMs = static_cast<std::uint32_t>(std::atol(at(EndMs).c_str()));
        std::uint32_t const timer = LeashTimerSeconds(std::atoi(at(MinLevel).c_str()));
        double const estimate =
            FlightCostEstimate(static_cast<std::uint8_t>(std::atoi(at(Class).c_str())), Rank::Normal, 0);
        // The moments: the take, then each blow before the end with the health after it
        std::vector<std::pair<std::uint32_t, double>> moments{{0, hpStart}};
        if (at(Blows) != "-")
            for (std::string const& blow : Cells(at(Blows), ','))
            {
                std::size_t const colon = blow.find(':');
                std::uint32_t const ms = static_cast<std::uint32_t>(std::atol(blow.substr(0, colon).c_str()));
                if (ms < endMs)
                    moments.emplace_back(ms, std::atof(blow.substr(colon + 1).c_str()));
            }
        bool const died = end == "died";
        for (int source = 0; source < 2; ++source)
        {
            bool caught = false;
            for (auto const& [ms, hp] : moments)
            {
                double const seen = FlightCostSeen((hpStart - hp) / hpMax, ms) / chaserCount;
                float const away = std::min(speed * static_cast<float>(ms) / 1000.0f, walked);
                FlightChasers chasers;
                for (int c = 0; c < chaserCount && c < static_cast<int>(FIGHT_UNITS_MAX); ++c)
                    chasers.units[chasers.count++] = FlightChaserAt(static_cast<std::uint64_t>(c + 1), away, 0.0f,
                                                                    timer, 0, source ? seen : estimate);
                FlightTools tools;
                if (at(Tool) == "root" && ms < 4000)
                    tools.tools[tools.count++] = FlightTool{FlightToolKind::Hold, 0, 4000 - ms, 0.0f};
                caught = caught || !ForecastFlight(chasers, FlightSelfOf(hp / hpMax, speed), tools, ms).lives;
            }
            for (Cell* c : {&row, &arm})
            {
                if (caught == died)
                    ++c->agree[source];
                else if (caught)
                    ++c->falseCatch[source];
                else
                    ++c->miss[source];
            }
        }
        ++row.scored;
        ++arm.scored;
        if (!died)
        {
            FlightChasers chasers = FlightChasersOf({FlightChaserAt(1, 0.0f, 0.0f, timer, 0, 0.0)});
            double const forecastS =
                ForecastFlight(chasers, FlightSelfOf(1.0, speed), FlightTools{}, 0).lastResetMs / 1000.0;
            for (Cell* c : {&row, &arm})
            {
                c->forecastS.push_back(forecastS);
                c->measuredS.push_back(endMs / 1000.0);
            }
        }
    }
    auto median = [](std::vector<double> values)
    {
        if (values.empty())
            return -1.0;
        std::sort(values.begin(), values.end());
        return values[(values.size() - 1) / 2];
    };
    Cell all;
    for (auto const& [name, c] : arms)
    {
        all.scored += c.scored;
        all.deadline += c.deadline;
        all.path += c.path;
        for (int source = 0; source < 2; ++source)
        {
            all.agree[source] += c.agree[source];
            all.falseCatch[source] += c.falseCatch[source];
            all.miss[source] += c.miss[source];
        }
        all.forecastS.insert(all.forecastS.end(), c.forecastS.begin(), c.forecastS.end());
        all.measuredS.insert(all.measuredS.end(), c.measuredS.begin(), c.measuredS.end());
    }
    arms["all"] = all;
    auto rowText = [&](std::string const& name, Cell const& c)
    {
        char text[200];
        std::snprintf(text, sizeof(text), "%-26s %3d %3d %3d | %3d %3d %3d | %3d %3d %3d | %5.1f %5.1f\n", name.c_str(),
                      c.scored, c.deadline, c.path, c.agree[0], c.falseCatch[0], c.miss[0], c.agree[1], c.falseCatch[1],
                      c.miss[1], median(c.forecastS), median(c.measuredS));
        return std::string(text);
    };
    std::string const title =
        "cell                       scored deadline path | estimate agree falsecatch miss | "
        "seen agree falsecatch miss | reset s forecast measured (medians)\n";
    if (tableFile)
    {
        std::ofstream table(tableFile);
        table << title;
        for (auto const& [name, c] : cells)
            table << rowText(name, c);
        for (auto const& [name, c] : arms)
            table << rowText("arm " + name, c);
    }
    std::fputs(title.c_str(), stdout);
    for (auto const& [name, c] : arms)
        std::fputs(rowText("AS11a replay arm " + name, c).c_str(), stdout);
    Check(rows == 342, "flight replay: AS2's 342 bots are read");
}

// AS12a (AS.28): the flight's gate by kind and purpose. Every attack kind is refused in every moment of a flight, with
// every purpose, scope, cast time and target; outside a flight every row passes
void TestAs12aAttacksRefused()
{
    using spec::Kind;
    constexpr std::array<Kind, 15> attacks = {Kind::Opener,  Kind::Builder,   Kind::Spender,  Kind::Filler,
                                              Kind::Aoe,     Kind::Taunt,     Kind::Pet,      Kind::Proc,
                                              Kind::Dispel,  Kind::Interrupt, Kind::Cooldown, Kind::Recover,
                                              Kind::Renewal, Kind::Form,      Kind::Redirect};
    constexpr std::array<spec::Purpose, 3> purposes = {spec::Purpose::Close, spec::Purpose::Escape,
                                                       spec::Purpose::Free};
    constexpr std::array<spec::HealScope, 4> scopes = {spec::HealScope::One, spec::HealScope::Group,
                                                       spec::HealScope::GroupHard, spec::HealScope::Self};
    bool attackRefused = true;
    bool outsidePasses = true;
    std::size_t toolKinds = 0;
    for (std::size_t k = 0; k < spec::KIND_COUNT; ++k)
    {
        Kind const kind = static_cast<Kind>(k);
        bool const attack = std::find(attacks.begin(), attacks.end(), kind) != attacks.end();
        bool anyPass = false;
        for (spec::Purpose const purpose : purposes)
            for (spec::HealScope const scope : scopes)
                for (bool const castTime : {false, true})
                    for (bool const healsBot : {false, true})
                    {
                        FlightGateRow const row{kind, purpose, scope, castTime};
                        outsidePasses = outsidePasses && FlightRowPasses(FleeMoments{}, row, healsBot);
                        for (bool const inReach : {false, true})
                        {
                            bool const passes = FlightRowPasses(FleeMoments{true, inReach}, row, healsBot);
                            anyPass = anyPass || passes;
                            attackRefused = attackRefused && !(attack && passes);
                        }
                    }
        toolKinds += anyPass;
    }
    Check(attackRefused,
          "flight gate: no attack, taunt, pet, proc, dispel, interrupt, cooldown, recover, renewal, form or "
          "redirect row passes during a flight");
    Check(outsidePasses, "flight gate: outside a flight every row passes (the gate is a no-op)");
    Check(toolKinds == 5, "flight gate: exactly five kinds can pass: defensive, shed, control, move tool, heal");
}

// AS12a: the four purposes of AS.28 by name: survive, get away, hinder, get free; each instant only
void TestAs12aPurposes()
{
    using spec::Kind;
    using spec::Purpose;
    FleeMoments const fleeing{true, false};
    FleeMoments const inReach{true, true};
    FlightGateRow const defensive{Kind::Defensive, Purpose::Close, spec::HealScope::One, false};
    FlightGateRow const control{Kind::Control, Purpose::Close, spec::HealScope::One, false};
    FlightGateRow const escape{Kind::MoveTool, Purpose::Escape, spec::HealScope::One, false};
    FlightGateRow const closer{Kind::MoveTool, Purpose::Close, spec::HealScope::One, false};
    FlightGateRow const getFree{Kind::MoveTool, Purpose::Free, spec::HealScope::One, false};
    FlightGateRow const healOne{Kind::Heal, Purpose::Close, spec::HealScope::One, false};
    FlightGateRow const healGroup{Kind::Heal, Purpose::Close, spec::HealScope::Group, false};
    FlightGateRow const healHard{Kind::Heal, Purpose::Close, spec::HealScope::GroupHard, false};

    Check(FlightRowPasses(fleeing, defensive, false) && FlightRowPasses(inReach, defensive, false),
          "flight gate: survive: an instant defensive passes (its own health rule decides when)");
    FlightGateRow const shed{Kind::Shed, Purpose::Close, spec::HealScope::One, false};
    FlightGateRow const redirect{Kind::Redirect, Purpose::Close, spec::HealScope::One, false};
    Check(FlightRowPasses(fleeing, shed, false) && FlightRowPasses(inReach, shed, false) &&
              !FlightRowPasses(fleeing, redirect, false) && !FlightRowPasses(inReach, redirect, false) &&
              !FlightAttackKind(Kind::Shed) && FlightAttackKind(Kind::Redirect),
          "flight gate (CF.253): a threat shed passes as a defensive does; a redirect is refused as a cooldown is");
    FlightGateRow slowDefensive = defensive;
    slowDefensive.castTime = true;
    Check(!FlightRowPasses(fleeing, slowDefensive, false), "flight gate: a defensive with a cast time is refused");
    Check(FlightRowPasses(fleeing, escape, false) && FlightRowPasses(inReach, escape, false),
          "flight gate: get away: an instant move tool of purpose Escape passes");
    Check(!FlightRowPasses(fleeing, closer, false) && !FlightRowPasses(inReach, closer, false),
          "flight gate: a gap closer (move tool of purpose Close) is refused");
    Check(FlightRowPasses(fleeing, control, false) && FlightRowPasses(inReach, control, false),
          "flight gate: hinder: an instant control row passes");
    FlightGateRow slowControl = control;
    slowControl.castTime = true;
    Check(!FlightRowPasses(inReach, slowControl, false), "flight gate: a control row with a cast time is refused");
    Check(FlightRowPasses(fleeing, getFree, false) && FlightRowPasses(inReach, getFree, false),
          "flight gate: get free: an instant move tool of purpose Free passes in any flight (CF.210: its row decides)");
    FlightGateRow slowFree = getFree;
    slowFree.castTime = true;
    Check(!FlightRowPasses(fleeing, slowFree, false) && !FlightRowPasses(inReach, slowFree, false),
          "flight gate: a get-free tool with a cast time is refused");
    Check(FlightRowPasses(fleeing, healOne, true) && !FlightRowPasses(fleeing, healOne, false),
          "flight gate: survive: an instant heal of one passes only when its target is the bot itself");
    Check(!FlightRowPasses(fleeing, healGroup, true) && !FlightRowPasses(fleeing, healHard, true),
          "flight gate: a group heal is refused even with the bot as its target");
    FlightGateRow slowHeal = healOne;
    slowHeal.castTime = true;
    Check(!FlightRowPasses(fleeing, slowHeal, true), "flight gate: a heal with a cast time is refused");
    // CF17c (CF.189): a race heal, scope Self, heals the bot whatever its target value says
    FlightGateRow const healSelf{Kind::Heal, Purpose::Close, spec::HealScope::Self, false};
    Check(FlightRowPasses(fleeing, healSelf, false) && FlightRowPasses(inReach, healSelf, true),
          "flight gate: survive: an instant heal of scope Self passes");
    FlightGateRow slowSelf = healSelf;
    slowSelf.castTime = true;
    Check(!FlightRowPasses(fleeing, slowSelf, false), "flight gate: a heal of scope Self with a cast time is refused");
}

// AS12a: an action's name with several rows passes only when every row does; a name without a row is refused
void TestAs12aNames()
{
    using spec::Kind;
    using spec::Purpose;
    FleeMoments const fleeing{true, false};
    FlightGateRow const escape{Kind::MoveTool, Purpose::Escape, spec::HealScope::One, false};
    FlightGateRow const closer{Kind::MoveTool, Purpose::Close, spec::HealScope::One, false};
    FlightGateRow const defensive{Kind::Defensive, Purpose::Close, spec::HealScope::One, false};
    FlightGateRow const heal{Kind::Heal, Purpose::Close, spec::HealScope::One, false};
    std::array<FlightGateRow, 2> const dash = {escape, closer};
    std::array<FlightGateRow, 2> const twoEscapes = {escape, escape};
    std::array<FlightGateRow, 2> const shieldAndHeal = {defensive, heal};

    Check(!FlightNamePasses(fleeing, {}, false) && FlightNamePasses(FleeMoments{}, {}, false),
          "flight gate: an action without a row is refused during a flight and passes outside one");
    Check(FlightNamePasses(fleeing, dash, false) && FlightNamePasses(FleeMoments{}, dash, false),
          "flight gate: a name that is an escape in one row and a gap closer in another passes (AS.36)");
    Check(FlightNamePasses(fleeing, twoEscapes, false), "flight gate: a name whose rows all pass passes");
    std::array<FlightGateRow, 1> const healOnly = {heal};
    Check(FlightNamePasses(fleeing, shieldAndHeal, false) && FlightNamePasses(fleeing, shieldAndHeal, true),
          "flight gate: a name with a defensive and a heal row passes by its defensive (AS.36)");
    Check(!FlightNamePasses(fleeing, healOnly, false) && FlightNamePasses(fleeing, healOnly, true),
          "flight gate: a name with a heal row passes only with the bot as the heal's target");
}

// AS12b (AS.36, tentative): a name passes when one of its rows passes and none of its rows is an attack kind
void TestAs12bNames()
{
    using spec::Kind;
    using spec::Purpose;
    FleeMoments const fleeing{true, true};
    FlightGateRow const escape{Kind::MoveTool, Purpose::Escape, spec::HealScope::One, false};
    FlightGateRow const closer{Kind::MoveTool, Purpose::Close, spec::HealScope::One, false};
    FlightGateRow const getFree{Kind::MoveTool, Purpose::Free, spec::HealScope::One, false};
    FlightGateRow const dispel{Kind::Dispel, Purpose::Close, spec::HealScope::One, false};
    FlightGateRow const control{Kind::Control, Purpose::Close, spec::HealScope::One, false};
    FlightGateRow const recover{Kind::Recover, Purpose::Close, spec::HealScope::One, false};
    std::array<FlightGateRow, 2> const charge = {closer, closer};
    std::array<FlightGateRow, 2> const freedom = {dispel, getFree};
    std::array<FlightGateRow, 2> const thunderstorm = {escape, recover};
    std::array<FlightGateRow, 2> const hamstring = {control, control};

    Check(!FlightNamePasses(fleeing, charge, false), "flight gate: a pure gap closer is refused (no row passes)");
    Check(FlightNamePasses(fleeing, freedom, false),
          "flight gate: a dispel and a get-free row of one name pass while fleeing (CF.210)");
    Check(FlightNamePasses(fleeing, thunderstorm, false), "flight gate: an escape with a mana row passes");
    Check(FlightNamePasses(fleeing, hamstring, false), "flight gate: a hinder with two control rows passes");
    for (Kind const attack : {Kind::Builder, Kind::Spender, Kind::Filler, Kind::Opener, Kind::Aoe, Kind::Proc,
                              Kind::Cooldown, Kind::Taunt, Kind::Pet, Kind::Interrupt})
    {
        std::array<FlightGateRow, 2> const shared = {
            escape, FlightGateRow{attack, Purpose::Close, spec::HealScope::One, false}};
        Check(FlightAttackKind(attack) && !FlightNamePasses(fleeing, shared, true),
              "flight gate: a name with an attack row is refused, whatever its other rows");
    }
    for (Kind const other : {Kind::Defensive, Kind::Dispel, Kind::MoveTool, Kind::Heal, Kind::Form, Kind::Renewal,
                             Kind::Recover, Kind::Control})
        Check(!FlightAttackKind(other), "flight gate: the survive, move, hinder and upkeep kinds are no attack");
}

// AS12b (AS.27, AS.36 tentative): the forecast counts a ready tool as used now. Any hostile spell on a chaser restarts
// its timer at the cast (Unit::AtTargetAttacked); a stun, fear or disorient also pauses it for its length
// (Creature::Update extends the leash while UNIT_STATE_LOST_CONTROL); a root does not pause it
// AS31: the flight's casts by spell
void TestAs31Casts()
{
    FlightCasts flight;
    NoteFlightCast(flight, 100);
    NoteFlightCast(flight, 200);
    NoteFlightCast(flight, 100);
    Check(flight.count == 2 && flight.spells[0] == 100 && flight.casts[0] == 2 && flight.casts[1] == 1,
          "as31: a spell has one row, its casts counted");
    for (std::uint32_t spell = 1; spell <= FLIGHT_CASTS_MAX + 2; ++spell)
        NoteFlightCast(flight, spell);
    NoteFlightCast(flight, 100);
    Check(flight.count == FLIGHT_CASTS_MAX && flight.casts[0] == 3,
          "as31: a full list keeps its spells and still counts them");
}

void TestAs12bTools()
{
    std::uint32_t const nowMs = 5000;
    // Struck at 0, 11 s timer: 6 s left at 5 s; the lead (30 yd at 7 yd/s) is shorter
    FlightChasers const one = FlightChasersOf({FlightChaserAt(1, 0.0f, 0.0f, 11, 0, 0.05)});
    FlightForecast const bare = ForecastFlight(one, FlightSelfOf(1.0), FlightTools{}, nowMs);
    Check(bare.resetMs[0] == 6000 && std::fabs(bare.lost - 0.30) < 1e-9, "flight tools: the case without a tool");
    FlightTools root;
    AddFlightTool(root, FlightTool{FlightToolKind::Hold, 0, 4000, 0.0f, true, false});
    FlightForecast const rooted = ForecastFlight(one, FlightSelfOf(1.0), root, nowMs);
    Check(rooted.resetMs[0] == 11000 && std::fabs(rooted.lost - 0.35) < 1e-9,
          "flight tools: a root restarts the timer at the cast and holds the chaser for its length, no pause");
    FlightTools stun;
    AddFlightTool(stun, FlightTool{FlightToolKind::Hold, 0, 4000, 0.0f, true, true});
    FlightForecast const stunned = ForecastFlight(one, FlightSelfOf(1.0), stun, nowMs);
    Check(stunned.resetMs[0] == 15000 && std::fabs(stunned.lost - 0.55) < 1e-9,
          "flight tools: a stun restarts the timer and pauses it for its length (11 s + 4 s, 4 s held)");
    FlightTools snare;
    AddFlightTool(snare, FlightTool{FlightToolKind::Strike, 0, 0, 0.0f, true, false});
    FlightForecast const snared = ForecastFlight(one, FlightSelfOf(1.0), snare, nowMs);
    Check(snared.resetMs[0] == 11000 && std::fabs(snared.lost - 0.55) < 1e-9,
          "flight tools: a hostile spell that holds nothing (a snare) still restarts the timer");
    Check(snared.lost > bare.lost, "flight tools: a strike can make the forecast worse, as the engine does");
    FlightTools other;
    AddFlightTool(other, FlightTool{FlightToolKind::Hold, 1, 4000, 0.0f, true, true});
    Check(ForecastFlight(one, FlightSelfOf(1.0), other, nowMs).resetMs[0] == bare.resetMs[0],
          "flight tools: a tool on another chaser leaves this one's reset");
    FlightTools kept;
    AddFlightTool(kept, FlightTool{FlightToolKind::Hold, 0, 4000, 0.0f});
    Check(ForecastFlight(one, FlightSelfOf(1.0), kept, nowMs).resetMs[0] == bare.resetMs[0],
          "flight tools: a hold already cast (no strike) keeps the chaser's timer: AS11a's replay unchanged");
    // A get-free tool ends the slow on the bot now
    FlightChasers const far = FlightChasersOf({FlightChaserAt(1, 0.0f, 0.0f, 1, 0, 0.01)});
    FlightTools freeing;
    AddFlightTool(freeing, FlightTool{FlightToolKind::Free, 0, 0, 0.0f});
    std::uint32_t const slowed = ForecastFlight(far, FlightSelfOf(1.0, 7.0f, 0.5f, 10000), FlightTools{}, 0).resetMs[0];
    std::uint32_t const freed = ForecastFlight(far, FlightSelfOf(1.0, 7.0f, 0.5f, 10000), freeing, 0).resetMs[0];
    Check(freed < slowed && freed == ForecastFlight(far, FlightSelfOf(1.0), FlightTools{}, 0).resetMs[0],
          "flight tools: a get-free tool ends the slow at once (the lead as unslowed)");
    // A speed tool never lengthens the lead
    FlightTools speed;
    AddFlightTool(speed, FlightTool{FlightToolKind::Speed, 0, 3000, 0.4f});
    Check(ForecastFlight(far, FlightSelfOf(1.0), speed, 0).resetMs[0] <
              ForecastFlight(far, FlightSelfOf(1.0), FlightTools{}, 0).resetMs[0],
          "flight tools: a speed tool shortens the lead of a chaser reached at the bot's pace");
    FlightTools heal;
    AddFlightTool(heal, FlightTool{FlightToolKind::Health, 0, 0, 0.25f});
    Check(std::fabs(ForecastFlight(one, FlightSelfOf(0.5), heal, nowMs).healthEnd - (0.75 - bare.lost)) < 1e-9,
          "flight tools: a heal adds its share to the health at the end");
    FlightTools full;
    for (std::size_t i = 0; i < FLIGHT_TOOLS_MAX; ++i)
        AddFlightTool(full, FlightTool{FlightToolKind::Health, 0, 0, 0.01f});
    Check(!AddFlightTool(full, FlightTool{}) && full.count == FLIGHT_TOOLS_MAX,
          "flight tools: the list holds FLIGHT_TOOLS_MAX tools, the next is refused");
}

// AS13 (AS.29, INTERFACE.md §19.4): the careful stretch after a flight and the one danger in it. A flight of a
// generated sequence: its take and its end (time, map, place), how it ended, whether the layer found no ground at its
// last step, whether the bot rose before its take, and the danger AfterFlight raised at its end
struct As13Flight
{
    StretchAt take;
    StretchAt end;
    FlightOutcome outcome = FlightOutcome::Reset;
    bool noGround = false;
    bool rise = false;
    DangerCause raised = DangerCause::None;
};

StretchAt As13At(std::uint32_t seconds, float x, float y = 0.0f, std::uint32_t mapId = 0)
{
    return StretchAt{seconds * 1000, mapId, x, y};
}

// The reference, written apart from the rule: a stretch is a survived flight's end (not died, ground found), at its
// take's place, for ROW_SECONDS from its end, within ROW_YARDS, on its map; a rise closes it
bool As13Opens(As13Flight const& flight) { return flight.outcome != FlightOutcome::Died && !flight.noGround; }

bool As13Within(StretchAt const& from, std::uint32_t fromMs, StretchAt const& at)
{
    return from.mapId == at.mapId && at.nowMs - fromMs < ROW_SECONDS * 1000 &&
           std::hypot(from.x - at.x, from.y - at.y) <= ROW_YARDS;
}

// Whether flight k's take lies in the stretch of the newest survived flight before it, with no rise since
bool As13InEffect(std::vector<As13Flight> const& flights, std::size_t k)
{
    for (std::size_t j = k; j-- > 0;)
    {
        if (flights[j + 1].rise)
            return false;
        if (As13Opens(flights[j]))
            return As13Within(flights[j].take, flights[j].end.nowMs, flights[k].take);
    }
    return false;
}

As13Flight As13Run(FlightStretch& stretch, As13Flight flight)
{
    if (flight.rise)
        StretchAtRise(stretch);
    flight.raised = AfterFlight(stretch, FlightSeen{flight.take, flight.end, flight.outcome, flight.noGround});
    return flight;
}

void TestAs13Named()
{
    Check(AllWordsDistinct<DangerCause>() && !std::strcmp(Word(DangerCause::FledTwice), "fled_twice") &&
              !std::strcmp(Word(DangerCause::NoTarget), "no_target") &&
              !std::strcmp(Word(DangerCause::WaitOut), "wait_out") &&
              !std::strcmp(Word(DangerCause::WayBlocked), "way_blocked"),
          "danger: every cause has its word (no_target, wait_out, fled_twice, way_blocked)");
    FlightStretch stretch;
    As13Flight first{As13At(0, 0.0f), As13At(10, 30.0f), FlightOutcome::Reset};
    first = As13Run(stretch, first);
    Check(first.raised == DangerCause::None && stretch.open && stretch.startMs == 10000 && stretch.x == 0.0f &&
              DangerAt(stretch, As13At(11, 30.0f)) == DangerCause::None,
          "danger: the first flight raises none; its reset opens the stretch at the take's place from its end");
    As13Flight second{As13At(60, 10.0f), As13At(80, 50.0f), FlightOutcome::Ground};
    second = As13Run(stretch, second);
    Check(second.raised == DangerCause::FledTwice && DangerAt(stretch, As13At(81, 50.0f)) == DangerCause::FledTwice &&
              DangerAt(stretch, As13At(81, 50.0f, 0.0f, 1)) == DangerCause::None &&
              DangerAt(stretch, As13At(81, 95.0f)) == DangerCause::None &&
              DangerAt(stretch, As13At(80 + ROW_SECONDS, 50.0f)) == DangerCause::None &&
              DangerAt(stretch, As13At(80 + ROW_SECONDS - 1, 50.0f + ROW_YARDS)) == DangerCause::FledTwice,
          "danger: a second flight within the stretch raises fled_twice, kept at the bot's place at its end until "
          "the bot leaves 40 yd or 300 s pass");
    As13Flight third{As13At(100, 5.0f), As13At(110, 40.0f), FlightOutcome::Bound};
    third = As13Run(stretch, third);
    Check(third.raised == DangerCause::None && stretch.startMs == 110000 &&
              DangerAt(stretch, As13At(111, 40.0f)) == DangerCause::FledTwice,
          "danger: a third flight in the same stretch raises none (once per stretch); the danger stays");

    FlightStretch died;
    As13Run(died, As13Flight{As13At(0, 0.0f), As13At(10, 20.0f), FlightOutcome::Died});
    As13Flight afterDeath = As13Run(died, As13Flight{As13At(20, 0.0f), As13At(30, 20.0f), FlightOutcome::Reset});
    Check(afterDeath.raised == DangerCause::None, "danger: a flight that ends in death opens no stretch");

    FlightStretch noGround;
    As13Run(noGround, As13Flight{As13At(0, 0.0f), As13At(22, 0.0f), FlightOutcome::Bound, true});
    As13Flight again = As13Run(noGround, As13Flight{As13At(27, 0.0f), As13At(49, 0.0f), FlightOutcome::Bound, true});
    Check(!noGround.open && again.raised == DangerCause::None,
          "danger: a flight whose layer found no ground opens no stretch, so the engine rule's next take raises none");

    FlightStretch rose;
    As13Run(rose, As13Flight{As13At(0, 0.0f), As13At(10, 20.0f), FlightOutcome::Reset});
    As13Flight afterRise{As13At(60, 0.0f), As13At(70, 20.0f), FlightOutcome::Reset};
    afterRise.rise = true;
    afterRise = As13Run(rose, afterRise);
    Check(afterRise.raised == DangerCause::None && rose.open,
          "danger: a rise closes the flight's stretch: the next flight is a first one");

    FlightStretch late;
    As13Run(late, As13Flight{As13At(0, 0.0f), As13At(10, 20.0f), FlightOutcome::Reset});
    As13Flight out = As13Run(late, As13Flight{As13At(10 + ROW_SECONDS, 0.0f), As13At(320, 20.0f)});
    As13Flight far = As13Run(late, As13Flight{As13At(330, ROW_YARDS + 1.0f), As13At(340, 60.0f)});
    As13Flight in = As13Run(late, As13Flight{As13At(350, ROW_YARDS + 5.0f), As13At(360, 60.0f)});
    Check(out.raised == DangerCause::None && far.raised == DangerCause::None && in.raised == DangerCause::FledTwice,
          "danger: a flight after 300 s or beyond 40 yd is a first one; a new stretch raises once again");

    // ASL1 (order-one-flight): the flight ended 58 yd from its take; the look again holds there, not the place's rule
    FlightStretch back;
    As13Run(back, As13Flight{As13At(0, 0.0f), As13At(12, 58.0f), FlightOutcome::Reset});
    FlightStretch none;
    As13Run(none, As13Flight{As13At(0, 0.0f), As13At(12, 20.0f), FlightOutcome::Died});
    Check(AfterSurvivedFlight(back, As13At(15, 45.0f)) && !InFlightStretch(back, As13At(15, 45.0f)) &&
              AfterSurvivedFlight(back, As13At(11 + ROW_SECONDS, 90.0f)) &&
              !AfterSurvivedFlight(back, As13At(12 + ROW_SECONDS, 0.0f)) &&
              !AfterSurvivedFlight(back, As13At(15, 0.0f, 0.0f, 1)) && !AfterSurvivedFlight(none, As13At(15, 0.0f)),
          "relook: after a survived flight wherever the bot stands (45 and 90 yd from the take), until 300 s pass, "
          "on its map; a flight that ends in death is none");
}

// Generated sequences of flights against the reference; `show` prints the first broken flight
int As13Generated(bool show)
{
    Generator generator;
    int broken = 0;
    for (int sequence = 0; sequence < 400; ++sequence)
    {
        FlightStretch stretch;
        std::vector<As13Flight> flights;
        std::uint32_t seconds = 0;
        for (int i = 0; i < 12; ++i)
        {
            As13Flight flight;
            seconds += 1 + generator.Next() % 200;
            std::uint32_t const mapId = generator.Next() % 10 ? 0 : 1;
            flight.take = As13At(seconds, generator.Range(0.0f, 80.0f), generator.Range(0.0f, 30.0f), mapId);
            seconds += 2 + generator.Next() % 30;
            flight.end = As13At(seconds, generator.Range(0.0f, 120.0f), generator.Range(0.0f, 30.0f), mapId);
            flight.outcome = static_cast<FlightOutcome>(1 + generator.Next() % 4);
            flight.noGround = generator.Next() % 10 == 0;
            flight.rise = i && generator.Next() % 20 == 0;
            flights.push_back(As13Run(stretch, flight));
            std::size_t const k = flights.size() - 1;
            // The episode: the flights since the newest take outside every stretch; one raise at most in it
            bool raisedBefore = false;
            for (std::size_t j = k; j-- > 0 && As13InEffect(flights, j + 1);)
                raisedBefore = raisedBefore || flights[j].raised != DangerCause::None;
            bool const inEffect = As13InEffect(flights, k);
            DangerCause const expected = inEffect && !raisedBefore ? DangerCause::FledTwice : DangerCause::None;
            bool ok = flights[k].raised == expected && (k || flights[k].raised == DangerCause::None);
            ok = ok && (!As13Opens(flight) || (stretch.open && stretch.startMs == flight.end.nowMs &&
                                               stretch.x == flight.take.x && stretch.y == flight.take.y));
            // The read: the newest raise of this episode, at the bot's place at that flight's end, for 300 s
            StretchAt const probe = As13At(seconds + generator.Next() % 400, generator.Range(0.0f, 120.0f),
                                           generator.Range(0.0f, 30.0f), mapId);
            DangerCause kept = DangerCause::None;
            for (std::size_t j = k + 1; j-- > 0;)
            {
                if (flights[j].raised != DangerCause::None)
                {
                    kept =
                        As13Within(flights[j].end, flights[j].end.nowMs, probe) ? flights[j].raised : DangerCause::None;
                    break;
                }
                if (!As13InEffect(flights, j))
                    break;
            }
            ok = ok && DangerAt(stretch, probe) == kept;
            if (!ok)
            {
                if (show && !broken)
                    std::printf("  as13 sequence %d flight %zu: raised %s expected %s, read %s kept %s\n", sequence, k,
                                Word(flights[k].raised), Word(expected), Word(DangerAt(stretch, probe)), Word(kept));
                ++broken;
            }
        }
    }
    return broken;
}

void TestAs13Generated()
{
    Check(!As13Generated(true),
          "danger: 400 generated sequences of 12 flights: none on a first flight, one on a "
          "second within the stretch, none again while it lasts, kept for its place and time");
}

// PLAN AS13's two wrong rules: danger on the first flight, danger at every flight; each must fail
void TestAs13Mutants()
{
    flightMutant = FlightMutant::DangerFirstFlight;
    FlightStretch first;
    bool const firstFails =
        As13Run(first, As13Flight{As13At(0, 0.0f), As13At(10, 20.0f)}).raised != DangerCause::None &&
        As13Generated(false) > 0;
    flightMutant = FlightMutant::DangerEveryFlight;
    FlightStretch every;
    As13Run(every, As13Flight{As13At(0, 0.0f), As13At(10, 20.0f)});
    As13Run(every, As13Flight{As13At(20, 0.0f), As13At(30, 20.0f)});
    bool const everyFails =
        As13Run(every, As13Flight{As13At(40, 0.0f), As13At(50, 20.0f)}).raised != DangerCause::None &&
        As13Generated(false) > 0;
    flightMutant = FlightMutant::None;
    Check(firstFails, "mutant: danger on the first flight fails its cases");
    Check(everyFails, "mutant: danger at every flight fails its cases");
}

// AS15 (AS.30, AS.56 to AS.58): the recovery after a flight's end and a rise; its begin, its ends, the stretch's clock
RecoverStepOut As15Step(Recovery& recovery, std::uint32_t nowMs, bool inCombat, bool attacked = false,
                        bool full = false, bool dead = false, std::uint32_t netMs = RECOVER_NET_SECONDS * 1000)
{
    RecoverNow now;
    now.nowMs = nowMs;
    now.netMs = netMs;
    now.inCombat = inCombat;
    now.attacked = attacked;
    now.full = full;
    now.dead = dead;
    return RecoveryStep(recovery, now);
}

void TestAs15Begin()
{
    Recovery reset;
    RecoveryAtEnd(reset, FlightOutcome::Reset, true, 1000);
    Check(reset.on && !reset.due && reset.beginMs == 1000 && reset.from == RecoverFrom::Reset,
          "recovery: a reset begins it at the end");
    for (FlightOutcome const end : {FlightOutcome::Ground, FlightOutcome::Bound, FlightOutcome::Turned})
    {
        Recovery due;
        RecoveryAtEnd(due, end, end != FlightOutcome::Turned, 1000);
        Check(due.due && !due.on, "recovery: ground, bound and turned mark it due, not begun");
        RecoverStepOut const fighting = As15Step(due, 4000, true, true);
        Check(!fighting.begun && fighting.end == RecoverEnd::None && due.due,
              "recovery: a due recovery waits through the fight the end left running");
        RecoverStepOut const fell = As15Step(due, 9000, false);
        Check(fell.begun && due.on && due.beginMs == 9000, "recovery: it begins when the combat flag falls");
        Check(As15Step(due, 9000 + RECOVER_NET_SECONDS * 1000 - 1, false).end == RecoverEnd::None &&
                  As15Step(due, 9000 + RECOVER_NET_SECONDS * 1000, false).end == RecoverEnd::Net,
              "recovery: the net counts from the flag's fall, not from the end");
    }
    Recovery died;
    RecoveryAtEnd(died, FlightOutcome::Ground, true, 1000);
    RecoverStepOut const dead = As15Step(died, 2000, true, true, false, true);
    Check(!RecoveryLive(died) && dead.end == RecoverEnd::None && !dead.begun,
          "recovery: a due recovery dies with the bot without a row (the rise brings its own)");
    Recovery replaced;
    RecoveryAtEnd(replaced, FlightOutcome::Ground, true, 1000);
    RecoveryAtEnd(replaced, FlightOutcome::Reset, false, 5000);
    Check(replaced.on && replaced.beginMs == 5000 && replaced.from == RecoverFrom::Reset && !replaced.stretch,
          "recovery: a later flight's end replaces a due one");
    RecoveryAtEnd(replaced, FlightOutcome::Died, false, 6000);
    Check(!RecoveryLive(replaced), "recovery: a death at a flight's end leaves none");
    Recovery rise;
    RecoveryAtRise(rise, 7000);
    Check(rise.on && rise.beginMs == 7000 && rise.from == RecoverFrom::Rise && !rise.stretch,
          "recovery: a rise begins it at once");
    Recovery none;
    Check(As15Step(none, 1000, false, false, true).end == RecoverEnd::None && !RecoveryLive(none),
          "recovery: no recovery, no step");
}

void TestAs15Ends()
{
    // Rested is needs and errands' full (AS.57), health and a mana user's mana at 100 %
    Check(Upkeep::RestFull(100.0f, -1.0f) && Upkeep::RestFull(100.0f, 100.0f) && !Upkeep::RestFull(99.0f, 100.0f) &&
              !Upkeep::RestFull(100.0f, 99.0f) && !Upkeep::RestFull(80.0f, 80.0f),
          "recovery: rested is health and a mana user's mana full; 80 % is not");
    Check(!Upkeep::RestGoesOn(true, 100.0f, 100.0f, false, 45.0f, 40.0f) &&
              Upkeep::RestGoesOn(true, 100.0f, 99.0f, false, 45.0f, 40.0f),
          "recovery: NQ31's rest ends at the same full");
    Recovery rested;
    RecoveryAtRise(rested, 1000);
    Check(As15Step(rested, 2000, false, false, Upkeep::RestFull(99.0f, -1.0f)).end == RecoverEnd::None,
          "recovery: 99 % health rests on");
    RecoverStepOut const full = As15Step(rested, 31000, false, false, Upkeep::RestFull(100.0f, -1.0f));
    Check(full.end == RecoverEnd::Rested && full.seconds == 30 && !RecoveryLive(rested),
          "recovery: it ends rested, 30 s after its begin");
    Recovery already;
    RecoveryAtEnd(already, FlightOutcome::Reset, true, 1000);
    Check(As15Step(already, 1000, true, false, true).end == RecoverEnd::Rested,
          "recovery: a bot full at its begin ends it at once");
    Recovery net;
    RecoveryAtEnd(net, FlightOutcome::Reset, true, 0xFFFFF000u);
    Check(As15Step(net, 0xFFFFF000u + RECOVER_NET_SECONDS * 1000 - 1, false).end == RecoverEnd::None,
          "recovery: before the net it rests on (across the clock's wrap)");
    RecoverStepOut const atNet = As15Step(net, 0xFFFFF000u + RECOVER_NET_SECONDS * 1000, false);
    Check(atNet.end == RecoverEnd::Net && atNet.seconds == RECOVER_NET_SECONDS && atNet.stretch,
          "recovery: at the net it ends, counted from the begin");
    Recovery shortNet;
    RecoveryAtRise(shortNet, 1000);
    Check(As15Step(shortNet, 6000, false, false, false, false, 5000).end == RecoverEnd::Net,
          "recovery: a test's short net ends it as the net does");
    // A fight that begins: the flag rises after it was down; in a reset's gap a unit attacking the bot
    Recovery gap;
    RecoveryAtEnd(gap, FlightOutcome::Reset, true, 1000);
    Check(As15Step(gap, 1500, true).end == RecoverEnd::None,
          "recovery: the core's last reference after a reset is no fight");
    Check(As15Step(gap, 1800, true, true).end == RecoverEnd::Fight, "recovery: in the reset's gap an attack is one");
    Recovery flag;
    RecoveryAtEnd(flag, FlightOutcome::Reset, true, 1000);
    As15Step(flag, 1500, false);
    Check(As15Step(flag, 2000, true).end == RecoverEnd::Fight,
          "recovery: once the flag was down, its rise begins a fight that ends the recovery");
    Recovery dies;
    RecoveryAtRise(dies, 1000);
    RecoverStepOut const died = As15Step(dies, 11000, false, false, false, true);
    Check(died.end == RecoverEnd::Died && died.seconds == 10 && !RecoveryLive(dies), "recovery: death ends it");
}

void TestAs15Stretch()
{
    FlightStretch stretch;
    stretch.open = true;
    stretch.startMs = 1000;
    RecoverStepOut out;
    out.end = RecoverEnd::Rested;
    out.stretch = true;
    StretchAtRecoveryEnd(stretch, out, 50000);
    Check(stretch.startMs == 50000, "stretch: the flight's stretch counts from its recovery's end (AS.29, §19.4)");
    out.stretch = false;
    StretchAtRecoveryEnd(stretch, out, 90000);
    Check(stretch.startMs == 50000, "stretch: a recovery whose end opened none (turned, no ground) moves nothing");
    out.stretch = true;
    out.end = RecoverEnd::None;
    StretchAtRecoveryEnd(stretch, out, 90000);
    Check(stretch.startMs == 50000, "stretch: a recovery still running moves nothing");
    FlightStretch closed;
    out.end = RecoverEnd::Net;
    StretchAtRecoveryEnd(closed, out, 90000);
    Check(!closed.open && closed.startMs == 0, "stretch: a closed stretch (a rise since) stays closed");
}

// Generated sequences: every end (and a rise), a fight the end left running for some seconds, steps of 0.4 to 1 s
// with a full bot at times; a third of the resets keep the core's flag up without an attacker. Every recovery ends,
// and at the latest at the first step past the net from its begin; a net end only past it. Returns the broken ones
int As15Generated(bool show)
{
    std::uint32_t state = 20261214;
    auto next = [&state]()
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    };
    int broken = 0;
    for (int sequence = 0; sequence < 400; ++sequence)
    {
        Recovery recovery;
        std::uint32_t now = sequence % 7 == 0 ? 0xFFFF0000u + next() % 0x8000u : 1000 + next() % 100000;
        std::uint32_t const net = 5000 + next() % (RECOVER_NET_SECONDS * 1000);
        constexpr std::array<FlightOutcome, 4> ENDS{FlightOutcome::Reset, FlightOutcome::Ground, FlightOutcome::Bound,
                                                    FlightOutcome::Turned};
        if (next() % 5 == 0)
            RecoveryAtRise(recovery, now);
        else
            RecoveryAtEnd(recovery, ENDS[next() % ENDS.size()], next() % 2 == 0, now);
        bool const stuck = recovery.on && next() % 3 == 0;
        int const fightSteps = static_cast<int>(next() % 20);
        int const fullAt = next() % 4 == 0 ? static_cast<int>(next() % 200) : -1;
        std::uint32_t begin = recovery.on ? now : 0;
        bool ended = false;
        bool wrong = false;
        for (int step = 0; step < 600 && !ended; ++step)
        {
            now += 400 + next() % 600;
            bool const due = recovery.due;
            bool const inCombat = due ? step < fightSteps : stuck;
            RecoverStepOut const out = As15Step(recovery, now, inCombat, false, step == fullAt, false, net);
            if (out.begun)
                begin = now;
            if (out.end == RecoverEnd::None)
            {
                wrong = wrong || (!due && now - begin >= net);
                continue;
            }
            ended = true;
            wrong = wrong || (out.end == RecoverEnd::Net && now - begin < net) ||
                    (out.end == RecoverEnd::Rested && step != fullAt) || out.end == RecoverEnd::Fight ||
                    out.end == RecoverEnd::Died;
        }
        if (!ended || wrong)
        {
            if (show && !broken)
                std::printf("  as15 sequence %d: ended %d wrong %d (net %u ms, stuck %d)\n", sequence, ended, wrong,
                            net, stuck);
            ++broken;
        }
    }
    return broken;
}

void TestAs15Generated()
{
    Check(!As15Generated(true),
          "recovery: 400 generated sequences: every recovery ends, at the latest at the net from its begin");
}

// AS.58's wrong rule "waits without end": no net, or a net from a moment that may never come; each must fail
void TestAs15Mutants()
{
    flightMutant = FlightMutant::RecoverNoNet;
    bool const noNetFails = As15Generated(false) > 0;
    flightMutant = FlightMutant::RecoverNetFromFlag;
    bool const fromFlagFails = As15Generated(false) > 0;
    flightMutant = FlightMutant::None;
    Check(noNetFails, "mutant: a recovery without its net fails its cases");
    Check(fromFlagFails, "mutant: a net counted from the flag's fall fails its cases");
}

// AS15 (AS.30): the leave after a rise yields to the recovery until the layer reports it cannot hold the keep-outs
void TestAs15Leave()
{
    LeaveStepFacts facts;
    facts.ground = Ground::Passable;
    facts.recovering = true;
    facts.placeKnown = true;
    Check(LeaveStep(facts).act == LeaveAct::Yield, "leave: a recovering bot the layer holds yields");
    facts.cannotHold = true;
    Check(LeaveStep(facts).act == LeaveAct::Walk, "leave: blocked or no progress while it recovers: it walks off");
    facts.recovering = false;
    facts.cannotHold = false;
    Check(LeaveStep(facts).act == LeaveAct::Walk, "leave: past the recovery it walks off as built");
}

// AS13 (AS.37): an order's danger. wait_out and no_target at every such failure, in a careful stretch or not, one
// event per order keyed by its start stamp; a fled_twice raised while the order ran is its event; ids 1, 2, 3
void TestAs13OrderNamed()
{
    Check(static_cast<int>(DangerCause::NoTarget) == 1 && static_cast<int>(DangerCause::WaitOut) == 2 &&
              static_cast<int>(DangerCause::FledTwice) == 3 && static_cast<int>(DangerCause::WayBlocked) == 4,
          "order danger: the row ids are 1 no_target, 2 wait_out, 3 fled_twice, 4 way_blocked");
    // AS18c: the walk's way_blocked is raised at every walk that finds no way round, in a stretch or not, raised before
    // or not; once per order (RaiseForOrder)
    Check(RaisesDanger(false, DangerCause::None, DangerCause::WayBlocked) == DangerCause::WayBlocked &&
              RaisesDanger(true, DangerCause::FledTwice, DangerCause::WayBlocked) == DangerCause::WayBlocked,
          "order danger: way_blocked in a stretch or not, raised before or not");
    OrderDanger walk;
    OrderRaise const blocked = RaiseForOrder(walk, 7000, DangerCause::WayBlocked, false, DangerCause::None);
    OrderRaise const blockedAgain = RaiseForOrder(walk, 7000, DangerCause::WayBlocked, false, DangerCause::None);
    Check(blocked.cause == DangerCause::WayBlocked && blocked.due && blockedAgain.cause == DangerCause::WayBlocked &&
              !blockedAgain.due,
          "order danger: an order's blocked way raises way_blocked, rowed once");
    Check(RaisesDanger(false, DangerCause::None, DangerCause::WaitOut) == DangerCause::WaitOut &&
              RaisesDanger(false, DangerCause::FledTwice, DangerCause::NoTarget) == DangerCause::NoTarget &&
              RaisesDanger(true, DangerCause::FledTwice, DangerCause::WaitOut) == DangerCause::WaitOut &&
              RaisesDanger(false, DangerCause::None, DangerCause::FledTwice) == DangerCause::None &&
              RaisesDanger(true, DangerCause::FledTwice, DangerCause::FledTwice) == DangerCause::None &&
              RaisesDanger(true, DangerCause::None, DangerCause::FledTwice) == DangerCause::FledTwice,
          "order danger: the rule by cause: wait_out and no_target in a stretch or not, raised or not; fled_twice "
          "only in a stretch, once");
    OrderDanger kept;
    OrderRaise const waitOut = RaiseForOrder(kept, 5000, DangerCause::WaitOut, false, DangerCause::None);
    OrderRaise const again = RaiseForOrder(kept, 5000, DangerCause::NoTarget, false, DangerCause::None);
    Check(waitOut.cause == DangerCause::WaitOut && waitOut.due && again.cause == DangerCause::WaitOut && !again.due,
          "order danger: a wait that runs out outside any stretch raises wait_out, rowed; the same order asked again "
          "answers its one event, not rowed");
    OrderRaise const noTarget = RaiseForOrder(kept, 9000, DangerCause::NoTarget, true, DangerCause::None);
    Check(noTarget.cause == DangerCause::NoTarget && noTarget.due,
          "order danger: the next order's quiet with every candidate left raises no_target in a stretch, rowed");
    OrderRaise const fled = RaiseForOrder(kept, 12000, DangerCause::NoTarget, true, DangerCause::FledTwice);
    OrderRaise const fledAgain = RaiseForOrder(kept, 12000, DangerCause::WaitOut, false, DangerCause::None);
    Check(fled.cause == DangerCause::FledTwice && !fled.due && fledAgain.cause == DangerCause::FledTwice &&
              !fledAgain.due,
          "order danger: a fled_twice raised while the order ran is its event: no second row, the order ends on it");
    OrderDanger zero;
    OrderRaise const atZero = RaiseForOrder(zero, 0, DangerCause::WaitOut, false, DangerCause::None);
    Check(atZero.cause == DangerCause::WaitOut && atZero.due && zero.owner != GRIND_WAIT,
          "order danger: an order stamped 0 is an order too (HoldOwner)");
    // ASL1: the read that ends an order, at every step out of combat
    Check(DangerEndsOrder(DangerCause::FledTwice, 2000, 60000, false) &&
              DangerEndsOrder(DangerCause::WaitOut, 60000, 60000, false) &&
              !DangerEndsOrder(DangerCause::FledTwice, 60001, 60000, false) &&
              !DangerEndsOrder(DangerCause::None, 0, 60000, false) &&
              !DangerEndsOrder(DangerCause::FledTwice, 2000, 60000, true),
          "order danger: a danger raised while the order ran ends it out of combat (one raised at its start too); "
          "one raised before it, none, or a fight in progress does not");
    // A bot raised danger 10 s into its order on its walk to an object, then walks, waits and flees for minutes
    // without an engage (ASL1, the 2-pull of a quest pool): the first step out of combat after the raise ends it
    std::uint32_t const raiseAt = 10000;
    int endedAt = -1;
    for (int second = 0; second < 300 && endedAt < 0; ++second)
    {
        std::uint32_t const now = static_cast<std::uint32_t>(second) * 1000;
        bool const raised = now >= raiseAt;
        bool const inCombat = second % 7 < 3;  // the flights and pulls of the way
        if (DangerEndsOrder(raised ? DangerCause::FledTwice : DangerCause::None, raised ? now - raiseAt : 0, now,
                            inCombat))
            endedAt = second;
    }
    Check(endedAt == 10,
          "order danger: a raise on the walk ends the order at the first step out of combat after it, not at an "
          "engage that never comes");
    // AS33 (AS32 fault 3): a danger event ends at most one order. Two orders begun in one millisecond share a start
    // stamp: the first ends `danger` on its wait_out (spent), the second's own wait_out is a new event with its row
    OrderDanger same;
    FlightStretch calm;
    OrderRaise const firstOut = RaiseForOrder(same, 20000, DangerCause::WaitOut, false, DangerCause::None);
    SpendOrderDanger(same, calm);
    OrderRaise const secondOut = RaiseForOrder(same, 20000, DangerCause::WaitOut, false, DangerCause::None);
    OrderRaise const secondAgain = RaiseForOrder(same, 20000, DangerCause::NoTarget, false, DangerCause::None);
    Check(firstOut.due && secondOut.cause == DangerCause::WaitOut && secondOut.due &&
              secondAgain.cause == DangerCause::WaitOut && !secondAgain.due && !calm.dangerSpent,
          "order danger: an order ended on its event spends it; the next order under the same stamp raises its own, "
          "rowed, and answers that one after");
    // A fled_twice raised as one order ends and the next begins (the same millisecond): the order that ends on it
    // spends it, the next order does not end on it; other readers still see it (DangerAt)
    FlightStretch raisedStretch;
    As13Run(raisedStretch, As13Flight{As13At(100, 0.0f), As13At(110, 30.0f), FlightOutcome::Reset});
    As13Run(raisedStretch, As13Flight{As13At(120, 10.0f), As13At(130, 40.0f), FlightOutcome::Ground});
    StretchAt const atRaise = As13At(130, 40.0f);
    bool const endsFirst = DangerEndsOrder(OrderDangerAt(raisedStretch, atRaise), 0, 60000, false);
    OrderDanger previous;
    SpendOrderDanger(previous, raisedStretch);
    bool const endsNext = DangerEndsOrder(OrderDangerAt(raisedStretch, atRaise), 0, 0, false);
    OrderRaise const nextOut = RaiseForOrder(previous, 130000, DangerCause::WaitOut, false,
                                             raisedStretch.dangerSpent ? DangerCause::None : raisedStretch.danger);
    Check(raisedStretch.danger == DangerCause::FledTwice && endsFirst && !endsNext &&
              DangerAt(raisedStretch, atRaise) == DangerCause::FledTwice && nextOut.cause == DangerCause::WaitOut &&
              nextOut.due,
          "order danger: a fled_twice an order ended on ends no next order, begun in its millisecond or later; the "
          "next order's own wait_out is its event, rowed");
    // A later flight's new raise in a new stretch is a new event again
    As13Run(raisedStretch, As13Flight{As13At(400, 500.0f), As13At(410, 530.0f), FlightOutcome::Reset});
    As13Run(raisedStretch, As13Flight{As13At(420, 510.0f), As13At(430, 540.0f), FlightOutcome::Ground});
    Check(!raisedStretch.dangerSpent && OrderDangerAt(raisedStretch, As13At(430, 540.0f)) == DangerCause::FledTwice,
          "order danger: a new fled_twice is unspent: it ends the order it is raised in");
}

// Generated asks of orders (a run of asks per order, orders in turn) against the reference: per order, its first ask
// is its event (the fled_twice raised in it, not rowed, else the tried cause, rowed); later asks answer it, unrowed
int As13OrderGenerated(bool show)
{
    Generator generator;
    int broken = 0;
    for (int sequence = 0; sequence < 400; ++sequence)
    {
        OrderDanger kept;
        std::uint32_t order = generator.Next() % 3 ? 1000 + generator.Next() % 1000 : 0;
        bool first = true;
        DangerCause event = DangerCause::None;
        int rows = 0;
        int rowsExpected = 0;
        for (int i = 0; i < 20; ++i)
        {
            if (i && generator.Next() % 3 == 0)
            {
                order += 2 + generator.Next() % 100000;
                first = true;
            }
            DangerCause const tried = generator.Next() % 2 ? DangerCause::WaitOut : DangerCause::NoTarget;
            bool const inStretch = generator.Next() % 2 == 0;
            DangerCause const fledInOrder = generator.Next() % 5 == 0 ? DangerCause::FledTwice : DangerCause::None;
            OrderRaise const raise = RaiseForOrder(kept, order, tried, inStretch, fledInOrder);
            bool dueExpected = false;
            if (first)
            {
                event = fledInOrder != DangerCause::None ? fledInOrder : tried;
                dueExpected = fledInOrder == DangerCause::None;
                rowsExpected += dueExpected;
                first = false;
            }
            rows += raise.due;
            if (raise.cause != event || raise.due != dueExpected)
            {
                if (show && !broken)
                    std::printf("  as13 order sequence %d ask %d: event %s due %d, expected %s due %d\n", sequence, i,
                                Word(raise.cause), raise.due, Word(event), dueExpected);
                ++broken;
            }
        }
        if (rows != rowsExpected)
            ++broken;
    }
    return broken;
}

void TestAs13OrderGenerated()
{
    Check(!As13OrderGenerated(true),
          "order danger: 400 generated sequences of 20 asks: every order's failure raises its event, in a stretch "
          "or not, one per order, rowed unless a flight's danger was already raised in it");
}

// AS.37's wrong rules of an order's danger: only in a stretch, rowed at every ask; each must fail
void TestAs13OrderMutants()
{
    flightMutant = FlightMutant::DangerStretchOnly;
    OrderDanger outside;
    bool const stretchOnlyFails =
        RaiseForOrder(outside, 5000, DangerCause::WaitOut, false, DangerCause::None).cause != DangerCause::WaitOut &&
        As13OrderGenerated(false) > 0;
    flightMutant = FlightMutant::DangerTwicePerOrder;
    OrderDanger twice;
    RaiseForOrder(twice, 5000, DangerCause::NoTarget, false, DangerCause::None);
    bool const twiceFails = RaiseForOrder(twice, 5000, DangerCause::NoTarget, false, DangerCause::None).due &&
                            As13OrderGenerated(false) > 0;
    flightMutant = FlightMutant::None;
    Check(stretchOnlyFails, "mutant: an order's danger only inside a stretch fails its cases");
    Check(twiceFails, "mutant: an order's danger rowed at every ask fails its cases");
}

// AS29b (AS.46), awareness-7 AZ12: the turn. `count` creatures of the bot's level that fight it, as the leave reads
// them
FightInput TurnFight(int count, double worth, float health = 100.0f)
{
    FightInput fight;
    fight.healthPct = health;
    fight.worth = worth;
    fight.playerClass = 1;
    fight.level = 20;
    for (int i = 0; i < count; ++i)
    {
        FightUnit& unit = fight.units[fight.count++];
        unit.guid = 101 + i;
        unit.x = 3.0f + static_cast<float>(i);
        unit.reachYards = 5.0f;
        unit.pace = 8.0f;
    }
    return fight;
}

// The turn as the game side asks it: the fight read while the flight runs, every unit a chaser, `taken` before it
TurnAnswer TurnOf(FightInput fight, FightInput const& taken)
{
    fight.fled = true;
    return JudgeTurn(fight, StandOf(taken, JudgeFight(taken)), fight.count, false);
}

bool Turns(FightInput const& fight) { return TurnOf(fight, fight).turns; }

// awareness-supervised AV6a: a run past (its INTERFACE.md §4). The wrong rules are switched on in TestAv6aMutants; the
// walk of its rows by the layer is walk-choice-selftest's C9
FlightChaser PassedAt(float yards, double costPerSecond, float pace = 8.0f)
{
    FlightChaser creature = FlightChaserAt(7, yards, 0.0f, 11, 0, costPerSecond);
    creature.homeX = yards;
    creature.pace = pace;
    return creature;
}

bool PassReserveCase()
{
    // 13 yd to run at 8 yd/s, 1 s; the timer 11 s: 10 s at 5 % each
    FlightTools const none;
    auto const end = [&none](double health, double cost)
    { return ForecastPass(PassedAt(20.0f, cost), 13.0f, FlightSelfOf(health), none, 5000); };
    FlightForecast const half = end(1.0, 0.05);
    return std::abs(half.healthEnd - 0.5) < 1e-6 && half.pulled == 1 && PassBegins(half, false) &&
           PassBegins(half, true) && PassBegins(end(0.84, 0.05), false) && !PassBegins(end(0.84, 0.05), true) &&
           end(0.8, 0.05).lives && !PassBegins(end(0.8, 0.05), false) && !end(0.4, 0.05).lives &&
           !PassBegins(end(0.4, 0.05), false);
}

bool PassEndCase()
{
    StretchAt const take{100000, 0, 0.0f, 0.0f};
    StretchAt const over{112000, 0, 80.0f, 0.0f};
    auto const seen = [&](FlightOutcome outcome, bool passing)
    { return FlightSeen{take, over, outcome, false, passing}; };
    FlightStretch fresh;
    bool ok = AfterFlight(fresh, seen(FlightOutcome::Reset, true)) == DangerCause::None && !fresh.open;
    // After a lost flight: its stretch stays, and nothing is raised in it
    FlightStretch lost;
    AfterFlight(lost, FlightSeen{{50000, 0, 0.0f, 0.0f}, {60000, 0, 0.0f, 0.0f}, FlightOutcome::Reset, false});
    ok = ok && lost.open && AfterFlight(lost, seen(FlightOutcome::Reset, true)) == DangerCause::None &&
         lost.startMs == 60000 && lost.danger == DangerCause::None;
    // One that ends badly, and a lost one, count as built
    FlightStretch bad = lost;
    ok = ok && AfterFlight(bad, seen(FlightOutcome::Ground, true)) == DangerCause::FledTwice && bad.startMs == 112000;
    FlightStretch twice = lost;
    return ok && AfterFlight(twice, seen(FlightOutcome::Reset, false)) == DangerCause::FledTwice;
}

void TestAv6aNamed()
{
    Check(PassReserveCase(), "run past: begins when the forecast leaves a third of the health, half when careful (P2)");
    Check(PassEndCase(),
          "run past: a reset opens no stretch, raises nothing and leaves an open one; other ends as built");
    FlightTools const none;
    FlightSelf const well = FlightSelfOf(1.0);
    FlightChaser caster = PassedAt(20.0f, 0.05);
    caster.casts = true;
    Check(std::abs(ForecastPass(caster, 13.0f, well, none, 5000).healthEnd - 0.45) < 1e-6 &&
              ForecastPass(PassedAt(20.0f, 0.05, 0.0f), 13.0f, well, none, 5000).healthEnd == 1.0,
          "run past: a caster costs from the notice, a creature that cannot move nothing");
    // 30 yd from its home at 2 yd/s take 15 s, on a mount the timer alone counts
    Check(ForecastPass(PassedAt(20.0f, 0.05), 13.0f, FlightSelfOf(1.0, 2.0f), none, 5000).healthEnd <
              ForecastPass(PassedAt(20.0f, 0.05), 13.0f, FlightSelfOf(1.0, 14.0f), none, 5000).healthEnd - 0.1,
          "run past: priced at the speed the bot moves with");

    // The trail: a point each 12 yd round a corner, eight at most, the route's end when it comes first
    std::array<Spot, 3> const route{Spot{0.0f, 0.0f}, Spot{30.0f, 0.0f}, Spot{30.0f, 100.0f}};
    Trail const trail = TrailAhead(3, std::span<Spot const>(route), 5000);
    auto const is = [](TrailPoint const& point, float x, float y)
    { return std::hypot(point.x - x, point.y - y) < 0.01f && point.ms == 5000; };
    Check(trail.count == 8 && is(TrailBack(trail, 0), 12.0f, 0.0f) && is(TrailBack(trail, 1), 24.0f, 0.0f) &&
              is(TrailBack(trail, 2), 30.0f, 6.0f) && is(TrailBack(trail, 7), 30.0f, 66.0f),
          "run past: the trail names the way ahead each 12 yd");
    std::array<Spot, 2> const near{Spot{0.0f, 0.0f}, Spot{0.0f, 30.0f}};
    Trail const brief = TrailAhead(3, std::span<Spot const>(near), 5000);
    Check(brief.count == 3 && is(TrailBack(brief, 2), 0.0f, 30.0f) &&
              TrailAhead(3, std::span<Spot const>(near.data(), 1), 5000).count == 0,
          "run past: the trail ends at the route's end");
    auto const step = [&trail](std::uint8_t from, float x, float y)
    { return int{PassTrailStep(trail, from, 0.0f, 0.0f, x, y)}; };
    Check(step(0, 0.0f, 0.0f) == 0 && step(0, 11.0f, 8.0f) == 0 && step(0, 13.0f, 9.0f) == 1 &&
              step(1, 5.0f, 0.0f) == 1 && step(0, 38.0f, 20.0f) == 4 && step(4, 30.0f, 65.0f) == 7 &&
              step(4, 33.0f, 70.0f) == 8,
          "run past: a point is passed by the place along the way, however far aside, and never again ahead");

    // Its rows: one place behind the bot, the reach, the next point; after the last the homes
    FlightChasers chasers =
        FlightChasersOf({FlightChaserAt(1, 5.0f, 0.0f, 11, 0, 0.01), FlightChaserAt(2, 9.0f, 0.0f, 11, 0, 0.01)});
    chasers.units[0].homeX = chasers.units[1].homeX = 20.0f;
    FlightEntries out;
    Spot const bot{12.0f, 5.0f};
    FlightEntriesOf(out, chasers, trail, 1, 3, 5000, 0, &bot);
    Spot const away{bot.x - out.entries[0].x, bot.y - out.entries[0].y};
    Check(out.count == 4 && FlightRanksHold(out) && out.entries[0].kind == FlightKind::AwayFrom &&
              std::abs(std::hypot(away.x, away.y) - PASS_BEHIND_YARDS) < 0.01f &&
              std::abs(away.x * -5.0f - away.y * 12.0f) < 0.05f && away.x > 0.0f && out.entries[3].x == 24.0f,
          "run past: flees from one place 30 yd behind, opposite the next point, not from the homes");
    FlightEntriesOf(out, chasers, trail, 8, 3, 5000, 0, &bot);
    Check(out.count == 4 && out.entries[0].x == 20.0f && out.entries[1].kind == FlightKind::AwayFrom,
          "run past: an ordinary flight after the last point");

    // P3, P4: one flight for one notice; the turn fights the creature that follows when it can be taken
    FlightNow turns;
    turns.fighting = 1;
    turns.boundMs = 30000;
    turns.turns = Turns(TurnFight(1, 2.0));
    Check(FlightNext(turns) == FlightOutcome::Turned && !Turns(TurnFight(2, 2.0)) &&
              !MayTakeFlight(FlightOutcome::Turned, 9.0f, false, false),
          "run past: once past it fights the creature it can take, not two, and flees no second time there");
}

void TestAv6aMutants()
{
    flightMutant = FlightMutant::PassLivesOnly;
    Check(!PassReserveCase(), "mutant: a run past that asks only whether the bot lives fails its case");
    flightMutant = FlightMutant::PassOpensStretch;
    Check(!PassEndCase(), "mutant: a run past counted as a lost flight fails its case");
    flightMutant = FlightMutant::None;
}

void TestAs29bNamed()
{
    FightInput const pair = TurnFight(2, 1.6);
    FightInput const one = TurnFight(1, 1.6);
    TurnAnswer const oneLeft = TurnOf(one, pair);
    Check(JudgeFight(pair).verdict == FightVerdict::Leave && !Turns(pair) && oneLeft.turns &&
              oneLeft.why == TurnWhy::Fewer,
          "turn: two of its level are left and not turned on; with one gone the flight turns, `fewer`");
    Check(Turns(TurnFight(1, 2.0)) && !Turns(TurnFight(2, 2.0)) && !Turns(TurnFight(1, 2.0, 50.0f)),
          "turn: one of its level at full health, neither two nor one at 50 %");
    FightMember mate;
    mate.inGroup = true;
    mate.worthHundredths = 200;
    mate.healthPct = 100.0f;
    mate.fights = true;
    FightInput hurt = pair;
    hurt.units[1].healthPct = 10.0f;
    FightInput const low = TurnFight(1, 2.0, 28.0f);
    TurnAnswer const mated = TurnOf(WithMember(pair, mate), pair);
    TurnAnswer const cheaper = TurnOf(hurt, pair);
    TurnAnswer const healed = TurnOf(TurnFight(1, 2.0), low);
    Check(mated.turns && mated.why == TurnWhy::Mate && cheaper.turns && cheaper.why == TurnWhy::Cheaper &&
              JudgeFight(low).stayEnd <= LEAVE_MARGIN && healed.turns && healed.why == TurnWhy::Healed &&
              TurnOf(one, one).why == TurnWhy::Flight && AllWordsDistinct<TurnWhy>(),
          "turn: a mate beside the bot, a chaser nearly dead and a heal turn it, each by its word");
    // Two on the bot's side of the fight, one of them held by a weak mate: the leave counts both, so the turn does
    mate.worthHundredths = 50;
    FightInput const heldByMate = WithMember(pair, mate);
    FightInput chaserAlone = heldByMate;
    chaserAlone.count = 1;
    FightInput fled = heldByMate;
    fled.fled = true;
    Check(JudgeFight(heldByMate).verdict == FightVerdict::Leave && Turns(chaserAlone) &&
              !JudgeTurn(fled, FightStand{}, 1, false).turns,
          "turn: a unit a mate holds counts, as it does for the leave");
    FightInput player = TurnFight(1, 2.0);
    player.player = true;
    FightInput helped = TurnFight(1, 2.0);
    helped.helped = true;
    FightInput instanced = TurnFight(1, 2.0);
    instanced.instanced = true;
    FightInput const good = TurnFight(1, 2.0);
    Check(JudgeTurn(good, FightStand{}, 1, false).turns && !JudgeTurn(good, FightStand{}, 1, true).turns &&
              !JudgeTurn(good, FightStand{}, 2, false).turns && !JudgeTurn(good, FightStand{}, 0, false).turns &&
              !Turns(player) && !Turns(helped) && !Turns(instanced),
          "turn: none for the engine rule's leave, while the fight misses a chaser, without a chaser, or where the "
          "leave does not judge");
    // When it is asked; the take's guard
    Check(TurnAsked(true, 5000, 5001) && !TurnAsked(false, 5000, 5000 + FLIGHT_TURN_ASK_MS - 1) &&
              TurnAsked(false, 5000, 5000 + FLIGHT_TURN_ASK_MS) && FLIGHT_TURN_ASK_MS == 1000,
          "turn: asked on a change of the chasers, else once a second");
    // The end: turned before ground that leaves no step, after a death and the quiet second
    FlightNow on{false, 1, false, 1000, 30000, 2000, 2000};
    FlightNow turns = on;
    turns.turns = true;
    FlightNow groundTurns = turns;
    groundTurns.noGround = true;
    FlightNow boundTurns = turns;
    boundTurns.nowMs = 31000;
    FlightNow deadTurns = turns;
    deadTurns.dead = true;
    FlightNow quietTurns = turns;
    quietTurns.fighting = 0;
    FlightNow resetTurns = quietTurns;
    resetTurns.foughtMs = resetTurns.nowMs - FLIGHT_QUIET_MS;
    Check(FlightNext(turns) == FlightOutcome::Turned && FlightNext(groundTurns) == FlightOutcome::Turned &&
              FlightNext(boundTurns) == FlightOutcome::Turned && FlightNext(deadTurns) == FlightOutcome::Died &&
              FlightNext(quietTurns) == FlightOutcome::On && FlightNext(resetTurns) == FlightOutcome::Reset &&
              !std::strcmp(Word(FlightOutcome::Turned), "turned") && AllWordsDistinct<FlightOutcome>(),
          "turn: the end turned when the rule turns and a creature fights the bot; a death and a reset come first");
    // A turned flight opens no careful stretch, and its take's danger stays as built
    FlightStretch stretch;
    FlightSeen seen;
    seen.take = StretchAt{1000, 0, 0.0f, 0.0f};
    seen.end = StretchAt{9000, 0, 30.0f, 0.0f};
    seen.outcome = FlightOutcome::Turned;
    Check(AfterFlight(stretch, seen) == DangerCause::None && !stretch.open,
          "turn: a turned flight opens no careful stretch and raises no danger of its own");
}

// AZ12: a fight anywhere in the leave's input: units that act or not, a pet, members who fight, stand by or neither,
// a cooldown, gear, and now and then a scope the leave does not judge
FightInput TurnDraw(Generator& generator, std::uint64_t& guid)
{
    FightInput fight = WithActing(RandomFightInput(generator, guid, 1), generator);
    fight.gear = generator.Next() % 3 == 0 ? generator.Range(0.7f, 1.3f) : 1.0;
    if (generator.Next() % 4 == 0)
    {
        fight.petShare = generator.Range(0.1f, 0.5f);
        fight.petPct = generator.Range(0.0f, 100.0f);
    }
    if (generator.Next() % 4 == 0)
        fight = WithCooldown(fight, COUNTED_COOLDOWN);
    if (generator.Next() % 2 == 0)
        for (std::uint32_t i = 1 + generator.Next() % 4; i > 0; --i)
            fight = WithMember(fight, RandomMember(generator));
    fight.player = generator.Next() % 24 == 0;
    fight.helped = generator.Next() % 24 == 0;
    fight.instanced = generator.Next() % 24 == 0;
    return fight;
}

using TurnRule = bool (*)(FightInput const&);

// A wrong rule: the turn judged on the chasers alone, a unit a mate holds (here each second one) left out
bool TurnsOnChasers(FightInput const& fight)
{
    FightInput chasers = fight;
    chasers.count = 0;
    for (std::uint8_t i = 0; i < fight.count; i += 2)
        chasers.units[chasers.count++] = fight.units[i];
    return Turns(chasers);
}

struct TurnTally
{
    int leaves = 0;
    int turns = 0;
    int both = 0;    // the leave leaves the fight and the turn turns on it
    int wrong = 0;   // a turn where staying does not keep the reserve, or none where it does
    int wobble = 0;  // a left fight the turn takes at 5 points more health
};

TurnTally TallyTurns(TurnRule rule)
{
    Generator generator;
    generator.state = SEED ^ 0xAC12;
    std::uint64_t guid = 1000;
    TurnTally tally;
    for (int i = 0; i < 20000; ++i)
    {
        FightInput const fight = TurnDraw(generator, guid);
        FightAnswer const leave = JudgeFight(fight);
        bool const leaves = leave.verdict == FightVerdict::Leave;
        bool const turned = rule(fight);
        tally.leaves += leaves ? 1 : 0;
        tally.turns += turned ? 1 : 0;
        tally.both += leaves && turned ? 1 : 0;
        tally.wrong += turned != (leave.scope == FightScope::Judged && leave.stayEnd > RESERVE) ? 1 : 0;
        FightInput healthier = fight;
        healthier.healthPct = std::min(100.0f, fight.healthPct + 5.0f);
        tally.wobble += leaves && rule(healthier) ? 1 : 0;
    }
    return tally;
}

// AZ12 (R2): 25 of the 570 flights of two world runs (lab30, 2026-12-27 and -29) that turned under 3 s after the take,
// drawn by a hash of bot and time: from the leave's row the units' price, the bot's worth, its share of its side and
// what staying kept, with the units; from the old turn's row the price of what fought it, the units and `ours`, the bot
// at its health less the reserve plus every member's strength
struct TurnedPair
{
    double theirs;
    double worth;
    double share;
    double stay;
    int units;
    double weight;
    int unitsThen;
    double ours;
};

std::array<TurnedPair, 25> const TURNED_PAIRS{{
    {2.45, 3.71, 1.00, 0.03, 1, 2.40, 1, 3.03},  {3.57, 3.13, 0.64, 0.04, 4, 3.57, 4, 3.75},
    {2.40, 2.71, 1.00, -0.05, 2, 2.40, 2, 4.88}, {2.42, 3.06, 1.00, 0.02, 3, 2.99, 3, 5.31},
    {1.65, 1.95, 1.00, -0.19, 2, 2.33, 2, 2.63}, {2.41, 2.92, 1.00, 0.00, 2, 2.41, 2, 3.86},
    {1.65, 2.28, 1.00, 0.05, 2, 1.61, 2, 3.72},  {1.91, 2.76, 1.00, -0.05, 1, 1.81, 1, 1.83},
    {2.77, 2.57, 1.00, -0.30, 2, 1.58, 2, 1.88}, {2.17, 2.14, 0.64, -0.08, 3, 3.06, 3, 3.50},
    {2.04, 1.62, 1.00, -0.63, 3, 2.04, 3, 4.87}, {2.45, 1.77, 1.00, -0.97, 3, 3.32, 4, 3.39},
    {2.21, 2.31, 0.42, 0.03, 2, 2.21, 2, 2.66},  {2.75, 2.31, 1.00, -0.42, 2, 1.44, 2, 1.88},
    {1.46, 2.62, 1.00, 0.03, 1, 1.40, 1, 1.51},  {1.77, 2.19, 1.00, -0.03, 2, 1.74, 2, 1.74},
    {0.67, 1.53, 1.00, 0.02, 2, 0.65, 2, 4.00},  {2.29, 3.32, 1.00, 0.01, 3, 0.80, 3, 1.30},
    {3.01, 2.12, 0.54, -0.14, 3, 3.01, 3, 5.29}, {1.46, 1.98, 1.00, 0.03, 2, 1.30, 2, 1.56},
    {2.12, 2.46, 1.00, -0.28, 1, 2.12, 1, 4.53}, {1.66, 1.29, 1.00, -0.66, 2, 1.66, 2, 2.87},
    {0.67, 2.36, 1.00, 0.03, 1, 0.65, 1, 1.17},  {1.49, 1.97, 1.00, 0.03, 3, 1.46, 3, 1.61},
    {1.43, 2.45, 1.00, 0.04, 1, 1.40, 1, 1.48},
}};

// A fight of `units` equal creatures at this price, the bot at this health with `others` beside it (strength squared)
FightInput PairFight(TurnedPair const& pair, double price, int units, double health, double others)
{
    FightInput fight = TurnFight(units, std::clamp(pair.worth, WORTH_FLOOR, WORTH_TOP));
    fight.gear = pair.worth / fight.worth;
    fight.healthPct = static_cast<float>(100.0 * std::clamp(health, 0.0, 1.0));
    for (std::uint8_t i = 0; i < fight.count; ++i)
        fight.units[i].healthRaise = static_cast<float>(price * price / (units * (units + 1) / 2.0));
    if (others <= 0.0)
        return fight;
    FightMember member;
    member.inGroup = true;
    member.worthHundredths = static_cast<std::uint32_t>(std::lround(std::sqrt(others) * 100.0));
    member.healthPct = 100.0f;
    member.standsBy = true;
    return WithMember(fight, member);
}

void TestAz12Replay()
{
    int unlike = 0;    // the row's `stay` not reproduced
    int same = 0;      // turns on the leave's own facts
    int unnamed = 0;   // turns no change names
    int asHealth = 0;  // turns with a higher `ours` read as the bot's health, and as a member's strength
    int asMember = 0;
    for (TurnedPair const& pair : TURNED_PAIRS)
    {
        double const cost = pair.theirs / pair.worth;
        double const health = std::min(1.0, pair.stay + cost * cost * pair.share);
        double const others = pair.worth * pair.worth * health * (1.0 / pair.share - 1.0);
        FightInput const left = PairFight(pair, pair.theirs, pair.units, health, others);
        FightAnswer const leave = JudgeFight(left);
        unlike += std::abs(leave.stayEnd - pair.stay) > 0.03 ? 1 : 0;
        same += Turns(left) ? 1 : 0;
        auto const turnAt = [&](double healthNow, double othersNow)
        {
            TurnAnswer const turn = TurnOf(PairFight(pair, pair.weight, pair.unitsThen, healthNow, othersNow), left);
            unnamed += turn.turns && turn.why == TurnWhy::Flight ? 1 : 0;
            return turn.turns ? 1 : 0;
        };
        // `ours` with nobody beside the bot is its health; above full health, or with members at the leave, it is not
        double const ownKept = pair.ours / pair.worth;
        double const healthNow = ownKept * ownKept + RESERVE;
        bool const readable = pair.share == 1.0 && healthNow <= 1.02;
        asHealth += turnAt(readable ? healthNow : health, others);
        double const extra = pair.ours - pair.worth * std::sqrt(std::max(0.0, health - RESERVE));
        asMember += turnAt(health, pair.share == 1.0 && extra > 0.05 ? extra * extra : others);
    }
    std::printf(
        "AZ12 replay: 25 flights turned under 3 s: %d turn on the leave's facts; on the turn's %d (more `ours` "
        "read as health) or %d (as a member), %d of them unnamed\n",
        same, asHealth, asMember, unnamed);
    Check(!unlike, "turn replay: each pair's leave reproduced from its row");
    Check(!same && !unnamed, "turn replay: none of the 25 turns on the leave's own facts, nor without a named change");
}

void TestAs29bGenerated()
{
    TurnTally const tally = TallyTurns(&Turns);
    std::printf("AZ12 turn: 20000 fights: %d leaves, %d turns, %d both, %d wrong, %d at 5 points more health\n",
                tally.leaves, tally.turns, tally.both, tally.wrong, tally.wobble);
    Check(!tally.both && tally.leaves > 500 && tally.turns > 500,
          "turn: over 20000 random fights no state gives leave and turn, both reached");
    Check(!tally.wrong, "turn: generated, it turns exactly where the leave's own judgement keeps the reserve");
    Check(!tally.wobble, "turn: generated, a left fight is not turned on at 5 points more health");
    // Where no flight may be taken the fight answers stay at every edge (units join, health falls); elsewhere the same
    // inputs do leave
    Generator fights;
    fights.state = SEED ^ 0x29C;
    int leftFled = 0;
    int leftFresh = 0;
    for (int i = 0; i < 1000; ++i)
    {
        FightInput fight;
        fight.why = static_cast<FightWhy>(fights.Next() % 3);
        fight.healthPct = fights.Range(1.0f, 100.0f);
        fight.worth = fights.Range(static_cast<float>(WORTH_FLOOR), static_cast<float>(WORTH_TOP));
        fight.playerClass = static_cast<std::uint8_t>(1 + fights.Next() % 11);
        fight.level = static_cast<std::uint8_t>(10 + fights.Next() % 70);
        fight.count = static_cast<std::uint8_t>(1 + fights.Next() % 5);
        for (std::uint8_t u = 0; u < fight.count; ++u)
        {
            FightUnit& unit = fight.units[u];
            unit.guid = 100 + u;
            unit.levelDiff = static_cast<std::int16_t>(static_cast<int>(fights.Next() % 7) - 3);
            unit.healthPct = fights.Range(10.0f, 100.0f);
            unit.x = fights.Range(-10.0f, 10.0f);
            unit.y = fights.Range(-10.0f, 10.0f);
            unit.homeX = unit.x + fights.Range(-30.0f, 30.0f);
            unit.homeY = unit.y + fights.Range(-30.0f, 30.0f);
            unit.reachYards = 5.0f;
            unit.pace = fights.Range(6.0f, 9.0f);
        }
        FightInput fled = fight;
        fled.fled = true;
        leftFled += JudgeFight(fled).verdict == FightVerdict::Leave ? 1 : 0;
        leftFresh += JudgeFight(fight).verdict == FightVerdict::Leave ? 1 : 0;
    }
    Check(!leftFled && leftFresh > 50,
          "turn: 1000 generated fights closed for a flight answer stay (the same open leave in many)");
    // Every flight still ends: a step that turns ends it at once, and none goes past its bound and the quiet second
    Generator steps;
    steps.state = SEED ^ 0x29D;
    int unended = 0;
    int wrongWord = 0;
    int turned = 0;
    for (int i = 0; i < 400; ++i)
    {
        FlightNow now;
        now.takeMs = steps.Next();
        now.boundMs = 5000 + steps.Next() % 60000;
        now.foughtMs = now.takeMs;
        std::uint8_t fighting = static_cast<std::uint8_t>(1 + steps.Next() % 3);
        bool ended = false;
        for (std::uint32_t t = 0; t <= now.boundMs + FLIGHT_QUIET_MS + 250; t += 250)
        {
            if (steps.Next() % 6 == 0)
                fighting = static_cast<std::uint8_t>(steps.Next() % 4);
            now.nowMs = now.takeMs + t;
            now.fighting = fighting;
            now.noGround = steps.Next() % 10 == 0;
            now.dead = steps.Next() % 400 == 0;
            now.turns = steps.Next() % 30 == 0;
            if (now.fighting)
                now.foughtMs = now.nowMs;
            FlightOutcome const outcome = FlightNext(now);
            bool const turnsNow = now.turns && now.fighting && !now.dead;
            if ((outcome == FlightOutcome::Turned) != turnsNow)
                ++wrongWord;
            if (outcome != FlightOutcome::On)
            {
                turned += outcome == FlightOutcome::Turned ? 1 : 0;
                ended = true;
                break;
            }
        }
        unended += ended ? 0 : 1;
    }
    Check(!unended && !wrongWord && turned > 50,
          "turn: 400 generated flights with turns at random all end by their bound and the quiet second; turned "
          "exactly at a step whose rule turns while a creature fights the bot");
}

// PLAN AZ12: the wrong rules of the turn
void TestAs29bMutants()
{
    flightMutant = FlightMutant::TurnMembersWhole;
    TurnTally const whole = TallyTurns(&Turns);
    flightMutant = FlightMutant::TurnNoMargin;
    TurnTally const bare = TallyTurns(&Turns);
    flightMutant = FlightMutant::None;
    TurnTally const chasers = TallyTurns(&TurnsOnChasers);
    std::printf(
        "AZ12 mutants: members whole %d, chasers alone %d fights left and turned on; no margin %d at 5 points\n",
        whole.both, chasers.both, bare.wobble);
    Check(whole.both > 0, "mutant: members that stand by counted whole give leave and turn");
    Check(chasers.both > 0, "mutant: the turn judged on the chasers alone gives leave and turn");
    Check(bare.wobble > 0 && bare.wrong > 0, "mutant: a turn without the margin takes a left fight again at once");
}

// PLAN AX2: which end of a flight forbids the fight another
bool FlightClosedCase()
{
    bool ok = !FlightClosed(FlightOutcome::On, 0.0f) && FlightClosed(FlightOutcome::Bound, 9.0f) &&
              FlightClosed(FlightOutcome::Bound, 10.0f) && FlightClosed(FlightOutcome::Bound, 1000.0f);
    for (FlightOutcome const end : {FlightOutcome::Ground, FlightOutcome::Reset, FlightOutcome::Turned})
        ok = ok && FlightClosed(end, 9.0f) && !FlightClosed(end, 10.0f);
    return ok;
}

struct DrivenFights
{
    int takes = 0;
    int again = 0;        // fights with two takes or more
    int near = 0;         // two takes of one fight under 10 yd apart
    int afterBound = 0;   // a take of the judgement's leave after `bound`
    int engineAfter = 0;  // one of the engine rule's leave after it
    int unanswered = 0;   // a leave answered where the take's guard refuses it
    int runs = 0;         // moments a take was refused or not asked
};

// 1,000 fights as Flight.cpp drives them: the bot walks between two spots and beside them, a flight carries it on and
// ends at random; the judgement's leave (lost at every moment) and the engine rule's ask at random
DrivenFights DriveFlights()
{
    Generator generator;
    generator.state = SEED ^ 0xA2;
    std::uint64_t guid = 1000;
    FightInput lost = RandomFightInput(generator, guid, 1);
    while (lost.fled || JudgeFight(lost).verdict != FightVerdict::Leave)
        lost = RandomFightInput(generator, guid, 1);
    DrivenFights seen;
    for (int i = 0; i < 1000; ++i)
    {
        std::vector<TakePlace> takes;
        FlightOutcome kept = FlightOutcome::On;
        bool bound = false;
        TakePlace at{1, generator.Range(-5.0f, 5.0f), generator.Range(-5.0f, 5.0f)};
        for (int moment = 0; moment < 40; ++moment)
        {
            // Back to its partner at the first spot, or a few yards on
            bool const back = generator.Next() % 4 == 0;
            at.x = (back ? 0.0f : at.x) + generator.Range(-4.0f, 4.0f);
            at.y = (back ? 0.0f : at.y) + generator.Range(-4.0f, 4.0f);
            float const yards = YardsFromTakes(takes, at);
            bool const engine = generator.Next() % 5 == 0;
            FightInput fight = lost;
            fight.fled = FlightClosed(kept, yards);
            bool const leaves = JudgeFight(fight).verdict == FightVerdict::Leave;
            bool const may = MayTakeFlight(kept, yards, engine, false);
            seen.unanswered += !engine && leaves != may;
            if (!may || (!engine && !leaves))
            {
                ++seen.runs;
                continue;
            }
            for (TakePlace const& take : takes)
                seen.near += std::hypot(at.x - take.x, at.y - take.y) < 10.0f;
            seen.afterBound += bound && !engine;
            seen.engineAfter += bound && engine;
            takes.push_back(at);
            at.x += generator.Range(-20.0f, 20.0f);
            at.y += generator.Range(-20.0f, 20.0f);
            constexpr std::array<FlightOutcome, 4> ENDS{FlightOutcome::Ground, FlightOutcome::Reset,
                                                        FlightOutcome::Turned, FlightOutcome::Bound};
            FlightOutcome const end = ENDS[generator.Next() % 8 == 0 ? 3 : generator.Next() % 3];
            bound = bound || end == FlightOutcome::Bound;
            kept = KeptEnd(kept, end);
        }
        seen.takes += static_cast<int>(takes.size());
        seen.again += takes.size() > 1;
    }
    return seen;
}

void TestFlightClosed()
{
    Check(
        FlightClosedCase(),
        "flight closed: after ground, reset and turned at 9 yd, not at 10; after bound everywhere; not before an end");
    Check(MayTakeFlight(FlightOutcome::On, 0.0f, false, false) && MayTakeFlight(FlightOutcome::On, 0.0f, true, false) &&
              !MayTakeFlight(FlightOutcome::Bound, 10.0f, false, false) &&
              MayTakeFlight(FlightOutcome::Bound, 10.0f, true, false) &&
              !MayTakeFlight(FlightOutcome::Bound, 9.0f, true, false) &&
              !MayTakeFlight(FlightOutcome::Ground, 9.0f, true, false) &&
              MayTakeFlight(FlightOutcome::Ground, 10.0f, true, false),
          "flight closed: the engine rule's leave passes after bound and keeps the distance");
    Check(!MayTakeFlight(FlightOutcome::On, 100.0f, false, true) &&
              !MayTakeFlight(FlightOutcome::On, 100.0f, true, true) &&
              !MayTakeFlight(FlightOutcome::Reset, 100.0f, false, true) &&
              !MayTakeFlight(FlightOutcome::Bound, 100.0f, true, true),
          "carried (AT.8): no flight is taken while a spell's movement carries the bot, whatever the cause");
    Check(KeptEnd(FlightOutcome::Bound, FlightOutcome::Reset) == FlightOutcome::Bound &&
              KeptEnd(FlightOutcome::Ground, FlightOutcome::Reset) == FlightOutcome::Reset &&
              KeptEnd(FlightOutcome::On, FlightOutcome::Bound) == FlightOutcome::Bound,
          "flight closed: a later flight of the engine rule's leave does not lift bound");
    std::array<TakePlace, 3> const takes{{{1, 0.0f, 0.0f}, {1, 30.0f, 0.0f}, {2, 12.0f, 0.0f}}};
    Check(YardsFromTakes(takes, {1, 12.0f, 0.0f}) == 12.0f && YardsFromTakes(takes, {1, 25.0f, 0.0f}) == 5.0f &&
              std::isinf(YardsFromTakes(takes, {3, 0.0f, 0.0f})) && std::isinf(YardsFromTakes({}, {1, 0.0f, 0.0f})),
          "flight closed: the distance is to the nearest take of the fight on this map");
    DrivenFights const seen = DriveFlights();
    std::printf("AX2 driven: %d takes in 1000 fights, %d fights with more than one, %d by the engine after bound\n",
                seen.takes, seen.again, seen.engineAfter);
    Check(!seen.near && !seen.afterBound && !seen.unanswered && seen.again > 500 && seen.engineAfter > 50 &&
              seen.runs > 1000,
          "flight closed: 1000 driven fights take none within 10 yd of another, none after bound but the engine's, "
          "and answer leave only where it can be taken");
}

void TestFlightClosedMutants()
{
    flightMutant = FlightMutant::AgainAnywhere;
    Check(!FlightClosedCase() && DriveFlights().near > 0, "mutant: a next flight without the distance fails its case");
    flightMutant = FlightMutant::BoundAsReset;
    Check(!FlightClosedCase() && DriveFlights().afterBound > 0, "mutant: bound treated as reset fails its case");
    flightMutant = FlightMutant::None;
}

// PLAN AX2: a fight of F 1.5 begun at 100 %, its flights (the side's health at the take, the flight's end) and its
// close
struct FlightStep
{
    float takePct = 100.0f;
    FlightOutcome end = FlightOutcome::On;
};

FightLesson LessonAfter(std::initializer_list<FlightStep> flights, bool died)
{
    FightLesson lesson = Lesson(1500, 100.0f, died ? 0.0f : 30.0f, died);
    LastFlight last;
    for (FlightStep const& flight : flights)
    {
        NoteTake(last, flight.takePct, 500);
        last.end = flight.end;
    }
    SetFlight(lesson, last);
    return lesson;
}

bool SameLesson(FightLesson const& a, FightLesson const& b)
{
    Worth const login;
    return SameWorth(Learned(login, a), Learned(login, b)) &&
           !std::strcmp(LessonWord(a, false, false, false), LessonWord(b, false, false, false));
}

bool LastFlightCosts()
{
    FightLesson const twice = LessonAfter({{98.0f, FlightOutcome::Reset}, {40.0f, FlightOutcome::Reset}}, false);
    return std::fabs(LossCost(twice) - 0.6) < 1e-6 && !std::strcmp(LessonWord(twice, false, false, false), "lost");
}

void TestLessonLastFlight()
{
    using enum FlightOutcome;
    FightLesson const death = LessonAfter({}, true);
    FightLesson const win = LessonAfter({}, false);
    Check(!death.fled && LossCost(death) == 1.0 && !std::strcmp(LessonWord(win, false, false, false), "learned"),
          "last flight: a fight without one is lost by its death, else won");
    Check(SameLesson(LessonAfter({{97.0f, Reset}}, true), death) &&
              SameLesson(LessonAfter({{97.0f, Ground}}, true), death) &&
              SameLesson(LessonAfter({{97.0f, Turned}}, true), death) &&
              SameLesson(LessonAfter({{97.0f, Bound}}, true), death),
          "last flight: a death when no flight runs teaches a death's cost, whatever a flight before it cost");
    Check(SameLesson(LessonAfter({{60.0f, Turned}}, false), win) &&
              SameLesson(LessonAfter({{60.0f, Ground}}, false), win) &&
              SameLesson(LessonAfter({{90.0f, Reset}, {60.0f, Turned}}, false), win),
          "last flight: a bot that turned, or whose flight found no ground, and lives has won");
    bool lost = true;
    for (FlightOutcome const end : {On, Reset, Bound})
        lost = lost && std::fabs(LossCost(LessonAfter({{40.0f, end}}, false)) - 0.6) < 1e-6 &&
               LessonAfter({{40.0f, end}}, false).fled;
    for (FlightOutcome const end : {On, Died})
        lost = lost && std::fabs(LossCost(LessonAfter({{98.0f, Reset}, {40.0f, end}}, true)) - 0.6) < 1e-6;
    Check(lost,
          "last flight: one under way, reset or bound, or that ran until the death, costs the health to its take");
    Check(LastFlightCosts(), "last flight: of two takes the later one is the cost");
    flightMutant = FlightMutant::FirstTakeKept;
    Check(!LastFlightCosts(), "mutant: the first take kept fails its case");
    flightMutant = FlightMutant::None;
}

// PLAN AX28a: a flight taken at 40 % runs on; the bot heals to `startPct` and the next fight opens in it
FightLesson LessonOpenedInFlight(float startPct, FlightOutcome end, bool died)
{
    LastFlight last;
    NoteTake(last, 40.0f, 500);
    OpenInFlight(last, startPct);
    last.end = end;
    FightLesson lesson = Lesson(1500, startPct, died ? 0.0f : 35.0f, died);
    SetFlight(lesson, last);
    return lesson;
}

bool HealInFlightCase()
{
    bool kept = true;
    for (FlightOutcome const end : {FlightOutcome::On, FlightOutcome::Reset, FlightOutcome::Bound})
        for (float const start : {41.0f, 70.0f, 95.0f})
        {
            Worth const login;
            FightLesson const lesson = LessonOpenedInFlight(start, end, false);
            kept = kept && std::fabs(WorthOf(login) - 2.0) < 1e-9 && SameWorth(Learned(login, lesson), login) &&
                   !std::strcmp(LessonWord(lesson, false, false, false), "fled");
        }
    return kept;
}

bool TeleportTrailCase()
{
    auto const left = [](bool elsewhere, float yards)
    {
        Trail trail;
        for (int i = 0; i < 4; ++i)
            KeepOnTrail(trail, 0, 10.0f * static_cast<float>(i), 0.0f, static_cast<std::uint32_t>(i));
        TrailAtTeleport(trail, elsewhere, yards);
        return static_cast<int>(trail.count);
    };
    return left(true, 0.0f) == 0 && left(false, 900.0f) == 0 && left(false, 31.0f) == 0 && left(false, 20.0f) == 4;
}

void TestAx28aFlight()
{
    Check(HealInFlightCase(), "opened in a flight: a heal between the two fights is no loss, the worth stays 2.00");
    FightLesson retaken = LessonOpenedInFlight(95.0f, FlightOutcome::Turned, false);
    LastFlight again;
    NoteTake(again, 40.0f, 500);
    OpenInFlight(again, 95.0f);
    NoteTake(again, 55.0f, 500);
    again.end = FlightOutcome::Reset;
    SetFlight(retaken, again);
    Check(std::fabs(LossCost(retaken) - 0.4) < 1e-6, "opened in a flight: a later take of its own is its cost");
    Check(TeleportTrailCase(), "trail: a far and a near teleport empty it, a leap of 20 yd keeps it");
    flightMutant = FlightMutant::OpenKeepsTake;
    Check(!HealInFlightCase(), "mutant: the take of the fight before fails its case");
    flightMutant = FlightMutant::TeleportKeepsTrail;
    Check(!TeleportTrailCase(), "mutant: a trail kept over a teleport fails its case");
    flightMutant = FlightMutant::None;
}

// PLAN AX28b: the ghost keeps its grave, the look's walk begins anew, a rise's begin row waits for the first step
bool KeptGraveCase()
{
    return HealerGrave(7, true, 9) == 7 && HealerGrave(7, false, 9) == 9 && HealerGrave(0, false, 9) == 9 &&
           HealerGrave(7, true, 0) == 7;
}

bool LookClockCase()
{
    WalkWatch const stalled = WatchWalk(WalkWatch{}, WalkKind::Corpse, 100.0f, 0.0f, 50.0f, 1000);
    std::uint32_t const later = 1000 + WALK_PROGRESS_SECONDS * 1000;
    WalkWatch const look = WatchAfterFailed(stalled, {DeadAct::WalkCorpse, DeadReason::NoClearPoint});
    return WalkStalled(stalled, later) &&
           !WalkStalled(WatchWalk(look, WalkKind::Corpse, 100.0f, 0.0f, 50.0f, later), later) &&
           WalkStalled(WatchAfterFailed(stalled, {DeadAct::WalkGrave, DeadReason::NoPath}), later);
}

void TestAx28b()
{
    Check(KeptGraveCase(), "healer grave: the kept one while on the ghost's map, else the nearest now");
    Check(LookClockCase(), "look walk: its clock starts at 0 after a stall");
    flightMutant = FlightMutant::GraveNearestNow;
    Check(!KeptGraveCase(), "mutant: the nearest grave now fails its case");
    flightMutant = FlightMutant::LookKeepsClock;
    Check(!LookClockCase(), "mutant: the kept clock fails its case");
    flightMutant = FlightMutant::None;

    Recovery rise;
    RecoveryAtRise(rise, 1000);
    RecoverStepOut const first = As15Step(rise, 2000, false);
    Check(first.riseBegun && first.from == RecoverFrom::Rise && !As15Step(rise, 2500, false).riseBegun,
          "recovery: a rise's begin is told at its first step, once");
    Recovery full;
    RecoveryAtRise(full, 1000);
    RecoverStepOut const atOnce = As15Step(full, 2000, false, false, true);
    Check(atOnce.riseBegun && atOnce.end == RecoverEnd::Rested && atOnce.seconds == 1,
          "recovery: a rise at full tells its begin with its end");
    Recovery reset;
    RecoveryAtEnd(reset, FlightOutcome::Reset, true, 1000);
    Check(!As15Step(reset, 2000, false).riseBegun, "recovery: a flight's end tells no rise");
}

// PLAN AX2: a member's fall or flight is a moment of the judgement; the bits are the members who stand
void TestMemberFell()
{
    using enum FightWhy;
    Check(MemberFell(Count, 0b11, 0b01) == Mate && MemberFell(Count, 0b1, 0) == Mate &&
              MemberFell(Count, 0b10000000, 0) == Mate && !std::strcmp(Word(Mate), "mate"),
          "member fell: fewer members stand than at the last tick asks with the word mate");
    Check(MemberFell(Count, 0b01, 0b10) == Mate, "member fell: one falls in the tick another comes");
    Check(MemberFell(Count, 0, 0) == Count && MemberFell(Count, 0b01, 0b01) == Count &&
              MemberFell(Count, 0b01, 0b11) == Count,
          "member fell: nobody asks while all stand or one more comes");
    Check(
        MemberFell(Joined, 0b1, 0) == Joined && MemberFell(Fewer, 0b1, 0) == Fewer && MemberFell(Acts, 0b1, 0) == Acts,
        "member fell: another moment of the tick keeps its word");
}

// AS34 (AS.59): the bot's side in the worth, the bot and its pet
void CheckAs34(bool ok, char const* what)
{
    std::printf("AS34 %s: %s\n", what, ok ? "passed" : "FAILED");
    Check(ok, what);
}

// The fight judgement as it stood before AS.59, on the bot's own health: the no-pet answers must equal it
FightAnswer JudgeFightOwn(FightInput const& fight)
{
    FightAnswer answer;
    answer.why = fight.why;
    double const worth = std::clamp(fight.worth, WORTH_FLOOR, WORTH_TOP);
    double const health = std::clamp(static_cast<double>(fight.healthPct), 0.0, 100.0) / 100.0;
    answer.theirs = PriceOf(fight);
    answer.timerSeconds = FlightTimerSeconds(fight);
    answer.chaserCount = ChasersOf(fight, answer.chasers);
    double const stay = (answer.theirs / 1000.0 / worth) * (answer.theirs / 1000.0 / worth);
    FlightForecast const forecast = ForecastFlight(JudgedChasers(fight), JudgedSelf(fight), FlightTools{}, 0);
    answer.cost = forecast.lost;
    answer.stayEnd = health - stay;
    answer.leaveEnd = forecast.healthEnd;
    answer.ours = StrengthKept(worth, 0, fight.healthPct, RESERVE);
    if (fight.player)
        answer.scope = FightScope::Player;
    else if (fight.helped)
        answer.scope = FightScope::Helped;
    else if (fight.instanced)
        answer.scope = FightScope::Instance;
    else if (fight.fled)
        answer.scope = FightScope::Fled;
    if (answer.scope == FightScope::Judged && answer.chaserCount > 0 && answer.stayEnd <= LEAVE_MARGIN &&
        forecast.lives && std::max(0.0, forecast.healthEnd) > std::max(0.0, answer.stayEnd))
        answer.verdict = FightVerdict::Leave;
    return answer;
}

// A creature fight of the side as it closed: the bot's and the pet's start and lowest, the pet's share
FightLesson SideLesson(std::uint32_t strength, float petShare, float ownStart, float ownLowest, float petStart,
                       float petLowest, bool died = false)
{
    return Lesson(strength, SidePct(ownStart, petShare, petStart), SidePct(ownLowest, petShare, petLowest), died);
}

void TestAs34Side()
{
    constexpr std::uint32_t seed = SEED + 34;
    Generator generator;
    generator.state = seed;
    std::uint64_t guid = 1;

    // 1. No pet: every answer is the one on the bot's own health, exactly (wrong rule caught: a side read with no pet)
    int differs = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        Self self;
        self.healthPct = generator.Range(0.0f, 100.0f);
        self.worth = generator.Range(static_cast<float>(WORTH_FLOOR), static_cast<float>(WORTH_TOP));
        Picture picture;
        picture.self = self;
        FightInput const fight = RandomFightInput(generator, guid);
        float const other = generator.Range(0.0f, 100.0f);
        differs += StrengthOf(self) != Strength(self.worth, 0, self.healthPct) ||
                   StrengthKeptAt(picture, THE_BOT, RESERVE) != StrengthKept(self.worth, 0, self.healthPct, RESERVE) ||
                   !(JudgeFight(fight) == JudgeFightOwn(fight)) ||
                   SidePct(self.healthPct, 0.0f, other) != self.healthPct;
    }
    std::printf(
        "AS34 invariant no pet, every answer as on the bot's own health: %d cases, %d counterexamples (seed %u)\n",
        INVARIANT_CASES, differs, seed);
    Check(differs == 0, "AS34 no pet: strength, take, fight judgement and side equal the bot's own health's");

    // 2. The pet takes the blows (wrong rule caught: the bot's own health only, which reads 0 cost and the top)
    Worth worth;
    double beaten = WORTH_START * WORTH_START * WORTH_PRIOR;
    double spent = WORTH_PRIOR;
    for (int k = 0; k < 20; ++k)
    {
        worth = Learned(worth, SideLesson(1000, 0.45f, 100.0f, 100.0f, 100.0f, 40.0f));
        beaten = WORTH_DECAY * beaten + 1.0;
        spent = WORTH_DECAY * spent + 0.45 * 0.6;
    }
    double const expected = std::sqrt(beaten / spent);
    std::printf("AS34 the pet takes the blows: worth %.3f after 20 fights (decayed sums %.3f, top %.1f)\n",
                WorthOf(worth), expected, WORTH_TOP);
    CheckAs34(WorthOf(worth) < WORTH_TOP - 0.5 && std::fabs(WorthOf(worth) - expected) < 1e-3,
              "named, the pet takes the blows: 20 fights of F 1.0 the bot pays nothing of and its pet (45 % of the "
              "side) 60 %, the side's cost 27 %: the worth ends below the top, at the decayed sums' value");

    // 3. The pet dies in a fight the bot survives (wrong rule caught: a pet's death costs nothing, or counts as lost)
    FightLesson const petDied = SideLesson(1000, 0.4f, 100.0f, 100.0f, 100.0f, 0.0f);
    Worth const afterPetDied = Learned(Worth{}, petDied);
    CheckAs34(!petDied.died && LearnsFrom(petDied) && std::fabs(petDied.startPct - petDied.lowestPct - 40.0f) < 1e-3 &&
                  std::fabs(afterPetDied.spent - (WORTH_DECAY * WORTH_PRIOR + 0.4)) < 1e-6 &&
                  std::fabs(afterPetDied.beaten - (WORTH_DECAY * Worth{}.beaten + 1.0)) < 1e-6,
              "named, the pet dies in a fight the bot survives: the cost holds the pet's whole start share (40 %), "
              "a dear won fight, not a lost one");

    // 4. The bot dies with its pet beside it (wrong rule caught: the death costs only the bot's share)
    FightLesson const botDied = SideLesson(3000, 0.4f, 100.0f, 0.0f, 100.0f, 70.0f, true);
    Worth const afterBotDied = Learned(Worth{}, botDied);
    CheckAs34(std::fabs(afterBotDied.spent - (WORTH_DECAY * WORTH_PRIOR + 1.0)) < 1e-6 &&
                  WorthOf(afterBotDied) <= WORTH_START + 1e-12,
              "named, the bot dies with a pet: the cost is the side's start (100 %), the worth does not rise");

    // 5. The gate reads the side's start (wrong rule caught: the bot's own start alone)
    CheckAs34(
        !LearnsFrom(SideLesson(1000, 0.4f, 100.0f, 90.0f, 70.0f, 60.0f)) &&
            LearnsFrom(SideLesson(1000, 0.4f, 100.0f, 90.0f, 80.0f, 60.0f)),
        "named, the gate: the bot full and its pet at 70 % (side 88 %) is not learned from, at 80 % (92 %) it is");

    // 6. The readings (wrong rule caught: the bot's own health read with its fight's pet dead)
    Self halved;
    halved.worth = 2.4;
    halved.petShare = 0.5f;
    halved.petPct = 0.0f;
    Picture halvedPicture;
    halvedPicture.self = halved;
    CheckAs34(
        StrengthOf(halved) == Strength(2.4, 0, 50.0f) &&
            std::fabs(StrengthOf(halved) / 1000.0 - 2.4 * std::sqrt(0.5)) < 1e-3 &&
            StrengthKeptAt(halvedPicture, THE_BOT, RESERVE) == StrengthKept(2.4, 0, 50.0f, RESERVE) &&
            std::fabs(StrengthKeptAt(halvedPicture, THE_BOT, RESERVE) / 1000.0 - 2.4 * std::sqrt(0.5 - RESERVE)) < 1e-3,
        "named, the readings: the bot full, its fight's pet dead, the pet half the side: strength W x sqrt(0.5), "
        "the take W x sqrt(0.5 - 1/3)");
    int floor = 0;
    int bolder = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        double const w = generator.Next() % 4 == 0
                             ? WORTH_FLOOR
                             : generator.Range(static_cast<float>(WORTH_FLOOR), static_cast<float>(WORTH_TOP));
        float const share = generator.Next() % 3 == 0 ? 0.0f : generator.Range(0.0f, 0.7f);
        Picture whole = Worthy({Foe(101, -static_cast<int>(generator.Next() % 21))}, w, 100.0f);
        whole.self.petShare = share;
        whole.self.petPct = 100.0f;
        floor += !JudgeTarget(whole, THE_BOT, 0, UnitList{}).take;
        // More pet health never turns take into leave
        Picture lower =
            Worthy({Foe(102, static_cast<int>(generator.Next() % 7) - 3)}, w, generator.Range(1.0f, 100.0f));
        lower.self.petShare = share;
        lower.self.petPct = generator.Range(0.0f, 100.0f);
        Picture higher = lower;
        higher.self.petPct = generator.Range(lower.self.petPct, 100.0f);
        bolder += JudgeTarget(lower, THE_BOT, 0, UnitList{}).take && !JudgeTarget(higher, THE_BOT, 0, UnitList{}).take;
    }
    std::printf("AS34 invariant floor and pet health: %d cases, %d and %d counterexamples (seed %u)\n", INVARIANT_CASES,
                floor, bolder, seed);
    Check(floor == 0,
          "AS34 floor: a whole side at full health alone takes one ordinary creature at or below its level");
    Check(bolder == 0, "AS34 more pet health never turns take into leave");

    // 7. The fight judgement (wrong rule caught: the forecast's own end in place of the side's, which reads the leave
    // above what the pair keeps). AS.63: the pet the more hurt, so the side counts
    FightInput fight;
    fight.worth = 1.25;
    fight.playerClass = 1;
    fight.level = 20;
    fight.count = 1;
    fight.units[0].guid = 7;
    fight.healthPct = 70.0f;
    fight.petShare = 0.5f;
    fight.petPct = 40.0f;
    FightAnswer const judged = JudgeFight(fight);
    double const ownEnd = 0.7 - judged.cost;
    std::printf("AS34 the fight judgement: stay ends at %.3f of the side, leave at %.3f (the bot's own end %.3f)\n",
                judged.stayEnd, judged.leaveEnd, ownEnd);
    CheckAs34(judged.verdict == FightVerdict::Leave &&
                  std::fabs(judged.stayEnd - (0.55 - 1.0 / (1.25 * 1.25))) < 1e-6 &&
                  std::fabs(judged.leaveEnd - (0.55 - 0.5 * judged.cost)) < 1e-6 && judged.leaveEnd < ownEnd - 1e-6,
              "named, the fight judgement: the bot at 70 %, its pet at 40 %, half the side (side 55 %): leaving keeps "
              "more of the side than staying, the leave end the side's (below the bot's own end)");

    // AS.63, the pet stands back (wrong rule caught: AS.59's mix, which reads the bot's 30 % as 13.5 %)
    Worth backWorth;
    Worth mixWorth;
    double backBeaten = WORTH_START * WORTH_START * WORTH_PRIOR;
    double backSpent = WORTH_PRIOR;
    for (int k = 0; k < 20; ++k)
    {
        backWorth = Learned(backWorth, SideLesson(1000, 0.55f, 100.0f, 70.0f, 100.0f, 100.0f));
        mixWorth = Learned(mixWorth, Lesson(1000, 100.0f, 0.45f * 70.0f + 0.55f * 100.0f, false));
        backBeaten = WORTH_DECAY * backBeaten + 1.0;
        backSpent = WORTH_DECAY * backSpent + 0.3;
    }
    std::printf("AS.63 the pet stands back: worth %.3f after 20 fights (own-health sums %.3f, AS.59's mix %.3f)\n",
                WorthOf(backWorth), std::sqrt(backBeaten / backSpent), WorthOf(mixWorth));
    CheckAs34(std::fabs(WorthOf(backWorth) - std::sqrt(backBeaten / backSpent)) < 1e-3 &&
                  WorthOf(mixWorth) > WorthOf(backWorth) + 0.3,
              "named (AS.63), the pet stands back: 20 fights of F 1.0 the bot pays 30 % of and its pet (55 % of the "
              "side) nothing: the worth is the bot's own health's decayed sums, below AS.59's mix");

    // AS.63, the judgement with the bot hurt and its pet full (wrong rule caught: the side's mix, 70 %)
    FightInput standsBack = fight;
    standsBack.healthPct = 40.0f;
    standsBack.petPct = 100.0f;
    FightAnswer const backJudged = JudgeFight(standsBack);
    std::printf("AS.63 the bot at 40 %%, its pet full: stay ends at %.3f, leave at %.3f, verdict %d\n",
                backJudged.stayEnd, backJudged.leaveEnd, static_cast<int>(backJudged.verdict));
    CheckAs34(std::fabs(backJudged.stayEnd - (0.4 - 1.0 / (1.25 * 1.25))) < 1e-6 &&
                  std::fabs(backJudged.leaveEnd - (0.4 - backJudged.cost)) < 1e-6 &&
                  backJudged.ours == StrengthKept(1.25, 0, 40.0f, RESERVE),
              "named (AS.63), the bot at 40 %, its pet full, half the side: the health 0.40, the leave end the "
              "forecast's own end");

    // AS.63, SidePct over generated values: at most the bot's own and at most the mix; the mix where the pet is the
    // more hurt (or as hurt), the bot's own otherwise; never lower for more pet health
    int sideCounter = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        float const own = generator.Range(0.0f, 100.0f);
        float const share = generator.Next() % 4 == 0 ? 0.0f : generator.Range(0.0f, 1.0f);
        float const pet = generator.Range(0.0f, 100.0f);
        float const morePet = generator.Range(pet, 100.0f);
        float const mix = (1.0f - share) * own + share * pet;
        float const side = SidePct(own, share, pet);
        sideCounter += side > own + 1e-4f || side > mix + 1e-4f;
        sideCounter += std::fabs(side - (pet <= own ? mix : own)) > 1e-3f;
        sideCounter += SidePct(own, share, morePet) < side - 1e-4f;
    }
    std::printf("AS.63 invariant the worth's health: %d cases, %d counterexamples (seed %u)\n", INVARIANT_CASES,
                sideCounter, seed);
    Check(sideCounter == 0,
          "AS.63 the worth's health: never above the bot's own or the mix, never lower for a "
          "healthier pet");

    // §3.9's invariants with a pet: the worth stays in bounds, a lost fight never raises it, the side's lowest never
    // above its start
    int bounds = 0;
    int lostRaises = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        Worth sums;
        bool ok = true;
        bool lostOk = true;
        int const fights = static_cast<int>(generator.Next() % 40);
        for (int k = 0; k < fights; ++k)
        {
            float const share = generator.Range(0.0f, 0.7f);
            float const ownStart = generator.Range(80.0f, 100.0f);
            float const petStart = generator.Range(0.0f, 100.0f);
            bool const died = generator.Next() % 6 == 0;
            FightLesson const fightLesson = SideLesson(static_cast<std::uint32_t>(generator.Next() % 5000), share,
                                                       ownStart, died ? 0.0f : generator.Range(0.0f, ownStart),
                                                       petStart, generator.Range(0.0f, petStart), died);
            double const before = WorthOf(sums);
            sums = Learned(sums, fightLesson);
            double const now = WorthOf(sums);
            ok = ok && now >= WORTH_FLOOR && now <= WORTH_TOP && fightLesson.lowestPct <= fightLesson.startPct + 1e-3f;
            lostOk = lostOk && (!died || now <= before + 1e-12);
        }
        bounds += !ok;
        lostRaises += !lostOk;
    }
    std::printf("AS34 invariant worth with a pet: %d cases, %d out of bounds, %d lost fights raising (seed %u)\n",
                INVARIANT_CASES, bounds, lostRaises, seed);
    Check(bounds == 0 && lostRaises == 0, "AS34 worth with a pet: within bounds, a lost fight never raises it");

    // The row: its word names the first gate, its id and amount pack and unpack
    FightLesson rowLesson = SideLesson(1234, 0.45f, 100.0f, 80.0f, 100.0f, 40.0f);
    FightLesson fledRow = rowLesson;
    fledRow.fled = true;
    std::uint32_t const id = LessonId(rowLesson, 0.45f);
    FightLesson wetRow = rowLesson;
    wetRow.inWater = true;
    CheckAs34(LessonId(wetRow, 0.45f) == (id | 1u << 22), "WM12b the FightLesson row: ended in water << 22");
    std::uint64_t const amount = LessonAmount(rowLesson, 1.93, 100.0f, 80.0f);
    CheckAs34(
        (id & 127) == 100 && ((id >> 7) & 127) == 62 && ((id >> 14) & 127) == 45 && !((id >> 21) & 1) &&
            (amount & 0xFFFFFF) == 1234 && ((amount >> 24) & 511) == 193 && ((amount >> 33) & 127) == 100 &&
            ((amount >> 40) & 127) == 80 && !std::strcmp(LessonWord(rowLesson, false, false, false), "learned") &&
            !std::strcmp(LessonWord(fledRow, true, false, false), "fled") &&
            !std::strcmp(LessonWord(SideLesson(1000, 0.4f, 100.0f, 90.0f, 70.0f, 60.0f), false, false, false), "hurt"),
        "the FightLesson row: side start | lowest << 7 | pet share << 14 | died << 21; F | worth << 24 | own "
        "start << 33 | own lowest << 40; the word the first gate");
}

// AS.65: a target beside a camp is no target: `target` already counts every free creature whose reach and the margin
// cover the approach's end, the target's place (JoinsOnApproach), so the pick leaves it. What the walk still meets (a
// route off the straight line) passes the target over (PassesBlocked)
Seen Camp(std::uint64_t guid, float x, float y, float reach)
{
    Seen unit = Foe(guid);
    unit.x = x;
    unit.y = y;
    unit.reachYards = reach;
    return unit;
}

// AX23 (AX.8): a creature's raised health counts in its strength and in the fight's length, never in the flight's cost
void TestAx4FightTarget()
{
    FightInput fight;
    fight.count = 2;
    fight.units[0].guid = 11;
    fight.units[1].guid = 12;
    fight.units[2].guid = 13;  // beyond count: not of the fight
    constexpr std::uint64_t self = 1;
    struct Case
    {
        std::uint64_t victim;
        std::uint64_t selection;
        std::uint64_t target;
    };
    std::array<Case, 6> const cases{{{0, self, 0}, {0, 12, 12}, {11, 12, 11}, {99, self, 99}, {0, 0, 0}, {0, 13, 0}}};
    int wrong = 0;
    int mutantMisses = 0;
    for (Case const& one : cases)
    {
        wrong += FightTargetOf(one.victim, one.selection, fight) != one.target;
        mutantMisses += (one.victim ? one.victim : one.selection) != one.target;
    }
    Check(!wrong, "ax4: the victim, else a selection that is one of the fight's units, else none");
    Check(mutantMisses > 0, "ax4: the mutant that takes any selection is caught");

    Picture picture;
    picture.count = 6;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        picture.units[i].side = Side::Enemy;
        picture.units[i].type = UnitType::Creature;
        picture.units[i].x = 5.0f * static_cast<float>(i);
    }
    picture.units[2].side = Side::Ally;
    picture.units[3].busy = Busy::Dead;
    picture.units[5].x = 100.0f;
    Check(EnemiesNear(picture, 0, COMPANY_YARDS) == 2 && EnemiesNear(picture, 5, COMPANY_YARDS) == 0 &&
              EnemiesNear(picture, NOT_IN_PICTURE, COMPANY_YARDS) == 0,
          "ax4: the company is the living enemy creatures near the unit, itself not counted");
}

void TestAx23Raise()
{
    Check(HealthRaise(Rank::Normal, false, 200.0f) == 100.0f && HealthRaise(Rank::Elite, true, 200.0f) == 50.0f &&
              HealthRaise(Rank::Rare, true, 8.0f) == 2.0f && HealthRaise(Rank::Rare, false, 8.0f) == 4.0f &&
              HealthRaise(Rank::Boss, true, 500.0f) == 1.0f,
          "ax23: the raise is the modifier over the usual, a boss's always 1");
    Check(HealthRaise(Rank::Normal, false, 2.0f) == 1.0f && HealthRaise(Rank::Elite, true, 4.0f) == 1.0f &&
              HealthRaise(Rank::Normal, false, 0.5f) == 1.0f,
          "ax23: a usual modifier raises nothing");

    // The guard of the row: level 65, rank normal, modifier 200, against a level 70 bot of the best worth
    Seen guard = Foe(1, -5);
    Picture const plain = Worthy({guard}, WORTH_TOP);
    guard.healthRaise = HealthRaise(Rank::Normal, false, 200.0f);
    Picture const raised = Worthy({guard}, WORTH_TOP);
    TargetAnswer const taken = JudgeTarget(plain, THE_BOT, 0, UnitList{}, false);
    TargetAnswer const left = JudgeTarget(raised, THE_BOT, 0, UnitList{}, false);
    Check(taken.take && taken.raise == 1.0f, "ax23: without the raise the guard is taken");
    Check(!left.take && left.reason == TargetReason::Strong && left.raise == 100.0f,
          "ax23: 18192 is left as strong, and the answer holds the raise");
    Check(StrengthAt(raised, 0) == 4019 && left.ours == 3266, "ax23: strength 4.02 against 3.27");

    // Over ranks, levels and healths: a usual modifier leaves every strength as it was, more health is never weaker,
    // and the open fight's unit is priced as the picture's
    bool same = true;
    bool monotone = true;
    bool twin = true;
    for (int rank = 0; rank < static_cast<int>(Rank::Count); ++rank)
        for (int levelDiff = -20; levelDiff <= 20; levelDiff += 5)
        {
            Seen unit = Foe(1, levelDiff, 0, static_cast<Rank>(rank));
            unit.healthPct = 60.0f;
            std::uint32_t const before = StrengthOf(unit);
            bool const elite = unit.rank == Rank::Elite;
            unit.healthRaise = HealthRaise(unit.rank, elite, elite ? 4.0f : 2.0f);
            same = same && StrengthOf(unit) == before;
            std::uint32_t last = 0;
            for (float modifier = 0.5f; modifier < 600.0f; modifier *= 1.5f)
            {
                unit.healthRaise = HealthRaise(unit.rank, elite, modifier);
                monotone = monotone && StrengthOf(unit) >= last;
                last = StrengthOf(unit);
                FightUnit fought;
                fought.levelDiff = unit.levelDiff;
                fought.rank = unit.rank;
                fought.healthPct = unit.healthPct;
                fought.healthRaise = unit.healthRaise;
                twin = twin && PricedOf(fought).full == PricedOf(unit).full &&
                       PricedOf(fought).strength == PricedOf(unit).strength;
            }
        }
    Check(same, "ax23: a modifier of 2 (normal) and 4 (elite) leaves every strength exactly as before");
    Check(monotone, "ax23: never weaker with more health");
    Check(twin, "ax23: the open fight prices a unit as the picture does");

    // The flight's cost reads the rank alone
    FightInput fight;
    fight.count = 1;
    fight.units[0].levelDiff = -5;
    auto const cost = JudgedChasers(fight).units[0].costPerSecond;
    fight.units[0].healthRaise = 100.0f;
    Check(cost > 0.0f && JudgedChasers(fight).units[0].costPerSecond == cost, "ax23: a chaser's blows are no harder");

    // The fight's length: a walk and a pick price a raise of 100 at 100 times the bot's seconds
    TargetAnswer usual = taken;
    usual.healthLost = 0.0f;
    TargetAnswer longer = usual;
    longer.raise = 100.0f;
    PickCosts const costs{10.0f, MEAL_PACE_LEAST};
    Check(std::abs(PickSeconds(raised, 0, longer, costs) - PickSeconds(raised, 0, usual, costs) - 990.0f) < 0.01f,
          "ax23: the price at raise 100 is 100 times the seconds");
    // and the bot's own time learns a usual enemy's seconds from it
    FightLesson lesson;
    lesson.closed = true;
    lesson.enemies = 1;
    lesson.raise = 100.0f;
    Check(std::abs(FightSecondsOf(Timed(FightTime{}, lesson, 1000000)) - 10.0f) < 0.001f,
          "ax23: a fight's seconds are divided by its enemy's raise");
}

// AX7c: whether two answers are the same in every field a caller reads
bool SameTarget(TargetAnswer const& a, TargetAnswer const& b)
{
    bool same = a.take == b.take && a.reason == b.reason && a.ours == b.ours && a.weight == b.weight &&
                a.joins.size == b.joins.size && a.joins.refs == b.joins.refs &&
                a.joins.formation == b.joins.formation && a.others == b.others && a.healthLost == b.healthLost &&
                a.raise == b.raise && a.mates == b.mates && a.holds == b.holds && a.holdSpell == b.holdSpell;
    for (std::size_t i = 0; i < JOINERS_NAMED; ++i)
        same = same && a.named[i].entry == b.named[i].entry && a.named[i].clause == b.named[i].clause;
    return same;
}

void TestAx7cTools()
{
    // The spells as the client's data has them: spell, ready, hold, cast, cooldown, stealth, roots
    HoldRules::Tool const polymorph{118, true, 20000, 1500, 0, false, false};
    HoldRules::Tool const cyclone{33786, true, 6000, 1500, 0, false, false};
    HoldRules::Tool const gouge{1776, true, 4000, 0, 10000, false, false};
    HoldRules::Tool const blind{2094, true, 10000, 0, 180000, false, false};
    HoldRules::Tool const hex{51514, true, 30000, 1500, 45000, false, false};
    HoldRules::Tool const sap{2070, true, 35000, 0, 0, true, false};
    HoldRules::Tool const roots{5195, true, 18000, 1500, 0, false, true};
    bool none = true;
    for (float seconds : {0.0f, 3.0f, 5.0f, 10.0f, 25.0f})
        none = none && !HoldRules::Lasts(cyclone, seconds) && !HoldRules::Lasts(gouge, seconds) &&
               !HoldRules::Lasts(blind, seconds);
    Check(none, "ax7c: Cyclone, Gouge and Blind are no tools, however short the bot's fights");
    Check(HoldRules::Lasts(hex, 10.0f) && HoldRules::Lasts(hex, 29.0f) && !HoldRules::Lasts(hex, 31.0f),
          "ax7c: Hex, with a cooldown, holds a fight up to its 30 s");
    Check(HoldRules::Lasts(polymorph, 60.0f) && HoldRules::Lasts(roots, 60.0f),
          "ax7c: a hold that is cast again holds a fight of any length");
    HoldRules::Tool shortHold = polymorph;
    shortHold.holdMs = 2 * (1500 + ControlRules::RENEW_SLACK_MS);
    bool const renewed = HoldRules::Lasts(shortHold, 60.0f);
    --shortHold.holdMs;
    Check(renewed && !HoldRules::Lasts(shortHold, 60.0f), "ax7c: cast again from twice its cast and slack on");
    Check(HoldRules::Lasts(sap, 30.0f) && !HoldRules::Lasts(sap, 40.0f), "ax7c: Sap is not cast again in the fight");

    Seen melee = Foe(1);
    Seen caster = Foe(2);
    caster.casts = true;
    HoldRules::Tool waiting = polymorph;
    waiting.ready = false;
    Seen player = Foe(3);
    player.type = UnitType::Player;
    Check(HoldRules::Fits(roots, melee, 10.0f) && !HoldRules::Fits(roots, caster, 10.0f) &&
              HoldRules::Fits(polymorph, caster, 10.0f) && !HoldRules::Fits(waiting, melee, 10.0f) &&
              !HoldRules::Fits(polymorph, player, 10.0f),
          "ax7c: roots hold no caster; a tool on cooldown and a player fit nothing");
}

void TestAx7cHeld()
{
    TestAx7cTools();
    constexpr std::uint32_t SPELL = 118;
    auto held = [](std::int16_t slot, UnitList const& brings = {})
    {
        HoldSet holds;
        HoldRules::Add(holds, slot, SPELL, brings);
        return holds;
    };
    auto judge = [](Picture const& picture, UnitList const& joins, HoldSet const& holds, bool careful = false)
    { return JudgeTarget(picture, THE_BOT, 0, joins, careful, 0, {}, holds); };

    // An equal pair, the bot's strength for a take 1.5: 1.73 together, 1.41 with one held
    double const worth = 1.5 / std::sqrt(1.0 - RESERVE);
    std::vector<Seen> const pair{Camp(1, 20.0f, 0.0f, 0.0f), Camp(2, 26.0f, 0.0f, 0.0f)};
    Picture const two = Worthy(pair, worth);
    UnitList const call = ListOf(two, {2});
    TargetAnswer const plain = judge(two, call, NO_HOLDS);
    TargetAnswer const taken = judge(two, call, held(1));
    Check(plain.ours == 1500 && plain.weight == 1732 && !plain.take && plain.reason == TargetReason::Many &&
              !plain.holds && !plain.holdSpell,
          "ax7c: an equal pair at strength 1.5 is left as many");
    Check(taken.take && taken.reason == TargetReason::None && taken.holds == 2 && taken.holdSpell == SPELL &&
              taken.weight == 1414 && taken.ours == 1500 && taken.healthLost < plain.healthLost && taken.others == 1,
          "ax7c: with a tool that fits the neighbour it is taken at 1.41, and the answer names the neighbour");
    Check(SameTarget(judge(two, call, held(0)), plain), "ax7c: the target is never held");
    Check(SameTarget(judge(two, call, held(1), true), judge(two, call, NO_HOLDS, true)),
          "ax7c: a careful bot counts no hold");
    Picture const rich = Worthy(pair, WORTH_TOP);
    Check(judge(rich, call, held(1)).take && !judge(rich, call, held(1)).holds,
          "ax7c: a fight taken without a hold names none");

    // A third that the held one's formation brings
    Picture const three = Worthy({pair[0], pair[1], Camp(3, 60.0f, 0.0f, 0.0f)}, worth);
    UnitList formation = ListOf(three, {3});
    formation.formation = UnitBit(2);
    Check(judge(three, ListOf(three, {2}), held(1)).take, "ax7c: a third that nobody calls stays out");
    Check(SameTarget(judge(three, ListOf(three, {2}), held(1, formation)), judge(three, ListOf(three, {2}), NO_HOLDS)),
          "ax7c: a third by the held one's formation: left");
    Picture const strongThree = Worthy({pair[0], pair[1], Camp(3, 60.0f, 0.0f, 0.0f)}, 2.0 / std::sqrt(1.0 - RESERVE));
    UnitList const all = ListOf(strongThree, {2, 3});
    TargetAnswer const brought = judge(strongThree, all, held(1, formation));
    Check(brought.take && brought.holds == 2 && brought.joins.size == 2 && brought.weight == 2000,
          "ax7c: of three the held one costs its kill alone, the other two act");

    // A neighbour whose own reach covers the fight joins without a call
    Picture const reach = Worthy({pair[0], Camp(2, 34.0f, 0.0f, 12.0f)}, worth);
    TargetAnswer const reached = judge(reach, UnitList{}, held(1));
    Check(!reached.take && reached.joins.size == 1 && reached.named[0].clause == JoinClause::Reach && !reached.holds,
          "ax7c: a neighbour that joins by its reach cannot be held first: left");

    // Of two that can be held the cheaper fight wins, and at one price the nearer
    std::vector<Seen> trio{pair[0], Camp(2, 28.0f, 0.0f, 0.0f), Camp(3, 24.0f, 0.0f, 0.0f)};
    HoldSet both = held(1);
    HoldRules::Add(both, 2, SPELL + 1, {});
    Picture const equal = Worthy(trio, 2.0 / std::sqrt(1.0 - RESERVE));
    TargetAnswer const nearer = judge(equal, ListOf(equal, {2, 3}), both);
    trio[1].levelDiff = 1;
    Picture const unequal = Worthy(trio, 3.0 / std::sqrt(1.0 - RESERVE) * 0.8);
    TargetAnswer const cheaper = judge(unequal, ListOf(unequal, {2, 3}), both);
    Check(nearer.take && nearer.holds == 3 && nearer.holdSpell == SPELL + 1, "ax7c: at one price the nearer is held");
    Check(cheaper.take && cheaper.holds == 2 && cheaper.holdSpell == SPELL, "ax7c: the cheaper fight wins");

    // A mate beside the bot
    Picture const mate =
        Worthy({pair[0], pair[1], Camp(3, 26.0f, 2.0f, 0.0f), Camp(4, 26.0f, 4.0f, 0.0f), Friend(9, Kind::Group, 2.0f)},
               worth);
    UnitList const many = ListOf(mate, {2, 3, 4});
    TargetAnswer const withMate = judge(mate, many, held(1));
    Check(withMate.mates == 1 && SameTarget(withMate, judge(mate, many, NO_HOLDS)), "ax7c: no hold beside a mate");

    // Over random fights, against a reckoning of its own: each hold's price is the price of those that act and the held
    // one's kill, the answer is the cheapest that is taken, else the plain one
    constexpr std::uint32_t seed = 70712;
    Generator generator{seed};
    std::uint64_t guid = 1000;
    int unchanged = 0;
    int bounds = 0;
    int wrong = 0;
    int holdsTaken = 0;
    int broughtTaken = 0;
    int left = 0;
    int cases = 0;
    for (; cases < INVARIANT_CASES; ++cases)
    {
        FightCase c = RandomFight(generator, guid);
        c.worth = generator.Range(1.25f, 4.0f);
        // Most fights small, without an ally and with free enemies about the target: of the others few turn on a hold
        if (generator.Next() % 4)
        {
            c.botHealth = generator.Range(60.0f, 100.0f);
            Seen aim;
            for (Seen const& unit : c.units)
                if (unit.guid == c.target)
                    aim = unit;
            std::size_t const most = 2 + generator.Next() % 4;
            std::size_t kept = 1;
            std::erase_if(c.units, [&](Seen const& unit)
                          { return unit.guid != c.target && (unit.side == Side::Ally || ++kept > most); });
            for (Seen& unit : c.units)
            {
                unit.reachYards = generator.Next() % 4 ? 0.0f : unit.reachYards;
                if (unit.guid == c.target)
                    continue;
                unit.busy = unit.busy == Busy::Fighting ? Busy::Idle : unit.busy;
                unit.fightsGuid = 0;
                unit.x = aim.x + generator.Range(-14.0f, 14.0f);
                unit.y = aim.y + generator.Range(-14.0f, 14.0f);
            }
            // The bot a little too weak for the fight as it stands
            double const share = c.botHealth / 100.0 - RESERVE;
            c.worth = c.Target().weight / 1000.0 * generator.Range(0.7f, 1.0f) / std::sqrt(share);
        }
        Picture const picture = c.Built();
        std::int16_t const slot = SlotOf(picture, c.target);
        bool const careful = generator.Next() % 8 == 0;
        UnitList const joins = CallOf(picture, slot);
        HoldSet holds;
        for (std::int16_t i = 0; i < picture.count; ++i)
        {
            if (generator.Next() % 2)
                continue;
            UnitList brings;
            for (std::int16_t k = 0; k < picture.count; ++k)
                if (picture.units[k].side == Side::Enemy && generator.Next() % 6 == 0)
                {
                    brings.refs[brings.size++] = k;
                    if (generator.Next() % 2)
                        brings.formation |= UnitBit(static_cast<std::size_t>(k));
                }
            HoldRules::Add(holds, i, 1 + static_cast<std::uint32_t>(i), brings);
        }
        TargetAnswer const before = JudgeTarget(picture, THE_BOT, slot, joins, careful);
        TargetAnswer const after = JudgeTarget(picture, THE_BOT, slot, joins, careful, 0, {}, holds);
        unchanged += !SameTarget(before, JudgeTarget(picture, THE_BOT, slot, joins, careful, 0, {}, HoldSet{}));

        UnitList plainJoined;
        std::array<JoinClause, PICTURE_SIZE> clauses{};
        AsTaken(picture, THE_BOT, slot, joins, plainJoined, 0, clauses.data());
        bool const may = !before.take && before.reason == TargetReason::Many && !careful && !before.mates &&
                         picture.units[slot].type == UnitType::Creature;
        double cheapest = 0.0;
        bool found = false;
        for (std::size_t h = 0; may && h < holds.count; ++h)
        {
            Hold const& hold = holds.list[h];
            bool called = false;
            for (std::uint8_t i = 0; i < plainJoined.size; ++i)
                called = called || (plainJoined.refs[i] == hold.slot &&
                                    (clauses[i] == JoinClause::Call || clauses[i] == JoinClause::Formation));
            if (!called)
                continue;
            UnitList more = joins;
            for (std::int16_t k = 0; k < picture.count; ++k)
                if ((hold.brings & UnitBit(static_cast<std::size_t>(k))) &&
                    std::find(more.refs.begin(), more.refs.begin() + more.size, k) == more.refs.begin() + more.size)
                    more.refs[more.size++] = k;
            UnitList joined;
            Picture const fight = AsTaken(picture, THE_BOT, slot, more, joined);
            Sides const sides = SidesAround(fight, THE_BOT);
            UnitList acting;
            for (std::uint8_t i = 0; i < sides.against.size; ++i)
                if (sides.against.refs[i] != hold.slot)
                    acting.refs[acting.size++] = sides.against.refs[i];
            double const kill = StrengthAt(picture, hold.slot);
            double const price = std::hypot(static_cast<double>(PriceOf(fight, acting)), kill);
            bool ally = false;
            for (std::uint8_t i = 0; i < sides.beside.size; ++i)
                ally = ally || picture.units[sides.beside.refs[i]].ownerGuid != BOT;
            if (ally || price > before.ours + 2.0)
                continue;
            if (price > before.ours - 2.0)
            {
                // At the bar the two roundings may differ: the case decides nothing
                found = after.take;
                cheapest = after.weight;
                break;
            }
            if (!found || price < cheapest)
                cheapest = price;
            found = true;
        }
        wrong += found ? !after.take || std::fabs(cheapest - after.weight) > 2.0 : !SameTarget(before, after);
        if (!after.holds)
        {
            left += !after.take;
            continue;
        }
        ++holdsTaken;
        std::int16_t const heldSlot = SlotOf(picture, after.holds);
        broughtTaken += after.joins.size > before.joins.size;
        bounds += heldSlot < 0 || heldSlot == slot || after.holdSpell != 1u + static_cast<std::uint32_t>(heldSlot) ||
                  after.weight >= before.weight || after.weight < StrengthAt(picture, slot) ||
                  after.healthLost > before.healthLost || after.ours != before.ours || !after.take || before.take ||
                  after.joins.size < before.joins.size;
    }
    std::printf(
        "ax7c: %d fights, %d taken with a hold (%d where it brings more), %d left; changed without a tool %d, "
        "out of bounds %d, not the cheapest %d (seed %u)\n",
        cases, holdsTaken, broughtTaken, left, unchanged, bounds, wrong, seed);
    Check(holdsTaken >= 500 && broughtTaken >= 25, "ax7c: enough random fights are taken with a hold");
    Check(!unchanged, "ax7c: without a tool the answer is today's");
    Check(!bounds, "ax7c: never cheaper than the target alone, never dearer than without, never the target");
    Check(!wrong, "ax7c: the cheapest fight with exactly one held, who it brings acting; else the plain answer");
}

void TestAs65()
{
    // The bot at 0 0, the target 30 yd away; a camp of two 14 yd beyond it (outside the 10 yd call), reach 12
    Picture const camp =
        Linked({Camp(101, 30.0f, 0.0f, 12.0f), Camp(102, 44.0f, 0.0f, 12.0f), Camp(103, 44.0f, 4.0f, 12.0f)});
    TargetAnswer const left = JudgeTarget(camp, THE_BOT, SlotOf(camp, 101), CallOf(camp, SlotOf(camp, 101)));
    Check(CallOf(camp, SlotOf(camp, 101)).size == 0 && !left.take && left.reason == TargetReason::Many &&
              left.joins.size == 2,
          "as65: a camp whose reach and margin cover the target's place joins, and the target is left");
    Picture const far =
        Linked({Camp(101, 30.0f, 0.0f, 12.0f), Camp(102, 45.5f, 0.0f, 12.0f), Camp(103, 45.5f, 4.0f, 12.0f)});
    Check(JudgeTarget(far, THE_BOT, SlotOf(far, 101), CallOf(far, SlotOf(far, 101))).take,
          "as65: a camp beyond its reach and the margin (15.5 yd, 12 + 3) is no part of the fight");

    // The blocked walk: two targets passed over in one order or status, the third ends it; a place ends it at once
    std::uint8_t passes = 0;
    bool const first = PassesBlocked(true, passes);
    bool const second = PassesBlocked(true, passes);
    bool const third = PassesBlocked(true, passes);
    Check(first && second && !third && passes == WAY_BLOCKED_PASSES,
          "as65: two blocked target walks pass their targets over, the third ends the order");
    std::uint8_t place = 0;
    Check(!PassesBlocked(false, place) && place == 0, "as65: a blocked walk to a place ends it at once");
    std::uint8_t full = 255;
    Check(!PassesBlocked(true, full) && full == 255, "as65: the count never wraps");
}

// AT4b: the price before AT4a against AT4a's on fights with two or more enemies of two labs' world logs
// (aw-fights-multi.tsv: HUB tools/awareness/boundary.js --multi-tsv). Each fight is judged from its opening health and
// worth with every enemy that entered it at its health at entry (the widest moment), each fight-judgement flight also
// at its take's health with the enemies entered by then; all act (the log holds no state). The stay end above a
// margin calls the fight survivable: 0 for the old price, AT4_MARGIN (brief AT4, assumption 10) for the new one, both
// printed at both. Fights with a player or a pet among the enemies are left out (not judged live)
constexpr double AT4_MARGIN = 0.05;

struct At4Enemy
{
    int diff = 0;
    Rank rank = Rank::Normal;
    float health = 100.0f;
    float secs = 0.0f;
};

struct At4Called
{
    int won = 0;
    int lost = 0;
    int fled = 0;  // of won and lost, those with a flight
};

FightInput At4Input(std::vector<At4Enemy> const& enemies, double worth, float health, float upTo)
{
    FightInput fight;
    fight.worth = worth;
    fight.healthPct = health;
    for (At4Enemy const& enemy : enemies)
    {
        if (enemy.secs > upTo || fight.count >= FIGHT_UNITS_MAX)
            continue;
        FightUnit& unit = fight.units[fight.count];
        unit.guid = ++fight.count;
        unit.levelDiff = static_cast<std::int16_t>(enemy.diff);
        unit.rank = enemy.rank;
        unit.healthPct = enemy.health;
    }
    return fight;
}

void TestAt4bReplay(char const* file)
{
    std::ifstream in(file);
    std::string line;
    if (!in || !std::getline(in, line))
    {
        Check(false, "AT4b replay: tests/data/aw-fights-multi.tsv is read");
        return;
    }
    std::vector<std::string> const head = Cells(line, '\t');
    std::array<char const*, 10> const names{"session", "outcome", "began",   "helped", "worth",
                                            "hp",      "take_s",  "take_hp", "end",    "enemies"};
    std::array<std::size_t, 10> col{};
    for (std::size_t k = 0; k < names.size(); ++k)
    {
        int const at = ColumnOf(head, names[k]);
        if (at < 0)
        {
            Check(false, "AT4b replay: the fixture names the columns the replay reads");
            return;
        }
        col[k] = static_cast<std::size_t>(at);
    }
    // rules: old > 0, new > margin, old > margin, new > 0
    std::array<char const*, 4> const rules{"old >0", "new >0.05", "old >0.05", "new >0"};
    std::array<bool, 4> const isNew{false, true, false, true};
    std::array<double, 4> const margins{0.0, AT4_MARGIN, AT4_MARGIN, 0.0};
    std::array<char const*, 5> const sets{"all", "alone", "helped", "intentional alone", "alone without a flight"};
    At4Called all[5];
    At4Called called[5][4];
    // flights: turned and won, turned and lost, caught, bound, died, reset, other
    std::array<char const*, 7> const ends{"turned won", "turned lost", "caught", "bound", "died", "reset", "open"};
    int flights[2][7] = {};     // [alone, helped] all judged flights
    int refused[2][4][7] = {};  // those a rule calls survivable
    int rows = 0;
    int players = 0;
    int capped = 0;
    int noLeaveRow = 0;
    int dearer = 0;  // fights the new price makes stronger than the old: never (all act)
    while (std::getline(in, line))
    {
        std::vector<std::string> const cells = Cells(line, '\t');
        if (cells.size() != head.size())
            continue;
        ++rows;
        std::vector<At4Enemy> enemies;
        bool player = false;
        for (std::string const& cell : Cells(cells[col[9]], ';'))
        {
            std::vector<std::string> const field = Cells(cell, ':');
            if (field.size() != 5)
                continue;
            At4Enemy enemy;
            enemy.diff = std::atoi(field[0].c_str());
            enemy.rank = static_cast<Rank>(std::clamp(std::atoi(field[1].c_str()), 0, 3));
            player = player || std::atoi(field[2].c_str()) != 0;
            enemy.health = static_cast<float>(std::atof(field[3].c_str()));
            enemy.secs = static_cast<float>(std::atof(field[4].c_str()));
            enemies.push_back(enemy);
        }
        if (player)
        {
            ++players;
            continue;
        }
        capped += enemies.size() > FIGHT_UNITS_MAX;
        bool const lost = cells[col[1]] == "died";
        int const helped = cells[col[3]] == "1";
        double const worth = std::atof(cells[col[4]].c_str()) / 100.0;
        float const health = static_cast<float>(std::atof(cells[col[5]].c_str()));
        float const takeSecs = static_cast<float>(std::atof(cells[col[6]].c_str()));
        float const takeHealth = static_cast<float>(std::atof(cells[col[7]].c_str()));
        bool const fled = takeSecs >= 0.0f;
        FightInput const widest = At4Input(enemies, worth, health, 1.0e9f);
        std::array<double, 2> const stay{JudgeFightSummed(widest).stayEnd, JudgeTwinned(widest).stayEnd};
        dearer += stay[1] < stay[0] - 0.005;
        std::array<bool, 5> const in_set{true, !helped, helped != 0, !helped && cells[col[2]] == "intentional",
                                         !helped && !fled};
        for (std::size_t set = 0; set < sets.size(); ++set)
        {
            if (!in_set[set])
                continue;
            ++(lost ? all[set].lost : all[set].won);
            all[set].fled += fled;
            for (std::size_t r = 0; r < rules.size(); ++r)
                if (stay[isNew[r]] > margins[r])
                {
                    ++(lost ? called[set][r].lost : called[set][r].won);
                    called[set][r].fled += fled;
                }
        }
        if (!fled)
            continue;
        if (takeHealth < 0.0f)
        {
            ++noLeaveRow;
            continue;
        }
        // A build with awareness-3 AT6b writes the ground's end `ground`, earlier builds `caught`
        std::string const how = cells[col[8]] == "ground" ? std::string("caught") : cells[col[8]];
        std::size_t const end = how == "turned"   ? (lost ? 1 : 0)
                                : how == "caught" ? 2
                                : how == "bound"  ? 3
                                : how == "died"   ? 4
                                : how == "reset"  ? 5
                                                  : 6;
        FightInput const at = At4Input(enemies, worth, takeHealth, takeSecs + 0.05f);
        std::array<double, 2> const atStay{JudgeFightSummed(at).stayEnd, JudgeTwinned(at).stayEnd};
        ++flights[helped][end];
        for (std::size_t r = 0; r < rules.size(); ++r)
            refused[helped][r][end] += atStay[isNew[r]] > margins[r];
    }
    std::printf(
        "AT4b replay: %d fights with two or more enemies, %d left out (a player or a pet), %d over %zu units, "
        "%d flights without a leave row\n",
        rows, players, capped, FIGHT_UNITS_MAX, noLeaveRow);
    for (std::size_t set = 0; set < sets.size(); ++set)
    {
        std::printf("AT4b replay %s: %d fights (%d won, %d lost, %d with a flight)\n", sets[set],
                    all[set].won + all[set].lost, all[set].won, all[set].lost, all[set].fled);
        for (std::size_t r = 0; r < rules.size(); ++r)
        {
            At4Called const& c = called[set][r];
            std::printf("AT4b replay %s, %-9s survivable %5d: won %5d, lost %4d (won %5.2f %%), with a flight %5d\n",
                        sets[set], rules[r], c.won + c.lost, c.won, c.lost, 100.0 * c.won / std::max(1, c.won + c.lost),
                        c.fled);
        }
    }
    for (int helped = 0; helped < 2; ++helped)
    {
        for (std::size_t r = 0; r <= rules.size(); ++r)
        {
            int const* const row = r ? refused[helped][r - 1] : flights[helped];
            std::printf("AT4b replay flights %s, %-20s", helped ? "helped" : "alone", r ? rules[r - 1] : "judged");
            int total = 0;
            for (std::size_t e = 0; e < ends.size(); ++e)
            {
                total += row[e];
                std::printf(" %s %d,", ends[e], row[e]);
            }
            std::printf(" all %d\n", total);
        }
    }
    Check(rows > players && flights[0][5] > 0, "AT4b replay: the fixture holds fights and flights");
    Check(dearer == 0, "AT4b replay: with every enemy acting the new price never exceeds the summed one");
}

// AT5a (§3.4, AT.2): the leave without rule (a), at a margin, and the wait for the target's kill
void ReportAt5(char const* name, int cases, int counterexamples, std::uint32_t seed)
{
    std::printf("AT5a invariant %s: %d cases, %d counterexamples (seed %u)\n", name, cases, counterexamples, seed);
    Check(cases >= INVARIANT_CASES && counterexamples == 0, name);
}

// §3.4 written out again: judged, staying forecast at or below the margin, the flight forecast to live and to end above
// staying
bool LeaveReference(FightInput const& fight, FightAnswer const& answer)
{
    FlightForecast const forecast = ForecastFlight(JudgedChasers(fight), JudgedSelf(fight), FlightTools{}, 0);
    double const leaveEnd = std::min(forecast.healthEnd, answer.ownShare * forecast.healthEnd + answer.petPart);
    return answer.scope == FightScope::Judged && fight.count > 0 && answer.stayEnd <= LEAVE_MARGIN && forecast.lives &&
           std::max(0.0, leaveEnd) > std::max(0.0, answer.stayEnd);
}

// The bot's target is one of the fight's units at or below FINISH_PCT, and no wait on a unit still in the fight has
// run for FINISH_WAIT_MS
bool FinishingReference(FightInput const& fight)
{
    for (std::uint8_t i = 0; fight.waitTarget != 0 && i < fight.count; ++i)
        if (fight.units[i].guid == fight.waitTarget && fight.waitedMs >= FINISH_WAIT_MS)
            return false;
    for (std::uint8_t i = 0; i < fight.count; ++i)
        if (fight.target != 0 && fight.units[i].guid == fight.target)
            return fight.units[i].healthPct <= FINISH_PCT;
    return false;
}

// A generated fight for the leave: half of them at low health; a target among the units (often about to die), none,
// or one outside the fight
FightInput At5Fight(Generator& generator, std::uint64_t& guid)
{
    FightInput fight = WithActing(RandomFightInput(generator, guid, 1), generator);
    if (generator.Next() % 2)
        fight.healthPct = generator.Range(1.0f, 30.0f);
    std::size_t const t = generator.Next() % fight.count;
    std::uint32_t const pick = generator.Next() % 8;
    fight.target = pick == 0 ? 0 : pick == 1 ? guid++ : fight.units[t].guid;
    if (generator.Next() % 2)
        fight.units[t].healthPct = generator.Range(1.0f, 2.0f * FINISH_PCT);
    // A wait kept from an earlier judgement: none, on a unit still in the fight, or on one gone
    std::uint32_t const kept = generator.Next() % 4;
    fight.waitTarget = kept < 2 ? 0 : kept == 2 ? fight.units[generator.Next() % fight.count].guid : guid++;
    fight.waitedMs = generator.Next() % (2 * FINISH_WAIT_MS);
    return fight;
}

void TestAt5aNamed()
{
    bool states = ActingOf(0) == Acting::Acts && !std::strcmp(Word(ActingOf(0)), "acts") &&
                  !std::strcmp(Word(FightWhy::Acts), "acts") && !std::strcmp(Word(EnemyState::SeeksHelp), "seeks-help");
    for (EnemyState flees :
         {EnemyState::Fleeing, EnemyState::FearMotion, EnemyState::TimedFlight, EnemyState::SeeksHelp})
        states = states && ActingOf(StateBit(flees)) == Acting::Flees;
    for (EnemyState holds :
         {EnemyState::Stunned, EnemyState::Confused, EnemyState::Feared, EnemyState::RootedAway, EnemyState::Hexed})
        states = states && ActingOf(StateBit(holds)) == Acting::Held &&
                 ActingOf(StateBit(holds) | StateBit(EnemyState::Fleeing)) == Acting::Held;
    Check(states, "AT5a named: each fleeing sign gives flees, each control effect held (also while fleeing)");

    // Two creatures of level, the bot's target at 5 %, the bot at 60 % and worth 1.25: staying costs 1.1 / 1.5625
    FightInput fight;
    fight.worth = 1.25;
    fight.healthPct = 60.0f;
    fight.count = 2;
    fight.units[0].guid = 1;
    fight.units[0].healthPct = 5.0f;
    fight.units[1].guid = 2;
    fight.target = 1;
    FightAnswer const waits = JudgeFight(fight);
    FightInput untargeted = fight;
    untargeted.target = 0;
    FightInput healthy = fight;
    healthy.units[0].healthPct = 15.0f;
    FightAnswer const leaves = JudgeFight(untargeted);
    std::printf("AT5a named: stay end %.4f, leave end %.4f; without the target %s\n", waits.stayEnd, waits.leaveEnd,
                Word(leaves.verdict));
    Check(std::fabs(waits.stayEnd - (0.6 - 1.1 / 1.5625)) < 1e-3 && LeaveReference(fight, waits) && waits.finishing &&
              waits.verdict == FightVerdict::Stay && !LeaveRefused(waits) && leaves.verdict == FightVerdict::Leave &&
              !leaves.finishing && !JudgeFight(healthy).finishing,
          "AT5a named: a lost fight waits for a target at 5 % (stay, `finishing`, not refused); without a target or at "
          "15 % it leaves");
    FightInput killed = fight;
    killed.units[0] = killed.units[1];
    killed.count = 1;
    killed.target = 0;
    killed.why = FightWhy::Fewer;
    FightAnswer const after = JudgeFight(killed);
    Check(!after.finishing && (after.verdict == FightVerdict::Leave) == LeaveReference(killed, after),
          "AT5a named: at the kill the wait ends: the fight with one chaser fewer is left or stayed by the rule");
    // The bound: the wait kept from the first judgement holds to FINISH_WAIT_MS, then the due leave is taken though
    // the target lives, also after it healed and fell again or on another unit about to die
    FinishWait const kept = KeptWait(FinishWait{}, fight, waits.finishing, 1000);
    FightInput late = fight;
    late.waitTarget = kept.target;
    late.waitedMs = FINISH_WAIT_MS - 1;
    bool const holds = JudgeFight(late).finishing;
    late.waitedMs = FINISH_WAIT_MS;
    FightInput switched = late;
    switched.units[1].healthPct = 5.0f;
    switched.target = 2;
    Check(kept.target == 1 && kept.sinceMs == 1000 && holds && JudgeFight(late).verdict == FightVerdict::Leave &&
              !JudgeFight(late).finishing && !JudgeFight(switched).finishing &&
              KeptWait(kept, healthy, false, 9000).sinceMs == 1000 && !KeptWait(kept, killed, false, 9000).target,
          "AT5a named: a wait ends after FINISH_WAIT_MS with the target alive; its clock stays while its unit fights");
    FightInput held = fight;
    held.units[1].acting = Acting::Held;
    Check(JudgeFight(held).still == 2u && JudgeFight(fight).still == 0u,
          "AT5a named: the answer watches the chaser that cannot act (guid 2: bit 1)");
}

void TestAt5aLeave()
{
    constexpr std::uint32_t seed = SEED + 5001;
    Generator generator;
    generator.state = seed;
    std::uint64_t guid = 5001000;

    int bad = 0;
    int leaves = 0;
    int refusals = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput const fight = At5Fight(generator, guid);
        FightAnswer const answer = JudgeFight(fight);
        bool const leave = LeaveReference(fight, answer);
        bool const finishing = FinishingReference(fight);
        bad += (answer.verdict == FightVerdict::Leave) != (leave && !finishing);
        bad += answer.finishing != (leave && finishing);
        bad += answer.verdict == FightVerdict::Leave && answer.stayEnd > LEAVE_MARGIN;
        bad += LeaveRefused(answer) != (answer.scope == FightScope::Judged && fight.count > 0 && !answer.finishing &&
                                        answer.verdict == FightVerdict::Stay && answer.stayEnd <= LEAVE_MARGIN);
        leaves += answer.verdict == FightVerdict::Leave;
        refusals += LeaveRefused(answer);
    }
    std::printf("AT5a leave-margin: %d leaves, %d refusals of %d\n", leaves, refusals, INVARIANT_CASES);
    ReportAt5(
        "leave-margin: a bot leaves exactly when staying ends at or below the margin and the flight ends better, "
        "unless its target is about to die; never while staying ends above it; a refusal is stay at or below it",
        leaves > INVARIANT_CASES / 50 && refusals > 0 ? INVARIANT_CASES : 0, bad, seed);

    bad = 0;
    int waits = 0;
    int taken = 0;
    for (int attempt = 0; waits < INVARIANT_CASES && attempt < 100 * INVARIANT_CASES; ++attempt)
    {
        // The bot's target about to die
        FightInput fight = At5Fight(generator, guid);
        std::size_t const t = generator.Next() % fight.count;
        fight.units[t].healthPct = generator.Range(1.0f, FINISH_PCT);
        fight.target = fight.units[t].guid;
        if (generator.Next() % 2)
            fight.waitTarget = 0;
        FightAnswer const answer = JudgeFight(fight);
        if (!answer.finishing)
            continue;
        ++waits;
        bad += answer.verdict != FightVerdict::Stay || !FinishingReference(fight) || LeaveRefused(answer);
        // The kill: the target leaves the units, the bot aims at none or at one not about to die
        FightInput killed = fight;
        killed.why = FightWhy::Fewer;
        killed.count = 0;
        for (std::uint8_t k = 0; k < fight.count; ++k)
            if (fight.units[k].guid != fight.target)
                killed.units[killed.count++] = fight.units[k];
        killed.target = 0;
        if (killed.count > 0 && generator.Next() % 2)
        {
            std::size_t const next = generator.Next() % killed.count;
            killed.units[next].healthPct = generator.Range(FINISH_PCT + 0.1f, 100.0f);
            killed.target = killed.units[next].guid;
        }
        FightAnswer const after = JudgeFight(killed);
        bad += after.finishing || (after.verdict == FightVerdict::Leave) != LeaveReference(killed, after);
        taken += after.verdict == FightVerdict::Leave;
    }
    std::printf("AT5a finish-wait: %d waits, %d taken at the kill\n", waits, taken);
    ReportAt5(
        "finish-wait: a leave waits only while the bot's target is one of the units at or below FINISH_PCT; judged "
        "again at that kill (one chaser fewer, no target about to die) it is taken or dropped",
        waits, bad, seed);

    // A fight judged over and over, the bot's target and the units' health changing at will, a unit now and then gone:
    // no wait is older than the bound, and a fight that loses no unit waits within one window of its first wait
    bad = 0;
    int sequences = 0;
    int bounded = 0;
    for (int attempt = 0; sequences < INVARIANT_CASES && attempt < 100 * INVARIANT_CASES; ++attempt)
    {
        // A fight that waits at its first judgement
        FightInput fight = At5Fight(generator, guid);
        std::size_t const first = generator.Next() % fight.count;
        fight.units[first].healthPct = generator.Range(1.0f, FINISH_PCT);
        fight.target = fight.units[first].guid;
        fight.waitTarget = 0;
        if (!JudgeFight(fight).finishing)
            continue;
        ++sequences;
        std::uint32_t nowMs = generator.Next();
        std::uint32_t const firstMs = nowMs;
        FinishWait wait = KeptWait(FinishWait{}, fight, true, nowMs);
        bool lostOne = false;
        for (int step = 0; step < 30; ++step)
        {
            nowMs += generator.Next() % 1500;
            if (fight.count > 1 && generator.Next() % 20 == 0)
            {
                --fight.count;
                lostOne = true;
            }
            std::size_t const t = generator.Next() % fight.count;
            fight.target = fight.units[t].guid;
            fight.units[t].healthPct = generator.Range(1.0f, 1.5f * FINISH_PCT);
            fight.waitTarget = wait.target;
            fight.waitedMs = nowMs - wait.sinceMs;
            FightAnswer const answer = JudgeFight(fight);
            wait = KeptWait(wait, fight, answer.finishing, nowMs);
            if (!answer.finishing)
                continue;
            bad += !wait.target || nowMs - wait.sinceMs >= FINISH_WAIT_MS;
            bad += !lostOne && nowMs - firstMs >= FINISH_WAIT_MS;
        }
        bounded += !lostOne && nowMs - firstMs >= FINISH_WAIT_MS;
    }
    std::printf("AT5a wait-bound: %d fights judged past the bound with no unit lost, of %d\n", bounded, sequences);
    ReportAt5("wait-bound: no finishing wait outlives FINISH_WAIT_MS, whatever the target and its health do",
              bounded > INVARIANT_CASES / 50 ? sequences : 0, bad, seed);

    bad = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightInput const fight = At5Fight(generator, guid);
        FightAnswer const answer = JudgeFight(fight);
        bad += !(answer == JudgeFight(fight)) || !(answer == JudgeFight(ShuffledFight(fight, generator)));
        bad += answer.verdict == FightVerdict::Leave && Takes(answer.ours, answer.theirs);
        for (std::uint8_t k = 0; k < fight.count; ++k)
        {
            FightUnit const& unit = fight.units[k];
            std::size_t const at = static_cast<std::size_t>(
                std::find(answer.chasers.begin(), answer.chasers.begin() + answer.chaserCount, unit.guid) -
                answer.chasers.begin());
            bad += ((answer.still >> at) & 1u) != (unit.acting != Acting::Acts ? 1u : 0u);
        }
    }
    ReportAt5(
        "no-back-and-forth: the answer is a function of the fight (any order, repeated alike); a fight left is never "
        "one the turn takes again at that moment (the margin lies below the reserve); the units watched for `acts` "
        "are exactly those that cannot act",
        INVARIANT_CASES, bad, seed);
}

// AT5a's leave over the recorded fights of two or more enemies (aw-fights-multi.tsv, as AT4b), by the count of enemies
// at the judged moment: the open (the enemies there in the first 0.05 s, the opening health), the widest (every
// enemy, the opening health) and each flight's take (the enemies by then, the take's health). The bot's target is the
// entered enemy with the lowest health (its choice for enemies of equal maximum health). A baseline, not asserted
struct At5Tally
{
    std::array<int, 2> stay{};  // [won, lost]: staying forecast above the margin
    std::array<int, 2> leave{};
    std::array<int, 2> refused{};
    std::array<int, 2> waits{};
};

void TestAt5aReplay(char const* file)
{
    std::ifstream in(file);
    std::string line;
    if (!in || !std::getline(in, line))
    {
        Check(false, "AT5a replay: tests/data/aw-fights-multi.tsv is read");
        return;
    }
    std::vector<std::string> const head = Cells(line, '\t');
    std::array<char const*, 7> const names{"outcome", "worth", "hp", "take_s", "take_hp", "enemies", "helped"};
    std::array<std::size_t, 7> col{};
    for (std::size_t k = 0; k < names.size(); ++k)
    {
        int const at = ColumnOf(head, names[k]);
        if (at < 0)
        {
            Check(false, "AT5a replay: the fixture names the columns the replay reads");
            return;
        }
        col[k] = static_cast<std::size_t>(at);
    }
    std::array<char const*, 3> const moments{"open", "widest", "take"};
    At5Tally tally[3][3];  // [moment][enemies 1, 2, 3+]
    int fights = 0;
    while (std::getline(in, line))
    {
        std::vector<std::string> const cells = Cells(line, '\t');
        if (cells.size() != head.size() || cells[col[6]] == "1")
            continue;
        std::vector<At4Enemy> enemies;
        bool player = false;
        for (std::string const& cell : Cells(cells[col[5]], ';'))
        {
            std::vector<std::string> const field = Cells(cell, ':');
            if (field.size() != 5)
                continue;
            At4Enemy enemy;
            enemy.diff = std::atoi(field[0].c_str());
            enemy.rank = static_cast<Rank>(std::clamp(std::atoi(field[1].c_str()), 0, 3));
            player = player || std::atoi(field[2].c_str()) != 0;
            enemy.health = static_cast<float>(std::atof(field[3].c_str()));
            enemy.secs = static_cast<float>(std::atof(field[4].c_str()));
            enemies.push_back(enemy);
        }
        if (player || enemies.empty())
            continue;
        ++fights;
        int const lost = cells[col[0]] == "died";
        double const worth = std::atof(cells[col[1]].c_str()) / 100.0;
        float const health = static_cast<float>(std::atof(cells[col[2]].c_str()));
        float const takeSecs = static_cast<float>(std::atof(cells[col[3]].c_str()));
        float const takeHealth = static_cast<float>(std::atof(cells[col[4]].c_str()));
        for (std::size_t m = 0; m < moments.size(); ++m)
        {
            if (m == 2 && (takeSecs < 0.0f || takeHealth < 0.0f))
                continue;
            FightInput fight = m == 0   ? At4Input(enemies, worth, health, 0.05f)
                               : m == 1 ? At4Input(enemies, worth, health, 1.0e9f)
                                        : At4Input(enemies, worth, takeHealth, takeSecs + 0.05f);
            if (fight.count == 0)
                continue;
            std::uint8_t lowest = 0;
            for (std::uint8_t k = 1; k < fight.count; ++k)
                if (fight.units[k].healthPct < fight.units[lowest].healthPct)
                    lowest = k;
            fight.target = fight.units[lowest].guid;
            FightAnswer const answer = JudgeTwinned(fight);
            At5Tally& t = tally[m][std::min<std::size_t>(fight.count, 3) - 1];
            std::array<int, 2>& bin = answer.verdict == FightVerdict::Leave ? t.leave
                                      : answer.finishing                    ? t.waits
                                      : LeaveRefused(answer)                ? t.refused
                                                                            : t.stay;
            ++bin[lost];
        }
    }
    std::printf("AT5a replay: %d fights alone with two or more enemies (margin %.2f, finishing at %.0f %%)\n", fights,
                LEAVE_MARGIN, FINISH_PCT);
    for (std::size_t m = 0; m < moments.size(); ++m)
        for (std::size_t n = 0; n < 3; ++n)
        {
            At5Tally const& t = tally[m][n];
            int const stays = t.stay[0] + t.stay[1];
            std::printf(
                "AT5a replay %-6s %s: stay %5d (lost %4d, won %5.2f %%), leave %5d (lost %4d), refused %5d (lost %4d), "
                "waits %3d (lost %3d)\n",
                moments[m],
                n == 0   ? "1 enemy "
                : n == 1 ? "2       "
                         : "3+      ",
                stays, t.stay[1], 100.0 * t.stay[0] / std::max(1, stays), t.leave[0] + t.leave[1], t.leave[1],
                t.refused[0] + t.refused[1], t.refused[1], t.waits[0] + t.waits[1], t.waits[1]);
        }
    Check(fights > 0, "AT5a replay: the fixture holds fights alone");
}

bool Holds(UnitList const& list, std::int16_t ref)
{
    for (std::uint8_t i = 0; i < list.size; ++i)
        if (list.refs[i] == ref)
            return true;
    return false;
}

// AT6a (AT.9): the escorted target of the Brackwell Pumpkin Patch as named: a leader 2 levels above a bot of worth
// 2.0 at full health (1.44 against 1.63), its two escorts of the bot's level 3 and 4 yd from it, all three neutral,
// the formation's groupAI 515 (both assist bits and follow)
void TestAt6aNamed()
{
    auto creature = [](std::uint64_t guid, std::uint32_t entry, std::int16_t levelDiff, float x, float y)
    {
        Seen unit;
        unit.guid = guid;
        unit.entry = entry;
        unit.side = Side::Neither;
        unit.type = UnitType::Creature;
        unit.levelDiff = levelDiff;
        unit.x = x;
        unit.y = y;
        return unit;
    };
    auto patch = [&](float escortYards)
    {
        Picture picture = Linked({creature(101, 330, 2, 30.0f, 0.0f), creature(102, 390, 0, 30.0f + escortYards, 0.0f),
                                  creature(103, 390, 0, 30.0f, escortYards)});
        picture.self.worth = 2.0;
        return picture;
    };
    auto joined = [](Picture const& picture, std::uint64_t target, std::vector<std::uint64_t> const& members,
                     std::uint16_t groupAI, bool leads)
    {
        std::int16_t const slot = SlotOf(picture, target);
        UnitList joins = CallOf(picture, slot);
        JoinFormation(picture, slot, joins, ListOf(picture, members), groupAI, leads);
        return joins;
    };
    Picture const near = patch(3.5f);
    std::int16_t const leader = SlotOf(near, 101);
    TargetAnswer const alone = JudgeTarget(near, THE_BOT, leader, CallOf(near, leader));
    UnitList const formation = joined(near, 101, {102, 103}, 515, true);
    TargetAnswer const with = JudgeTarget(near, THE_BOT, leader, formation);
    std::printf("AT6a named: alone %s %.2f against %.2f; with the formation %s %s %.2f, joins %u (%s %u, %s %u)\n",
                alone.take ? "take" : "leave", alone.weight / 1000.0, alone.ours / 1000.0, with.take ? "take" : "leave",
                Word(with.reason), with.weight / 1000.0, static_cast<unsigned>(with.joins.size),
                Word(with.named[0].clause), with.named[0].entry, Word(with.named[1].clause), with.named[1].entry);
    Check(CallOf(near, leader).size == 0 && alone.take && !with.take && with.reason == TargetReason::Many &&
              with.joins.size == 2 && with.named[0].clause == JoinClause::Formation &&
              with.named[1].clause == JoinClause::Formation && with.named[0].entry == 390 &&
              with.named[2].clause == JoinClause::None && !std::strcmp(Word(JoinClause::Formation), "formation"),
          "AT6a named: the neutral leader alone is a take; with its two neutral escorts it is left (many), both named "
          "`formation`");
    Picture const far = patch(40.0f);
    Check(JudgeTarget(far, THE_BOT, leader, joined(far, 101, {102, 103}, 515, true)).joins.size == 2,
          "AT6a named: escorts 40 yd off join all the same");
    UnitList const follow = joined(near, 101, {102, 103}, 0x200, true);
    UnitList const memberUnderLeaderBit = joined(near, 102, {101, 103}, FORMATION_MEMBERS_ASSIST_LEADER, false);
    UnitList const memberCalls = joined(near, 102, {101, 103}, FORMATION_LEADER_ASSISTS_MEMBERS, false);
    UnitList const leaderUnderMemberBit = joined(near, 101, {102, 103}, FORMATION_LEADER_ASSISTS_MEMBERS, true);
    Check(follow.size == 0 && follow.formation == 0 && memberUnderLeaderBit.size == 0 &&
              leaderUnderMemberBit.size == 0 && memberCalls.size == 2 && Holds(memberCalls, leader),
          "AT6a named: without the assist bit of its direction no member joins; an escort attacked calls the leader "
          "and the other escort under LEADER_ASSIST_MEMBER");
    Picture busy = near;
    busy.units[static_cast<std::size_t>(SlotOf(busy, 102))].busy = Busy::Dead;
    Seen& fighting = busy.units[static_cast<std::size_t>(SlotOf(busy, 103))];
    fighting.busy = Busy::Fighting;
    fighting.fightsGuid = 99;
    Check(joined(busy, 101, {102, 103}, 515, true).size == 0, "AT6a named: a dead or a fighting escort does not join");
}

// AT6a's invariants over generated fights (AW12's generator, a quarter of the creatures made neutral): the target's
// formation members (any creatures of the picture, the target among them at times) under a random groupAI and
// direction. JoinFormation keeps the place's joiners in their order, names no unit twice, and adds and marks exactly
// the members that live and fight nobody when the rule of the direction calls; the judgement counts every marked
// member and names it `formation`; with no member or no call it answers as the place's joiners alone
void TestAt6aGenerated()
{
    constexpr std::uint32_t seed = SEED + 6001;
    Generator generator;
    generator.state = seed;
    std::uint64_t guid = 1000;
    int bad = 0;
    int called = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        FightCase c = RandomFight(generator, guid);
        // A formation is the engine's for creatures only (JoinersIn asks none for a player or a pet)
        for (Seen& unit : c.units)
            if (unit.guid == c.target)
                unit.type = UnitType::Creature;
        for (Seen& unit : c.units)
            if (unit.type == UnitType::Creature && generator.Next() % 4 == 0)
            {
                unit.side = Side::Neither;
                unit.kind = Kind::None;
            }
        Picture const picture = c.Built();
        std::int16_t const slot = SlotOf(picture, c.target);
        UnitList const call = CallOf(picture, slot);
        UnitList members;
        for (std::size_t k = 0; k < picture.count; ++k)
            if (picture.units[k].type == UnitType::Creature && generator.Next() % 3 == 0)
                members.refs[members.size++] = static_cast<std::int16_t>(k);
        std::uint16_t const groupAI = static_cast<std::uint16_t>(generator.Next() % 0x400);
        bool const leads = generator.Next() % 2 == 0;
        UnitList joins = call;
        JoinFormation(picture, slot, joins, members, groupAI, leads);
        bool const calls = FormationCalls(groupAI, leads);
        bool ok = calls == ((groupAI & (leads ? 0x001 : 0x002)) != 0) && joins.size >= call.size;
        for (std::uint8_t k = 0; k < call.size; ++k)
            ok = ok && joins.refs[k] == call.refs[k];
        std::vector<std::uint64_t> const guids = Guids(picture, joins);
        ok = ok && std::adjacent_find(guids.begin(), guids.end()) == guids.end();
        std::uint32_t expected = 0;
        for (std::uint8_t k = 0; k < members.size; ++k)
        {
            std::int16_t const ref = members.refs[k];
            Seen const& unit = picture.units[static_cast<std::size_t>(ref)];
            if (calls && ref != slot && unit.busy != Busy::Dead && !Fights(unit))
                expected |= UnitBit(static_cast<std::size_t>(ref));
        }
        ok = ok && joins.formation == expected;
        for (std::uint8_t k = 0; k < joins.size; ++k)
            ok = ok && (Holds(call, joins.refs[k]) || (expected & UnitBit(static_cast<std::size_t>(joins.refs[k]))));
        for (std::size_t k = 0; k < picture.count; ++k)
            ok = ok && (!(expected & UnitBit(k)) || Holds(joins, static_cast<std::int16_t>(k)));
        TargetAnswer const answer = JudgeTarget(picture, THE_BOT, slot, joins);
        for (std::size_t k = 0; k < picture.count; ++k)
            ok = ok && (!(expected & UnitBit(k)) || Holds(answer.joins, static_cast<std::int16_t>(k)));
        for (std::uint8_t k = 0; k < answer.joins.size && k < JOINERS_NAMED; ++k)
            ok = ok && (answer.named[k].clause == JoinClause::Formation) ==
                           ((expected & UnitBit(static_cast<std::size_t>(answer.joins.refs[k]))) != 0);
        ok = ok && answer.joins.formation == expected;
        if (expected == 0)
        {
            TargetAnswer const plain = JudgeTarget(picture, THE_BOT, slot, call);
            ok = ok && plain.take == answer.take && plain.reason == answer.reason && plain.ours == answer.ours &&
                 plain.weight == answer.weight && Guids(picture, plain.joins) == Guids(picture, answer.joins);
        }
        called += expected != 0;
        bad += !ok;
    }
    std::printf("AT6a invariant formation joins: %d cases (%d with a member joining), %d counterexamples (seed %u)\n",
                INVARIANT_CASES, called, bad, seed);
    Check(bad == 0 && called > INVARIANT_CASES / 10, "AT6a invariant: the formation joins with the target");
}

// AT6b (AT.7): the forecast is the take's gate and nothing else. Generated flights step by step at the tick's 250 ms,
// each step with a forecast's verdict drawn beside the chasers, the ground, a turn and a death; the rule under test
// gets the step and that verdict (the shipped one never reads it)
using At6bRule = FlightOutcome (*)(FlightNow const&, bool lives);

FlightOutcome At6bShipped(FlightNow const& now, bool) { return FlightNext(now); }

// The rule before AT6b: a forecast that failed after the take ended the flight (its word was `caught`)
FlightOutcome At6bForecastEnds(FlightNow const& now, bool lives)
{
    if (!now.dead && now.fighting && !now.turns && !lives)
        return FlightOutcome::Ground;
    return FlightNext(now);
}

struct At6bBroken
{
    int forecast = 0;    // a step whose end the forecast's verdict alone changes
    int plain = 0;       // a step that only a forecast could end (before the bound, no death, turn or ground) ended
    int ground = 0;      // an end at the ground where the ground allows a step, no creature fights, or the bot died
    int order = 0;       // a death not first, a turn not exactly at a turn of a fight, the bound's step not bound
    int unended = 0;     // a flight on past its bound and the quiet second
    int failedOn = 0;    // steps whose forecast failed and the flight went on (the cases' power)
    int failedNext = 0;  // of them, the next step went on too
};

At6bBroken At6bRun(At6bRule rule, std::uint32_t seed, int flights)
{
    At6bBroken broken;
    Generator steps;
    steps.state = seed;
    for (int i = 0; i < flights; ++i)
    {
        FlightNow now;
        now.takeMs = steps.Next();
        now.boundMs = 5000 + steps.Next() % 60000;
        now.foughtMs = now.takeMs;
        std::uint8_t fighting = static_cast<std::uint8_t>(1 + steps.Next() % 3);
        bool failedBefore = false;
        bool ended = false;
        for (std::uint32_t t = 0; t <= now.boundMs + FLIGHT_QUIET_MS + 250; t += 250)
        {
            if (steps.Next() % 8 == 0)
                fighting = static_cast<std::uint8_t>(steps.Next() % 4);
            now.nowMs = now.takeMs + t;
            now.fighting = fighting;
            now.noGround = steps.Next() % 40 == 0;
            now.dead = steps.Next() % 400 == 0;
            now.turns = steps.Next() % 60 == 0;
            if (now.fighting)
                now.foughtMs = now.nowMs;
            bool const lives = steps.Next() % 4 != 0;
            FlightOutcome const outcome = rule(now, lives);
            broken.forecast += rule(now, !lives) != outcome;
            bool const pastBound = now.nowMs - now.takeMs >= now.boundMs;
            bool const quiet = !now.fighting && now.nowMs - now.foughtMs < FLIGHT_QUIET_MS;
            bool const plain = !now.dead && !now.turns && !now.noGround && !pastBound && (now.fighting || quiet);
            broken.plain += plain && outcome != FlightOutcome::On;
            broken.ground += outcome == FlightOutcome::Ground && (!now.noGround || !now.fighting || now.dead);
            broken.order += (now.dead && outcome != FlightOutcome::Died) ||
                            (!now.dead && now.fighting && now.turns) != (outcome == FlightOutcome::Turned) ||
                            (now.fighting && pastBound && !now.dead && !now.turns && !now.noGround &&
                             outcome != FlightOutcome::Bound);
            if (outcome != FlightOutcome::On)
            {
                ended = true;
                break;
            }
            broken.failedNext += failedBefore && plain;
            failedBefore = !lives && plain;
            broken.failedOn += failedBefore;
        }
        broken.unended += ended ? 0 : 1;
    }
    return broken;
}

void TestAt6bGenerated()
{
    constexpr std::uint32_t seed = SEED + 6002;
    constexpr int flights = 1000;
    At6bBroken const shipped = At6bRun(&At6bShipped, seed, flights);
    At6bBroken const before = At6bRun(&At6bForecastEnds, seed, flights);
    std::printf(
        "AT6b invariant flight ends: %d flights, %d failed forecasts gone on (%d of them on at the next step); "
        "counterexamples: forecast %d, plain step %d, ground %d, order %d, unended %d (seed %u)\n",
        flights, shipped.failedOn, shipped.failedNext, shipped.forecast, shipped.plain, shipped.ground, shipped.order,
        shipped.unended, seed);
    std::printf("AT6b mutant forecast ends: forecast %d, plain step %d counterexamples\n", before.forecast,
                before.plain);
    Check(!shipped.forecast && !shipped.plain && !shipped.ground && !shipped.order && !shipped.unended &&
              shipped.failedOn > 1000 && shipped.failedNext > 500,
          "AT6b invariant: a taken flight ends by death, reset, turn, ground or bound; a failed forecast ends none, "
          "and every flight ends by its bound and the quiet second");
    Check(before.forecast > 0 && before.plain > 0, "AT6b mutant: the forecast's end after the take fails its cases");
}

// AU62a (§3.10): the picture's possible targets. The reference is written apart from the rule: a picture that left an
// enemy or a neutral out asks the grid; otherwise every unit of side
// Enemy or Neither that is neither the bot nor a critter, in the picture's order. inSight and the unit's age are not
// the rule's (the value checks sight; the stored picture's age is its caller's), so they are drawn and must not matter
struct Au62aExpect
{
    GridReason reason = GridReason::None;
    std::vector<std::uint64_t> guids;
};

Au62aExpect Au62aReference(Picture const& picture)
{
    Au62aExpect expect;
    auto const begin = picture.units.begin();
    auto const end = begin + picture.count;
    bool const capped = picture.leftOut[static_cast<std::size_t>(Side::Enemy)] != 0 ||
                        picture.leftOut[static_cast<std::size_t>(Side::Neither)] != 0;
    if (capped)
    {
        expect.reason = GridReason::Cap;
        return expect;
    }
    for (auto it = begin; it != end; ++it)
        if ((it->side == Side::Enemy || it->side == Side::Neither) && it->guid != picture.self.guid &&
            it->creatureType != 8)
            expect.guids.push_back(it->guid);
    return expect;
}

// The rule with one fault each, for the mutants: 0 none, 1 no cap, 2 an ally's leftOut caps, 3 players of
// the other sides left out, 4 an ally player kept, 5 allies kept, 6 the bot kept, 7 critters kept, 8 the order reversed
CandidateList Au62aMutant(Picture const& picture, int mutant)
{
    CandidateList list;
    std::uint32_t outside = picture.leftOut[static_cast<std::size_t>(Side::Enemy)] +
                            picture.leftOut[static_cast<std::size_t>(Side::Neither)];
    if (mutant == 2)
        outside += picture.leftOut[static_cast<std::size_t>(Side::Ally)];
    if (mutant != 1 && outside > 0)
    {
        list.askGrid = GridReason::Cap;
        return list;
    }
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        bool const player = unit.type == UnitType::Player;
        if (mutant == 3 && player)
            continue;
        if ((unit.side == Side::Ally && mutant != 5 && !(mutant == 4 && player)) ||
            (unit.guid == picture.self.guid && mutant != 6) || (unit.creatureType == CRITTER_TYPE && mutant != 7))
            continue;
        list.slots[list.count++] = static_cast<std::uint8_t>(i);
    }
    if (mutant == 8)
        std::reverse(list.slots.begin(), list.slots.begin() + list.count);
    return list;
}

// The list's answer as the reference states it: the reason, and the slots' guids in their order
bool Au62aMatches(Picture const& picture, CandidateList const& list, Au62aExpect const& expect)
{
    if (list.askGrid != expect.reason || list.count != expect.guids.size())
        return false;
    for (std::size_t i = 0; i < list.count; ++i)
        if (list.slots[i] >= picture.count || picture.units[list.slots[i]].guid != expect.guids[i])
            return false;
    return true;
}

// A generated picture: counts around 0, 31, 32 and a full array that left units out (33 and more), mixed sides,
// types, creature types, sight and age; now and then a unit with the bot's own guid
Picture Au62aDraw(Generator& generator)
{
    Picture picture;
    picture.self.guid = 0x9000;
    std::uint32_t const shape = generator.Next() % 6;
    std::size_t count = 0;
    if (shape == 0)
        count = 0;
    else if (shape == 1)
        count = 31;
    else if (shape == 2 || shape == 3)
        count = PICTURE_SIZE;
    else
        count = 1 + generator.Next() % 30;
    for (std::size_t i = 0; i < count; ++i)
    {
        Seen& unit = picture.units[i];
        unit.guid = generator.Next() % 40 == 0 ? picture.self.guid : 0x100 + i;
        unit.side = static_cast<Side>(generator.Next() % 3);
        std::uint32_t const type = generator.Next() % 40;
        unit.type = type == 0 ? UnitType::Player : (type < 4 ? UnitType::Pet : UnitType::Creature);
        constexpr std::uint32_t TYPES[] = {0, 1, 2, 7, 8, 10, 12};
        unit.creatureType = TYPES[generator.Next() % 7];
        unit.inSight = generator.Next() % 2 == 0;
        unit.ageSeconds = generator.Range(0.0f, 3.0f);
    }
    picture.count = static_cast<std::uint8_t>(count);
    // A full array (shape 3 always, shape 2 never) left units out of one side, two sides or none
    if (shape == 3)
    {
        std::uint32_t const out = generator.Next() % 5;
        if (out < 3)
            picture.leftOut[out] = static_cast<std::uint16_t>(1 + generator.Next() % 20);
        else if (out == 3)
        {
            picture.leftOut[static_cast<std::size_t>(Side::Ally)] = 4;
            picture.leftOut[static_cast<std::size_t>(Side::Neither)] = 1;
        }
    }
    return picture;
}

void TestAu62aCandidates()
{
    // Named: an empty picture asks nothing and lists nothing; a full array that left only allies out is still whole
    Picture empty;
    CandidateList const none = Candidates(empty);
    Check(none.askGrid == GridReason::None && none.count == 0, "AU62a: an empty picture lists nothing, asks no grid");
    Picture full;
    full.self.guid = 1;
    for (std::size_t i = 0; i < PICTURE_SIZE; ++i)
    {
        full.units[i].guid = 0x100 + i;
        full.units[i].side = i % 2 ? Side::Enemy : Side::Ally;
    }
    full.count = PICTURE_SIZE;
    full.leftOut[static_cast<std::size_t>(Side::Ally)] = 7;
    CandidateList const whole = Candidates(full);
    Check(whole.askGrid == GridReason::None && whole.count == PICTURE_SIZE / 2 && whole.slots[0] == 1,
          "AU62a: a full array that left only allies out lists its enemies, in order");
    full.leftOut[static_cast<std::size_t>(Side::Neither)] = 1;
    Check(Candidates(full).askGrid == GridReason::Cap && Candidates(full).count == 0,
          "AU62a: a neutral left out asks the grid (cap), with no list");
    full.leftOut[static_cast<std::size_t>(Side::Neither)] = 0;
    full.leftOut[static_cast<std::size_t>(Side::Enemy)] = 1;
    Check(Candidates(full).askGrid == GridReason::Cap, "AU62a: an enemy left out asks the grid (cap)");
    // Players: an ally player changes nothing, a player of side Enemy or Neither is listed (VW3), as a pet is
    Picture players;
    players.self.guid = 1;
    players.count = 3;
    players.units[0] = Seen{.guid = 2, .type = UnitType::Player, .side = Side::Ally};
    players.units[1] = Seen{.guid = 3, .type = UnitType::Pet, .side = Side::Enemy};
    players.units[2] = Seen{.guid = 4, .type = UnitType::Creature, .side = Side::Neither, .creatureType = 8};
    CandidateList const pets = Candidates(players);
    Check(pets.askGrid == GridReason::None && pets.count == 1 && pets.slots[0] == 1,
          "AU62a: an ally player asks no grid; an enemy pet is listed, a neutral critter is not");
    players.units[0].side = Side::Neither;
    Check(Candidates(players).askGrid == GridReason::None && Candidates(players).count == 2,
          "AU62a: a neutral player is listed");
    players.units[0].side = Side::Enemy;
    Check(Candidates(players).count == 2 && Candidates(players).slots[0] == 0, "AU62a: an enemy player is listed");
    // Generated: the rule equals the reference; the shapes the plan names are all met
    Generator generator;
    generator.state = SEED ^ 0x62A;
    int wrong = 0;
    int unordered = 0;
    std::array<int, static_cast<std::size_t>(GridReason::Count)> reasons{};
    int empties = 0;
    int thirtyOnes = 0;
    int fulls = 0;
    int listed = 0;
    int playersListed = 0;
    for (int i = 0; i < 4000; ++i)
    {
        Picture const picture = Au62aDraw(generator);
        CandidateList const list = Candidates(picture);
        wrong += Au62aMatches(picture, list, Au62aReference(picture)) ? 0 : 1;
        for (std::size_t j = 1; j < list.count; ++j)
            unordered += list.slots[j - 1] < list.slots[j] ? 0 : 1;
        ++reasons[static_cast<std::size_t>(list.askGrid)];
        empties += picture.count == 0 ? 1 : 0;
        thirtyOnes += picture.count == 31 ? 1 : 0;
        fulls += picture.count == PICTURE_SIZE ? 1 : 0;
        listed += list.count;
        for (std::size_t j = 0; j < list.count; ++j)
            playersListed += picture.units[list.slots[j]].type == UnitType::Player ? 1 : 0;
    }
    std::printf(
        "AU62a candidates: 4000 generated pictures (%d empty, %d of 31, %d full), %d answered with %d units, "
        "%d cap, %d players listed; %d differ from the reference, %d out of order\n",
        empties, thirtyOnes, fulls, reasons[0], listed, reasons[1], playersListed, wrong, unordered);
    Check(!wrong && !unordered, "AU62a: generated, the list equals the reference filter, in the picture's order");
    Check(empties > 100 && thirtyOnes > 100 && fulls > 500 && reasons[0] > 1000 && reasons[1] > 200 &&
              playersListed > 200,
          "AU62a: generated, empty, 31 and full pictures, answers, caps and players all reached");
}

void TestAu62aMutants()
{
    char const* const names[] = {
        "none",        "no cap",       "an ally's leftOut caps", "no players",    "an ally player kept",
        "allies kept", "the bot kept", "critters kept",          "order reversed"};
    std::array<int, 9> broken{};
    Generator generator;
    generator.state = SEED ^ 0x62B;
    for (int i = 0; i < 4000; ++i)
    {
        Picture const picture = Au62aDraw(generator);
        Au62aExpect const expect = Au62aReference(picture);
        for (int mutant = 0; mutant < 9; ++mutant)
            broken[mutant] += Au62aMatches(picture, Au62aMutant(picture, mutant), expect) ? 0 : 1;
    }
    std::printf("AU62a mutants (counterexamples of 4000):");
    for (int mutant = 0; mutant < 9; ++mutant)
        std::printf(" %s %d%s", names[mutant], broken[mutant], mutant < 8 ? "," : "\n");
    Check(broken[0] == 0, "AU62a mutant harness: the unbroken copy equals the reference");
    for (int mutant = 1; mutant < 9; ++mutant)
        Check(broken[mutant] > 0, names[mutant]);
}

// --- World PvP WP61: the ghost beside enemy players it keeps away from ---

namespace
{
// A flagged player the bot keeps away from (WorldPvp::MarkThreats gives it the reach)
Seen Threat(std::uint64_t guid, float x, float y, float reach)
{
    Seen unit = Hostile(guid, x, y);
    unit.type = UnitType::Player;
    unit.reachYards = reach;
    unit.pvpFlagged = true;
    return unit;
}

struct GhostRun
{
    DeadStep last;  // the rise or the healer's step that ended it; else the last step
    std::uint32_t atSeconds = 0;
    float x = 0.0f;  // where the ghost stood then
    float y = 0.0f;
    std::uint32_t turns = 0;  // how often a wait became a walk
};

// A ghost at its corpse (0 0) looks once a second as Awareness::NextOfDead does, over what `scene(second)` shows it,
// and walks 7 yd a second to the point the rule names
template <typename Scene>
GhostRun RunGhost(Scene&& scene, DeadFacts base = {}, std::uint32_t seconds = 590)
{
    std::array<Spot, CANDIDATES_MAX> spots{};
    std::size_t const n = RingSpots(0.0f, 0.0f, RISE_YARDS - ARRIVE_YARDS, spots.data(), spots.size());
    auto const walkable = [](std::size_t, bool) { return WalkAnswer{Walk::Yes, false, 0.0f}; };
    GhostRun run;
    SafePoint kept;
    std::uint32_t keptMs = 0;
    std::uint32_t clockMs = 0;
    bool looked = false;
    for (std::uint32_t second = 0; second < seconds; ++second)
    {
        std::uint32_t const nowMs = 1000 + second * 1000;
        Picture picture = Pictured(scene(second));
        picture.self.x = run.x;
        picture.self.y = run.y;
        DeadFacts facts = base;
        facts.ghostSeconds = second;
        facts.corpseYards = PlanarDistance(run.x, run.y, 0.0f, 0.0f);
        facts.reclaimHere = facts.corpseYards <= 39.0f;
        facts.own = JudgePoint(picture, run.x, run.y);
        SafePoint const searched = FindSafePoint(picture, run.x, run.y, spots.data(), n, walkable);
        bool const afterWait = clockMs && (nowMs - clockMs) / 1000 >= UNCLEAR_WAIT_SECONDS;
        looked = LooksAround(looked, searched, kept.found, facts.corpseYards);
        facts.lookedAround = looked;
        if (kept.found)
            kept.answer = JudgePoint(picture, kept.x, kept.y);
        kept = KeepPoint(kept, keptMs, searched, nowMs, afterWait, facts.worth);
        clockMs = UnclearStart(clockMs, kept, nowMs);
        facts.unclearSeconds = clockMs ? (nowMs - clockMs) / 1000 : 0;
        facts.winnerRises = WinnerRises(searched, afterWait, facts.worth);
        facts.best = kept;
        facts.atBest = AtBest(kept, run.x, run.y);
        DeadStep const step = NextOfDead(facts);
        run.turns += step.act == DeadAct::WalkPoint && run.last.act == DeadAct::Wait;
        run.last = step;
        run.atSeconds = second;
        if (step.act == DeadAct::Rise || HealerWay(step.act) || Revives(step.act))
            break;
        bool const toPoint = step.act == DeadAct::WalkPoint;
        if (!toPoint && step.act != DeadAct::WalkCorpse)
            continue;
        float const toX = toPoint ? kept.x : 0.0f;
        float const toY = toPoint ? kept.y : 0.0f;
        float const yards = PlanarDistance(run.x, run.y, toX, toY);
        float const share = yards > 7.0f ? 7.0f / yards : 1.0f;
        run.x += (toX - run.x) * share;
        run.y += (toY - run.y) * share;
    }
    return run;
}

void TestGhostBesidePlayers()
{
    constexpr float FLAGGED = 40.0f;
    constexpr float UNFLAGGED = 25.0f;
    using Units = std::vector<Seen>;
    auto const camper = [](std::uint32_t) { return Units{Threat(401, 5.0f, 0.0f, FLAGGED)}; };

    // A camper at the corpse: the ghost waits its own flag out, then rises at the far side
    GhostRun run =
        RunGhost([](std::uint32_t s) { return Units{Threat(401, 5.0f, 0.0f, s < 305 ? FLAGGED : UNFLAGGED)}; });
    Check(run.last == DeadStep{DeadAct::Rise, DeadReason::Clear} && run.atSeconds >= 305 && run.atSeconds < 325 &&
              PlanarDistance(run.x, run.y, 5.0f, 0.0f) > UNFLAGGED + POINT_MARGIN_YARDS && run.turns <= 1,
          "ghost: beside a camper it waits its flag out and rises out of the shorter reach");
    // The flag cannot go (enemy ground): the healer after the longer wait, by the camper's name
    run = RunGhost(camper);
    Check(run.last == DeadStep{DeadAct::WalkGrave, DeadReason::CorpseCamped} && run.atSeconds == PLAYER_WAIT_SECONDS,
          "ghost: a camper it cannot get away from: the healer after the player's wait");
    DeadFacts shortWait;
    shortWait.playerWaitSeconds = PLAYER_WAIT_SECONDS / PLAYER_WAIT_SHORT;
    run = RunGhost(camper, shortWait);
    Check(run.last == DeadStep{DeadAct::WalkGrave, DeadReason::CorpseCamped} && run.atSeconds == UNCLEAR_WAIT_SECONDS,
          "ghost: a test's shorter wait ends no sooner than a creature's");
    // A threat 30 yd off, the own flag down: no wait
    run = RunGhost([](std::uint32_t) { return Units{Threat(401, 30.0f, 0.0f, UNFLAGGED)}; });
    Check(run.last == DeadStep{DeadAct::Rise, DeadReason::Clear} && run.atSeconds < 10 &&
              PlanarDistance(run.x, run.y, 30.0f, 0.0f) > UNFLAGGED + POINT_MARGIN_YARDS,
          "ghost: a threat at the edge: it rises out of its reach at once");
    // A player without a reach (unflagged, or one the bot would fight)
    run = RunGhost([](std::uint32_t) { return Units{Threat(401, 5.0f, 0.0f, 0.0f)}; });
    Check(run.last == DeadStep{DeadAct::Rise, DeadReason::Clear} && run.atSeconds == 0,
          "ghost: a player it does not keep away from holds nothing");
    // Several threats: together they cover every side, though each alone would leave one
    run = RunGhost(
        [](std::uint32_t s)
        {
            Units units{Threat(401, 20.0f, 0.0f, UNFLAGGED)};
            if (s < 60)
                for (float const y : {-18.0f, 18.0f})
                    units.push_back(Threat(y < 0.0f ? 402 : 403, -14.0f, y, UNFLAGGED));
            return units;
        });
    Check(run.last == DeadStep{DeadAct::Rise, DeadReason::Clear} && run.atSeconds >= 60 && run.atSeconds < 80 &&
              PlanarDistance(run.x, run.y, 20.0f, 0.0f) > UNFLAGGED + POINT_MARGIN_YARDS,
          "ghost: threats on every side hold it until one side is free");
    // The camper goes
    run = RunGhost([](std::uint32_t s) { return s < 100 ? Units{Threat(401, 5.0f, 0.0f, FLAGGED)} : Units{}; });
    Check(run.last == DeadStep{DeadAct::Rise, DeadReason::Clear} && run.atSeconds >= 100 && run.atSeconds < 105,
          "ghost: the camper gone, it rises");
    // One that walks to and fro over the corpse does not chase the ghost about, and the wait ends
    run = RunGhost([](std::uint32_t s)
                   { return Units{Threat(401, 30.0f * std::sin(static_cast<float>(s) / 5.0f), 0.0f, FLAGGED)}; });
    Check((run.last.act == DeadAct::Rise || run.last == DeadStep{DeadAct::WalkGrave, DeadReason::CorpseCamped}) &&
              run.atSeconds <= PLAYER_WAIT_SECONDS && run.turns <= run.atSeconds / POINT_HOLD_SECONDS + 1,
          "ghost: a camper on the move does not chase it to and fro");
    // Players on three sides, a weak creature on the fourth: it rises beside the creature
    run = RunGhost(
        [](std::uint32_t)
        {
            Seen weak = Hostile(501, -30.0f, 0.0f);
            weak.reachYards = 14.0f;
            weak.levelDiff = -5;
            return Units{Threat(401, 12.0f, 0.0f, UNFLAGGED), Threat(402, -10.0f, 25.0f, UNFLAGGED),
                         Threat(403, -10.0f, -25.0f, UNFLAGGED), weak};
        });
    Check(run.last == DeadStep{DeadAct::Rise, DeadReason::ReachedOne} && run.atSeconds >= UNCLEAR_WAIT_SECONDS &&
              run.atSeconds < 60 && run.x < 0.0f,
          "ghost: beside one weak creature rather than in a player's reach");
    // A creature alone is as before: 30 s, then the healer, by the old name; also with a player beside it whose going
    // would free no point
    for (bool const player : {false, true})
    {
        run = RunGhost(
            [player](std::uint32_t)
            {
                Seen elite = Hostile(501, 0.0f, 0.0f);
                elite.reachYards = 45.0f;
                elite.rank = Rank::Elite;
                Units units{elite};
                if (player)
                    units.push_back(Threat(401, 5.0f, 0.0f, UNFLAGGED));
                return units;
            });
        Check(
            run.last == DeadStep{DeadAct::WalkGrave, DeadReason::NoClearPoint} && run.atSeconds == UNCLEAR_WAIT_SECONDS,
            "ghost: a creature's wait and its end stay as they were");
    }
    // The closed ways: no healer at the grave, or its ground deadly
    DeadFacts closed;
    closed.graveWithoutHealer = true;
    run = RunGhost(camper, closed);
    Check(run.last == DeadStep{DeadAct::Wait, DeadReason::NoHealer}, "ghost: without a healer it waits for the bound");
    closed = DeadFacts{};
    closed.graveGround = Ground::Deadly;
    run = RunGhost(camper, closed);
    Check(run.last == DeadStep{DeadAct::WalkGrave, DeadReason::GraveDanger} && run.atSeconds == PLAYER_WAIT_SECONDS,
          "ghost: a deadly grave: the player's wait, then the healer, never the body beside the player");

    PointAnswer beside = OneTakeable();
    Check(SurvivesAtRise(beside, WORTH_START) && TakeableAtRise(beside, WORTH_START), "ghost: one creature holds");
    beside.players = 1;
    Check(!SurvivesAtRise(beside, WORTH_TOP) && !TakeableAtRise(beside, WORTH_TOP) && !RisesAt(beside, true, WORTH_TOP),
          "ghost: with a player among those that reach it, nothing holds");

    // P25 Over any facts no rise in a player's reach: not beside the leader, not at the point
    Generator generator(SEED);
    int counterexamples = 0;
    int rises = 0;
    for (int i = 0; i < INVARIANT_CASES; ++i)
    {
        DeadFacts facts = RandomDeadFacts(generator);
        TowardRise(facts, generator);
        if (!facts.best.answer.clear)
            facts.best.answer.players = facts.best.playerReaches ? 1 : 0;
        DeadStep const step = NextOfDead(facts);
        if (step.act != DeadAct::Rise)
            continue;
        ++rises;
        bool const atOwn = facts.own.clear && facts.own.clearance >= COMFORT_YARDS;
        counterexamples +=
            step.reason == DeadReason::Leader ? facts.best.playerReaches : !atOwn && facts.best.answer.players > 0;
    }
    Check(rises > INVARIANT_CASES / 100, "P25: the generated facts give rises to judge");
    ReportDead("P25 no-rise-beside-a-player", INVARIANT_CASES, counterexamples, SEED);
}

// AX15 (AX.7): a sick bot counts a quarter of its worth, so the judgement leaves a creature of its level it took well,
// and still takes one far below it
void TestAx15Sick()
{
    auto const take = [](bool sick, int levelDiff)
    {
        Picture picture = Linked({Foe(101, levelDiff)});
        picture.self.worth =
            WORTH_START * GearLevelRules::ConditionFactor(GearLevelRules::Worn{}, GearLevelRules::SLOT_END, sick);
        return TargetAt(picture, 101).take;
    };
    Check(take(false, 0) && !take(true, 0), "ax15: a creature of the bot's level is taken well and left sick");
    Check(take(false, -10) && take(true, -10), "ax15: one far below is taken sick too");
}
}  // namespace

// AX28a: a wait is judged from its own moment: the centre's height, and a clear candidate not tested yet
void TestAx28aWaits()
{
    // A slope of 25 degrees: the search finds its point only when it asks at the ground's height of the centre
    constexpr float RISE = 0.4663f;
    auto slope = [](float x, float y, float z)
    {
        SafePoint point;
        point.found = point.clear = std::fabs(z - RISE * x) < 1.0f;
        point.x = x + 20.0f;
        point.y = y;
        point.z = RISE * point.x;
        return point;
    };
    WaitStep const first = WaitAnswer(WaitClock{}, 1000, 0.0f, 0.0f, 0.0f, slope);
    WaitStep const later = WaitAnswer(first.clock, 1010, first.x, first.y, first.z, slope);
    CheckAw53(first.wait && later.wait && later.clock.since == 1000 && later.clock.z == 0.0f,
              "ax28a: a wait on a slope lasts as on the flat (the clock keeps the centre's height)");

    bool clearLeft = true;
    auto untested = [&clearLeft](float, float, float)
    {
        SafePoint point;
        point.outOfTests = true;
        point.untestedClear = clearLeft;
        return point;
    };
    WaitStep const held = WaitAnswer(WaitClock{}, 1000, 3.0f, 4.0f, 5.0f, untested);
    WaitStep const bound = WaitAnswer(held.clock, 1000 + TARGET_WAIT_SECONDS, 3.0f, 4.0f, 5.0f, untested);
    clearLeft = false;
    WaitStep const none = WaitAnswer(WaitClock{}, 1000, 3.0f, 4.0f, 5.0f, untested);
    CheckAw53(
        held.wait && held.x == 3.0f && held.y == 4.0f && held.z == 5.0f && held.clock.set && !bound.wait && !none.wait,
        "ax28a: tests used up with a clear candidate untested waits where the bot stands, within the bound");
}

int main(int argc, char** argv)
{
    TestGhostBesidePlayers();
    TestValues();
    TestWadeAndEnd();
    TestDisc();
    TestAge();
    TestLeavesOut();
    TestReasons();
    TestFightLink();
    TestBusyInLists();
    TestTwoFights();
    TestPlayers();
    TestRings();
    TestEmpty();
    TestSidesGenerated();
    TestFill();
    TestFillGenerated();
    TestJoin();
    TestBegan();
    TestRows();
    TestScene();
    TestPointFixed();
    TestPointGenerated();
    TestSafeGenerated();
    // The data file, relative to the module root (the runner's working directory) unless named
    TestRiseCases(argc > 1 ? argv[1] : "tests/data/aw-rise-cases.tsv");
    TestDeadFixed();
    TestDeadGenerated();
    TestDeadLive();
    TestAw9Fixed();
    TestAw9Generated();
    TestDeathEdgeFixed();
    TestDeathEdgeGenerated();
    TestFightFixture(argc > 2 ? argv[2] : "tests/data/aw-fights.tsv");
    TestStrengthFixed();
    TestAw12Named();
    TestAw12Generated();
    TestWs16cMember();
    TestWs18bBeside();
    TestReplay(argc > 2 ? argv[2] : "tests/data/aw-fights.tsv");
    TestAw53Named();
    TestAs34Side();
    TestAw53Worth();
    TestAu3cLoss();
    TestAu5bChain();
    TestAu5cSeen();
    TestAz10Neutral();
    TestAz11Town();
    TestAw53Take();
    TestAw53Joins();
    TestAt1aNamed();
    TestAt1aJoins();
    TestAt1bEndRays();
    TestAw53Pick();
    TestAw54dHold();
    TestAu2RanOut();
    TestAx28aWaits();
    TestAw54dOwner();
    std::string const fixture = argc > 2 ? argv[2] : "tests/data/aw-fights.tsv";
    std::string const fledFixture = fixture.substr(0, fixture.rfind(".tsv")) + "-fled.tsv";
    TestAw53Replay(fixture.c_str(), fledFixture.c_str());
    TestRowDue();
    TestGroundFixed();
    TestGroundGenerated();
    TestGroundLayers();
    TestGroundTwin(argc > 3 ? argv[3] : "tests/data/aw-ground-cases.tsv");
    TestPictureFacts();
    TestLinkFoldFixed();
    TestLinkFoldGenerated();
    TestNoRareGenerated();
    TestWayRules();
    TestWayTerm();
    TestPassableGround();
    TestShortcutGenerated();
    TestWayTrigger();
    TestLeave();
    TestLeaveStep();
    TestLeavePlayerStep();
    TestLeaveWalk();
    TestCorpseNear();
    TestAw55RiseLine();
    TestAw55Row();
    TestAw55Care();
    TestAw56Named();
    TestAw17Rows();
    TestAw56Fight();
    TestAt4aNamed();
    TestAt4aPrice();
    TestLt1bTrail();
    TestAt61FightTime();
    TestAx23Raise();
    TestAx4FightTarget();
    TestAx7cHeld();
    TestAv4aPrice();
    TestAu22aCooldowns();
    TestAu22bLeave();
    TestAw56Replay(argc > 2 ? argv[2] : "tests/data/aw-fights.tsv");
    int const au22aFights = au22aTwin.judged;
    TestAt4bReplay(argc > 4 ? argv[4] : "tests/data/aw-fights-multi.tsv");
    TestAt5aNamed();
    TestAt5aLeave();
    TestAt5aReplay(argc > 4 ? argv[4] : "tests/data/aw-fights-multi.tsv");
    int const au22aMulti = au22aTwin.judged - au22aFights;
    TestAu22aFled(fledFixture.c_str());
    ReportAu22aTwin(au22aFights, au22aMulti);
    TestAu51aSide();
    TestAu51aReplay(fixture.c_str(), fledFixture.c_str());
    TestAu23bGear();
    TestAt6aNamed();
    TestAt6aGenerated();
    TestAt6bGenerated();
    TestAs11aNamed();
    TestAs27bNamed();
    TestAs11aGenerated();
    TestAs11aMutants();
    TestAu6bRate();
    TestAs28Caster();
    TestAs11aReplay(argc > 4 ? argv[4] : "tests/data/as-chase-cases.tsv", argc > 5 ? argv[5] : nullptr);
    TestAs12aAttacksRefused();
    TestAs12aPurposes();
    TestAs12aNames();
    TestAs12bNames();
    TestAs12bTools();
    TestAs31Casts();
    TestAs13Named();
    TestAs13Generated();
    TestAs13Mutants();
    TestAs15Begin();
    TestAs15Ends();
    TestAs15Stretch();
    TestAs15Generated();
    TestAs15Mutants();
    TestAs15Leave();
    TestAs13OrderNamed();
    TestAs13OrderGenerated();
    TestAs13OrderMutants();
    TestAs29bNamed();
    TestAv6aNamed();
    TestAv6aMutants();
    TestAs29bGenerated();
    TestAz12Replay();
    TestAs29bMutants();
    TestFlightClosed();
    TestFlightClosedMutants();
    TestLessonLastFlight();
    TestAx28aFlight();
    TestMemberFell();
    TestAx28b();
    TestAs65();
    TestAu62aCandidates();
    TestAu62aMutants();
    TestAx15Sick();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
