/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Class matchups VM17: src/Ai/Awareness/EnemyHabitRules.h. Few moments say nothing; like moments soon do; a player who
// plays like most is rarely called otherwise; a change of ways is followed; a stun is answered or not, once; the book
// gives up the enemy seen longest ago; the clock's wrap changes nothing. Exit code 1 on a failed check.

#include <cstdint>
#include <iostream>
#include <random>
#include <string>

#include "EnemyHabitRules.h"

using namespace EnemyHabitRules;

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

Habit HabitAt(std::size_t index) { return static_cast<Habit>(index); }

void Evidence()
{
    Check(TendencyOf(nullptr, Habit::Chases, 0) == Tendency::AsAnybody, "evidence: a stranger is as anybody");
    for (std::size_t i = 0; i < HABITS; ++i)
    {
        std::string const name = "habit " + std::to_string(i);
        bool const rare = USUAL_PCT[i] < 50;  // what most do not do says more when it is done
        Player player;
        for (std::uint32_t n = 0; n < MOMENTS_MIN - 1; ++n)
            Note(player, HabitAt(i), rare);
        Check(TendencyOf(&player, HabitAt(i), 0) == Tendency::AsAnybody, name + ": four moments say nothing");
        Note(player, HabitAt(i), rare);
        // what half of them do needs two more: five alike are no rarity then
        for (std::uint32_t n = 0; USUAL_PCT[i] == 50 && n < 2; ++n)
            Note(player, HabitAt(i), rare);
        Check(TendencyOf(&player, HabitAt(i), 0) == (rare ? Tendency::Often : Tendency::Seldom),
              name + ": five or seven do");

        // It gives the habit up, and is believed within the moments of two halvings
        Tendency const told = rare ? Tendency::Often : Tendency::Seldom;
        for (std::uint32_t n = 0; n < 2 * MOMENTS_HALVE; ++n)
            Note(player, HabitAt(i), rare);
        std::uint32_t needed = 0;
        for (; needed < 100 && TendencyOf(&player, HabitAt(i), 0) == told; ++needed)
            Note(player, HabitAt(i), !rare);
        Check(needed <= MOMENTS_HALVE,
              name + ": a change of ways is followed, after " + std::to_string(needed) + " moments");
    }
}

void Usual()
{
    std::mt19937 random(17);
    for (std::size_t i = 0; i < HABITS; ++i)
    {
        std::uint32_t wrong = 0;
        std::uint32_t asked = 0;
        for (std::uint32_t enemy = 0; enemy < 2000; ++enemy)
        {
            Player player;
            for (std::uint32_t n = 0; n < 40; ++n)
            {
                Note(player, HabitAt(i), random() % 100 < USUAL_PCT[i]);
                ++asked;
                wrong += TendencyOf(&player, HabitAt(i), 0) != Tendency::AsAnybody;
            }
        }
        Check(wrong * 100 < asked * 5, "usual: habit " + std::to_string(i) + " is misread in " +
                                           std::to_string(wrong * 100.0 / asked) + " % of the asks");
    }
    // VM17 live: five of five where every second one does it was told of ordinary players
    Player even;
    for (std::uint32_t n = 0; n < 5; ++n)
        Note(even, Habit::HoldsDefence, true);
    Check(TendencyOf(&even, Habit::HoldsDefence, 4) == Tendency::AsAnybody,
          "usual: five of five at even odds say nothing");
}

// A player that plays as its class does is rarely called otherwise, whatever the class
void UsualByClass()
{
    std::mt19937 random(23);
    for (std::uint8_t classId = 1; classId < USUAL_PCT_OF.size(); ++classId)
        for (std::size_t i = 0; i < HABITS; ++i)
        {
            std::uint32_t wrong = 0;
            for (std::uint32_t enemy = 0; enemy < 4000; ++enemy)
            {
                Player player;
                for (std::uint32_t n = 0; n < 20; ++n)
                    Note(player, HabitAt(i), random() % 100 < UsualPct(classId, HabitAt(i)));
                wrong += TendencyOf(&player, HabitAt(i), classId) != Tendency::AsAnybody;
            }
            Check(wrong * 100 < 4000 * 5, "class " + std::to_string(classId) + ", habit " + std::to_string(i) +
                                              ": misread in " + std::to_string(wrong / 40.0) + " %");
        }
}

void Stuns(std::uint32_t startMs)
{
    std::string const at = "stun at " + std::to_string(startMs) + ": ";
    auto const moments = [](Player const& player)
    {
        Moments const parts = player.habits[static_cast<std::size_t>(Habit::BreaksStun)];
        return Moments{static_cast<std::uint8_t>(parts.did / PARTS), static_cast<std::uint8_t>(parts.seen / PARTS)};
    };
    Player player;
    NoteBreak(player, startMs);
    Check(moments(player).seen == 0, at + "a break without one is no moment");
    NoteStun(player, 6000, true, startMs);
    NoteBreak(player, startMs + 1000);
    NoteBreak(player, startMs + 1500);
    Check(moments(player).seen == 1 && moments(player).did == 1, at + "broken, and counted once");
    NoteStun(player, 6000, true, startMs + 10000);
    Settle(player, startMs + 12000);
    Check(moments(player).seen == 1, at + "still time to answer");
    Settle(player, startMs + 13000);
    NoteBreak(player, startMs + 13500);
    Check(moments(player).seen == 2 && moments(player).did == 1, at + "a late break answers nothing");
    NoteStun(player, 2000, true, startMs + 20000);
    NoteStun(player, 6000, true, startMs + 21000);
    NoteBreak(player, startMs + 22500);
    Check(moments(player).seen == 3 && moments(player).did == 1, at + "a short one is over when it ends");
    NoteStun(player, 6000, false, startMs + 40000);
    Check(Stunned(player, startMs + 45000) && !Stunned(player, startMs + 46000), at + "helpless while it lasts");
    NoteStun(player, 10000, false, startMs + 60000);
    NoteStun(player, 2000, false, startMs + 61000);
    Check(Stunned(player, startMs + 69000), at + "a short one does not end a longer one");
    Settle(player, startMs + 72000);
    Check(moments(player).seen == 3, at + "without an answer it is no moment");
}

void Chase(std::uint32_t startMs)
{
    std::string const at = "chase at " + std::to_string(startMs) + ": ";
    auto const seen = [](Player const& player)
    { return player.habits[static_cast<std::size_t>(Habit::Chases)].seen / PARTS; };
    Player player;
    NoteChase(player, true, startMs);
    NoteChase(player, true, startMs + 1000);
    Check(seen(player) == 0, at + "a short one says nothing");
    for (std::uint32_t second = 2; second < 30; ++second)
        NoteChase(player, true, startMs + second * 1000);
    Check(seen(player) == 1, at + "one moment, however long");
    for (std::uint32_t second = 0; second < 5; ++second)
        NoteChase(player, false, startMs + 40000 + second * 1000);
    Check(seen(player) == 2 && player.habits[static_cast<std::size_t>(Habit::Chases)].did == PARTS,
          at + "the next one is another");
}

// A true share stays itself over many halvings
void Halving()
{
    std::mt19937 random(5);
    double sum = 0;
    for (std::uint32_t enemy = 0; enemy < 4000; ++enemy)
    {
        Player player;
        for (std::uint32_t n = 0; n < 200; ++n)
            Note(player, Habit::Chases, random() % 100 < 95);
        Moments const& moments = player.habits[static_cast<std::size_t>(Habit::Chases)];
        sum += 100.0 * moments.did / moments.seen;
    }
    Check(sum / 4000 > 94.5 && sum / 4000 < 95.5, "halving: a share of 95 reads " + std::to_string(sum / 4000));
}

void Pages()
{
    Book book;
    for (std::uint64_t guid = 1; guid <= PLAYERS_MAX; ++guid)
        Note(Touch(book, guid, static_cast<std::uint32_t>(guid * 1000)), Habit::Chases, true);
    Touch(book, 1, 90000);  // met again
    Touch(book, 100, 91000);
    Check(Find(book, 1) && !Find(book, 2) && Find(book, 100), "book: the one seen longest ago gives way");
    Check(Find(book, 100)->habits[static_cast<std::size_t>(Habit::Chases)].seen == 0, "book: a new page is empty");
    Check(!Find(book, 0), "book: no page for nobody");
}
}  // namespace

int main()
{
    Evidence();
    Usual();
    UsualByClass();
    Stuns(1000);
    Stuns(0xFFFFFFFFu - 11000);
    Chase(1000);
    Chase(0xFFFFFFFFu - 11000);
    Halving();
    Pages();
    std::cout << "enemy-habit: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
