/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the kill order for creatures (src/Ai/Base/Table/CreatureTargetRules.h, class combat KE2a1): the places
// one by one, the ties, the hold, that Before is a strict order, and generated fights that search for a counterexample
// to the invariant:
//   (a) bots with the same present target, or none, name the same enemy among those they can act on;
//   (b) a second Pick on unchanged facts gives the same enemy;
//   (c) damage on the group's one target never takes the group off it;
//   (d) two bots on different enemies both can act on: the two are equal at every place and no clear gain apart.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/Base/Table /I src/Ai/Base/Value /I src/Bot/Engine/Table
//       tests/creature-target-rules-selftest.cpp

#include <algorithm>
#include <array>
#include <cstdio>
#include <random>
#include <vector>

#include "CreatureTargetRules.h"
#include "PortableRandom.h"

namespace
{
using namespace CreatureTargetRules;
using TankTargetRules::Victim;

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

// An enemy the tank holds; the group deals 200 a second
Facts Enemy(std::uint64_t guid, float dps = 10.0f, float health = 1000.0f)
{
    Facts enemy;
    enemy.guid = guid;
    enemy.victim = Victim::OtherTank;
    enemy.groupDps = 200.0f;
    enemy.dps = dps;
    enemy.health = health;
    return enemy;
}

template <class Change>
Facts With(Facts enemy, Change change)
{
    change(enemy);
    return enemy;
}

Facts On(Victim victim, std::uint64_t guid = 9)
{
    return With(Enemy(guid), [&](Facts& each) { each.victim = victim; });
}

Facts Heals(float perSecond, float groupDps = 200.0f, std::uint64_t guid = 9)
{
    return With(Enemy(guid, 1.0f),
                [&](Facts& each)
                {
                    each.healsPerS = perSecond;
                    each.groupDps = groupDps;
                });
}

// first is taken whichever of the two comes first, by a bot on present
void Takes(Facts const& first, Facts const& second, char const* what, bool tank = true, std::uint64_t present = 0)
{
    std::vector<Facts> const forward{first, second};
    std::vector<Facts> const backward{second, first};
    Check(Pick(forward, present, tank) == 0 && Pick(backward, present, tank) == 1, what);
}

void TestPlaces()
{
    Facts const plain = Enemy(1, 100.0f);
    Facts const ordered = With(Enemy(9), [](Facts& each) { each.ordered = true; });
    Facts const dying = With(Enemy(9), [](Facts& each) { each.dying = true; });
    Facts const fleeing = With(Enemy(9), [](Facts& each) { each.fleeing = true; });

    Takes(plain, With(ordered, [](Facts& each) { each.canAct = false; }), "one the bot can act on before an order");
    Takes(ordered, With(dying, [](Facts& each) { each.guid = 1; }), "an order before a dying one");
    Takes(dying, On(Victim::Healer, 1), "a dying one before the healer's attacker");
    Takes(fleeing, On(Victim::Healer, 1), "one running for help before the healer's attacker");
    Takes(With(dying, [](Facts& each) { each.guid = 1; }), fleeing, "dying and running for help are one place");
    Takes(On(Victim::Healer), On(Victim::Member, 1), "the healer's attacker before another member's");
    Takes(On(Victim::Member), On(Victim::Pet, 1), "a member's attacker before a pet's");
    Takes(On(Victim::Pet), Heals(20.0f, 200.0f, 1), "a lost enemy before one that heals");
    Takes(Heals(20.0f), plain, "one that heals before the most damage for health");
    Takes(plain, Enemy(9), "the most damage");
    Takes(Enemy(9, 10.0f, 500.0f), Enemy(1), "the least health");
    Takes(Enemy(9, 40.0f, 1000.0f), Enemy(1, 10.0f, 500.0f), "damage for health, not the least health");
    for (Victim const held : {Victim::Me, Victim::OtherTank, Victim::None})
        Takes(Enemy(1), On(held), "held by a tank, or without a victim: not lost, the guid decides");

    std::vector<Facts> const none;
    Check(Pick(none, 0, true) == 0, "no enemy");
    std::vector<Facts> const stuck{With(Enemy(1), [](Facts& each) { each.canAct = false; })};
    Check(Pick(stuck, 0, true) == 0, "the only enemy, though the bot cannot act on it");
}

void TestPersons()
{
    auto const fought = [](Facts enemy, std::uint32_t ms)
    {
        enemy.humanMs = ms;
        return enemy;
    };
    Facts const persons = fought(Enemy(9), 2500);
    Takes(persons, On(Victim::Healer, 1), "a person's enemy before the healer's attacker");
    Takes(persons, Heals(20.0f, 200.0f, 1), "a person's enemy before one that heals");
    Takes(persons, Enemy(1, 100.0f), "a person's enemy before the most damage, whomever the bot is on", true, 1);
    Takes(With(Enemy(9), [](Facts& each) { each.ordered = true; }), fought(Enemy(1), 9000),
          "a mark before a person's enemy");
    Takes(With(Enemy(9), [](Facts& each) { each.dying = true; }), fought(Enemy(1), 9000),
          "a dying one before a person's enemy");
    Takes(Enemy(9), With(fought(Enemy(1), 9000), [](Facts& each) { each.inReach = false; }),
          "no tank: the near one before a person's far one", false);
    Takes(fought(Enemy(9), 4000), fought(Enemy(1, 100.0f), 3900), "two persons, two enemies: the one fought longer",
          true, 1);
}

void TestPersonFights()
{
    constexpr std::uint32_t START = 0xFFFFFFFFu - 1000u;  // the clock turns over on the way
    constexpr std::uint64_t P = 101;                      // persons
    constexpr std::uint64_t Q = 102;
    PersonFights fights;
    fights.Note(P, 5, START);
    Check(!fights.For(5, START), "a first look is no fight");
    for (std::uint32_t ms = 500; ms <= 2000; ms += 500)
        fights.Note(P, 5, START + ms);
    Check(!fights.For(5, START + 2000), "2 s are not enough");
    fights.Note(P, 5, START + 2500);
    Check(fights.For(5, START + 2500) == 2500, "2.5 s are, over the clock's turn");
    Check(!fights.For(5, START + 2600), "not looked at now: not its enemy");
    Check(!fights.For(6, START + 2500), "another enemy is not");
    Check(!fights.For(0, START + 2500), "no enemy is not");

    // A bot does not look while it casts: how often it looks does not matter
    for (std::uint32_t const step : {500u, 1500u, 2000u, 2200u, 3000u, PersonFights::LOOK_MS})
    {
        PersonFights seldom;
        std::uint32_t first = 0;
        for (std::uint32_t ms = 0; ms <= 30000 && !first; ms += step)
        {
            seldom.Note(P, 5, START + ms);
            first = seldom.For(5, START + ms);
        }
        Check(first >= PersonFights::DWELL_MS && first < PersonFights::DWELL_MS + step,
              "it counts at the first look after 2.5 s");
    }
    PersonFights away;
    away.Note(P, 5, 100);
    away.Note(P, 5, 101 + PersonFights::LOOK_MS);
    Check(!away.For(5, 101 + PersonFights::LOOK_MS), "not looked at for too long: it begins anew");

    // One person has one fight
    PersonFights turning;
    std::uint32_t both = 0;
    for (std::uint32_t ms = 0; ms <= 20000; ms += 1000)
    {
        std::uint64_t const guid = 1 + (ms / 2000) % 2;
        turning.Note(P, guid, 100 + ms);
        both += turning.For(1, 100 + ms) + turning.For(2, 100 + ms);
    }
    Check(!both, "back and forth between two enemies every 2 s: neither counts");
    PersonFights paused;
    paused.Note(P, 5, 100);
    paused.Note(P, 5, 2600);
    Check(paused.For(5, 2600) == 2500, "before a pause");
    paused.Note(P, 0, 3100);
    Check(!paused.For(5, 3100), "it fights no creature");
    paused.Note(P, 5, 3600);
    Check(paused.For(5, 3600) == 3500, "a look at a friend leaves the time alone");
    paused.Note(P, 0, 4100);
    paused.Note(P, 0, 4100 + PersonFights::FRIEND_MS);
    paused.Note(P, 5, 6100);
    Check(paused.For(5, 6100) == 6000, "no creature for up to 1.5 s does not end it");
    paused.Note(P, 0, 6600);
    paused.Note(P, 0, 6601 + PersonFights::FRIEND_MS);
    paused.Note(P, 5, 8600);
    Check(!paused.For(5, 8600), "after more than 1.5 s without a creature it begins anew");
    paused.Note(P, 0, 9100);
    paused.Note(P, 6, 9600);
    Check(!paused.For(5, 9600) && !paused.For(6, 9600), "another creature ends it at once");

    PersonFights two;
    for (std::uint32_t ms = 0; ms <= 3000; ms += 500)
    {
        two.Note(P, 1, 100 + ms);
        if (ms >= 500)
            two.Note(Q, 2, 100 + ms);
    }
    Check(two.For(1, 3100) == 3000 && two.For(2, 3100) == 2500, "two persons on two enemies, each with its time");
    two.Note(Q, 1, 3100);
    Check(two.For(1, 3100) == 3000 && !two.For(2, 3100), "two persons on one enemy: the longer time");
    for (std::uint64_t person = 103; person <= 105; ++person)
        two.Note(person, 0, 3600);
    two.Note(P, 1, 3600);
    Check(two.For(1, 3600) == 3500, "persons without a fight take no place");
    for (std::uint64_t person = 103; person <= 105; ++person)
        two.Note(person, 11, 4100);
    two.Note(P, 1, 4100);
    Check(two.For(1, 4100) == 4000, "a fifth person takes the place of the one seen longest ago");

    // Five persons, four places: the four noted first keep theirs and count
    PersonFights five;
    for (std::uint32_t ms = 0; ms <= 3000; ms += 500)
        for (std::uint64_t person = 1; person <= 5; ++person)
            five.Note(person, 20 + person, 100 + ms);
    Check(five.For(21, 3100) == 3000 && five.For(22, 3100) == 3000 && five.For(23, 3100) == 3000 &&
              five.For(24, 3100) == 3000 && !five.For(25, 3100),
          "five persons: none is evicted at the look that saw it");
    // Persons 2 to 4 stop: their places are free once the 1.5 s end, the fifth counts
    for (std::uint32_t ms = 3500; ms <= 9000; ms += 500)
        for (std::uint64_t person = 1; person <= 5; ++person)
            five.Note(person, person >= 2 && person <= 4 ? 0 : 20 + person, 100 + ms);
    Check(five.For(25, 9100) >= PersonFights::DWELL_MS && five.For(21, 9100) == 9000,
          "a person who stopped fighting frees its place");
}

void TestTank()
{
    Tank const tank{true, true, true, 40.0f};
    Check(TankCounts(tank), "a living tank in the same fight 40 yd off");
    auto const without = [&](auto change)
    {
        Tank other = tank;
        change(other);
        return !TankCounts(other);
    };
    Check(without([](Tank& other) { other.alive = false; }), "a dead tank");
    Check(without([](Tank& other) { other.inCombat = false; }), "a tank out of combat");
    Check(without([](Tank& other) { other.sameFight = false; }), "a tank in another fight");
    Check(without([](Tank& other) { other.yards = 41.0f; }), "a tank too far off");
}

void TestReach()
{
    auto const farOff = [](Facts enemy)
    {
        enemy.inReach = false;
        return enemy;
    };
    Takes(Enemy(9), farOff(On(Victim::Healer, 1)), "no tank: the near one before the healer's attacker", false);
    Takes(Enemy(9), farOff(Heals(20.0f, 200.0f, 1)), "no tank: the near one before one that heals", false);
    Takes(farOff(With(Enemy(9), [](Facts& each) { each.dying = true; })), Enemy(1), "no tank: a far dying one first",
          false);
    Takes(farOff(On(Victim::Healer)), Enemy(1), "a tank: the healer's attacker, however far");
}

void TestHealers()
{
    Takes(Heals(30.0f, 130.0f), Enemy(1), "clearly outpaced: the healer");
    Takes(Enemy(1), Heals(30.0f, 110.0f), "faster than it heals, but not clearly: not the healer");
    Takes(Enemy(1), Heals(30.0f, 25.0f), "slower than it heals: not the healer");
    Takes(Enemy(1), Heals(CreatureHealRules::HEAL_UNREAD, 2000.0f), "an unread amount: no healer first");
    Takes(Enemy(1, 10.0f), Heals(20.0f), "no tank: the most damage for health before one that heals", false);
    Takes(With(Heals(20.0f), [](Facts& each) { each.dps = 20.0f; }), Enemy(1),
          "no tank: one that heals comes first by its damage for health alone", false);
}

void TestHold()
{
    Takes(Enemy(1), Enemy(2), "equal enemies: the lower guid");
    Takes(Enemy(2), Enemy(1), "equal enemies: the present one", true, 2);
    Takes(Enemy(2, 10.0f, 600.0f), Enemy(1), "a rogue with points on a hurt enemy: an equal one joins, he stays", true,
          2);
    Takes(Enemy(2), Enemy(1, 12.0f), "a gain of a fifth is not clear", true, 2);
    Takes(Enemy(1, 13.0f), Enemy(2), "a gain of three tenths is", true, 2);
    Takes(On(Victim::Member, 1), Enemy(2, 10.0f, 100.0f), "a lost enemy takes the bot off a nearly dead one", true, 2);
    Takes(Enemy(2, 0.0f), Enemy(1, 0.0f), "two that do no damage: the present one", true, 2);
    Takes(Enemy(1), Enemy(2), "a present target that is no longer there holds nothing", true, 7);
}

// The order in the test's own words: 1 when left is sooner by a place above damage for health, -1 when right is
int ByPlace(Facts const& left, Facts const& right, bool tank)
{
    auto const heals = [](Facts const& each)
    { return each.healsPerS > 0.0f && each.healsPerS != 1.0f && each.groupDps / each.healsPerS > 4.0f; };
    auto const rank = [](Victim victim)
    {
        return victim == Victim::Healer ? 3 : victim == Victim::Member ? 2 : victim == Victim::Pet ? 1 : 0;
    };
    std::array<int, 7> const differences{
        left.canAct - right.canAct,
        left.ordered - right.ordered,
        (left.dying || left.fleeing) - (right.dying || right.fleeing),
        tank ? 0 : left.inReach - right.inReach,
        static_cast<int>(left.humanMs) - static_cast<int>(right.humanMs),
        rank(left.victim) - rank(right.victim),
        tank ? heals(left) - heals(right) : 0,
    };
    for (int const difference : differences)
        if (difference)
            return difference > 0 ? 1 : -1;
    return 0;
}

double ForHealth(Facts const& enemy)
{
    return static_cast<double>(enemy.dps) / std::max(1.0, static_cast<double>(enemy.health));
}

constexpr double CLOSE = 1e-9;  // the test divides, the rule multiplies

bool NearEqual(Facts const& left, Facts const& right, bool tank)
{
    double const less = std::min(ForHealth(left), ForHealth(right));
    double const more = std::max(ForHealth(left), ForHealth(right));
    return !ByPlace(left, right, tank) && more <= less * 1.25 * (1.0 + CLOSE);
}

struct Random
{
    std::mt19937 engine;
    explicit Random(unsigned seed) : engine(seed) {}
    int Below(int end) { return std::uniform_int_distribution<int>(0, end - 1)(engine); }
    bool Chance(int percent) { return Below(100) < percent; }
};

// Small steps, so that equal and nearly equal enemies are common
Facts AnyEnemy(Random& random, std::uint64_t guid)
{
    constexpr std::array<Victim, 6> VICTIMS{Victim::Me,     Victim::OtherTank, Victim::Healer,
                                            Victim::Member, Victim::Pet,       Victim::None};
    Facts enemy = Enemy(guid, 5.0f * static_cast<float>(random.Below(6)), 100.0f + 100.0f * random.Below(8));
    enemy.victim = random.Chance(60) ? Victim::OtherTank : VICTIMS[random.Below(6)];
    enemy.ordered = random.Chance(8);
    enemy.fleeing = random.Chance(8);
    enemy.humanMs = random.Chance(8) ? 2500 + 500 * random.Below(3) : 0;
    if (random.Chance(35))
        enemy.healsPerS = random.Chance(20) ? 1.0f : 10.0f * static_cast<float>(1 + random.Below(12));
    return enemy;
}

void TestStrictOrder()
{
    Random random(20261224);
    int wrong = 0;
    int unequal = 0;
    for (int round = 0; round < 400000; ++round)
    {
        std::array<Facts, 3> enemies;
        bool const tank = random.Chance(50);
        bool const close = random.Chance(50);  // products that differ in the last bits alone
        for (std::size_t i = 0; i < enemies.size(); ++i)
        {
            enemies[i] = AnyEnemy(random, i + 1);
            enemies[i].groupDps = 100.0f * static_cast<float>(1 + random.Below(5));
            enemies[i].canAct = random.Chance(80);
            enemies[i].inReach = random.Chance(60);
            enemies[i].dying = random.Chance(10);
            if (random.Chance(5))
                enemies[i].health = 0.0f;
            if (!close)
                continue;
            float const health = 1000.0f + static_cast<float>(random.Below(30));
            enemies[i] = Enemy(i + 1, health * 0.1f + 0.0001f * static_cast<float>(random.Below(3)), health);
        }
        PortableRandom::Shuffle(enemies.begin(), enemies.end(), random.engine);
        auto const& [a, b, c] = enemies;
        bool ok = !Before(a, a, tank) && Before(a, b, tank) != Before(b, a, tank);
        ok = ok && !(Before(a, b, tank) && Before(b, c, tank) && !Before(a, c, tank));
        if (int const place = ByPlace(a, b, tank))
        {
            ++unequal;
            ok = ok && Before(a, b, tank) == (place > 0);
        }
        wrong += !ok;
    }
    Check(!wrong && unequal > 100000,
          "400000 triples: irreflexive, one of two first, transitive, by the test's places");
}

struct Creature
{
    Facts facts;
    float full = 0.0f;
    std::array<bool, 5> canAct{};
    std::array<bool, 5> inReach{};
};

struct Tally
{
    int fights = 0;
    int withoutTank = 0;
    int picks = 0;
    int changes = 0;
    int healers = 0;       // a healer named first for its healing
    int healersLeft = 0;   // a healer named first for something else
    int agreed = 0;        // pairs of bots compared
    int apart = 0;         // of them on two nearly equal enemies
    int disagreement = 0;  // (a), (d)
    int swap = 0;          // (b)
    int left = 0;          // (c)
    int unfounded = 0;     // a change of target without a better place or a clear gain
};

// One fight, from the first look to the last death. alike: every bot can act on the same enemies and has the same in
// reach, as a group that starts together
void Fight(Random& random, bool alike, Tally& tally)
{
    bool const tank = random.Chance(50);
    int const bots = tank ? 2 + random.Below(4) : 2 + random.Below(2);
    float const groupDps = 60.0f * static_cast<float>(bots);
    bool const healing = random.Chance(30);
    std::uint64_t nextGuid = 1;
    std::vector<Creature> creatures;
    auto const join = [&]
    {
        Creature creature;
        creature.facts = AnyEnemy(random, nextGuid++);
        creature.facts.groupDps = groupDps;
        creature.full = creature.facts.health;
        bool const act = random.Chance(90);
        bool const reach = random.Chance(60);
        for (int bot = 0; bot < bots; ++bot)
        {
            creature.canAct[bot] = alike ? act : random.Chance(85);
            creature.inReach[bot] = alike ? reach : random.Chance(60);
        }
        creatures.push_back(creature);
    };
    for (int count = 2 + random.Below(5); count > 0; --count)
        join();

    ++tally.fights;
    tally.withoutTank += !tank;
    std::array<std::uint64_t, 5> present{};
    bool quiet = false;  // nothing but damage since the last look
    for (int step = 0; step < 60 && !creatures.empty(); ++step)
    {
        std::array<std::vector<Facts>, 5> seen;  // by creature, as each bot reads it
        std::array<std::size_t, 5> chosen{};
        std::array<std::uint64_t, 5> const before = present;
        for (int bot = 0; bot < bots; ++bot)
        {
            for (Creature const& creature : creatures)
            {
                Facts facts = creature.facts;
                facts.canAct = creature.canAct[bot];
                facts.inReach = creature.inReach[bot];
                facts.dying = facts.health <= 3.0f * groupDps * 0.5f;
                seen[bot].push_back(facts);
            }
            // Each bot's list has an order of its own
            std::vector<Facts> list = seen[bot];
            PortableRandom::Shuffle(list.begin(), list.end(), random.engine);
            std::uint64_t const guid = list[Pick(list, before[bot], tank)].guid;
            tally.swap += list[Pick(list, guid, tank)].guid != guid;
            auto const indexOf = [&](std::uint64_t wanted)
            {
                auto const found = std::find_if(seen[bot].begin(), seen[bot].end(),
                                                [&](Facts const& each) { return each.guid == wanted; });
                return static_cast<std::size_t>(found - seen[bot].begin());
            };
            chosen[bot] = indexOf(guid);
            present[bot] = guid;
            ++tally.picks;
            Facts const& now = seen[bot][chosen[bot]];
            bool const outpaced = tank && now.healsPerS > 1.0f && groupDps > 4.0f * now.healsPerS;
            tally.healers += outpaced;
            tally.healersLeft += now.healsPerS > 1.0f && !outpaced;
            std::size_t const old = indexOf(before[bot]);
            if (!before[bot] || before[bot] == guid || old == seen[bot].size())
                continue;
            ++tally.changes;
            Facts const& was = seen[bot][old];
            tally.unfounded += ByPlace(now, was, tank) < 0 || NearEqual(now, was, tank);
            tally.left += alike && quiet;
        }

        for (int one = 0; one < bots; ++one)
        {
            for (int two = one + 1; two < bots; ++two)
            {
                // Comparable: both read both enemies alike and can act on them. Without a tank the reach is a bot's own
                auto const same = [&](std::size_t at)
                {
                    return seen[one][at].canAct && seen[two][at].canAct &&
                           (tank || seen[one][at].inReach == seen[two][at].inReach);
                };
                if (!same(chosen[one]) || !same(chosen[two]))
                    continue;
                ++tally.agreed;
                if (chosen[one] == chosen[two])
                    continue;
                ++tally.apart;
                tally.disagreement += alike || before[one] == before[two] ||
                                      !NearEqual(seen[one][chosen[one]], seen[one][chosen[two]], tank);
            }
        }

        for (int bot = 0; bot < bots; ++bot)
            creatures[chosen[bot]].facts.health -= 10.0f * static_cast<float>(1 + random.Below(6));
        std::erase_if(creatures, [](Creature const& each) { return each.facts.health <= 0.0f; });
        quiet = true;
        if (healing)
        {
            for (Creature const& healer : creatures)
            {
                if (healer.facts.healsPerS <= 0.0f)
                    continue;
                auto const hurt =
                    std::min_element(creatures.begin(), creatures.end(), [](Creature const& left, Creature const& right)
                                     { return left.facts.health < right.facts.health; });
                hurt->facts.health = std::min(hurt->full, hurt->facts.health + healer.facts.healsPerS);
                quiet = false;
            }
        }
        if (creatures.empty() || !random.Chance(15))
            continue;
        quiet = false;
        if (random.Chance(50) && creatures.size() < 6)
            join();
        else
        {
            Facts& changed = creatures[random.Below(static_cast<int>(creatures.size()))].facts;
            Facts const other = AnyEnemy(random, changed.guid);
            changed.victim = other.victim;
            changed.fleeing = other.fleeing;
            changed.ordered = other.ordered;
            changed.humanMs = other.humanMs;
        }
    }
}

void TestFights()
{
    for (bool const alike : {true, false})
    {
        Random random(alike ? 4100 : 4200);
        Tally tally;
        for (int fight = 0; fight < 40000; ++fight)
            Fight(random, alike, tally);
        std::printf(
            "%s: %d fights (%d of two or three without a tank), %d picks, %d changes, healer first %d, for "
            "something else %d, %d pairs, %d apart on near equals\n",
            alike ? "one view" : "own views", tally.fights, tally.withoutTank, tally.picks, tally.changes,
            tally.healers, tally.healersLeft, tally.agreed, tally.apart);
        Check(!tally.disagreement, "(a), (d): no two bots apart on enemies that are not nearly equal");
        Check(!tally.swap, "(b): no second answer on unchanged facts");
        Check(!tally.left, "(c): the group's damage never takes it off its target");
        Check(!tally.unfounded, "every change has a better place or a clear gain");
        Check(!alike || !tally.apart, "bots that see alike and start together are never apart");
        Check(tally.withoutTank > 10000 && tally.changes > 1000 && tally.healers > 1000 && tally.healersLeft > 1000,
              "the search met groups without a tank, changes and both kinds of healer");
    }
}
}  // namespace

int main()
{
    TestPlaces();
    TestPersons();
    TestPersonFights();
    TestTank();
    TestReach();
    TestHealers();
    TestHold();
    TestStrictOrder();
    TestFights();
    std::printf("creature-target-rules: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
