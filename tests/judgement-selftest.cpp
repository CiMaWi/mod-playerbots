/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of a bot's error of judgement (skill-reaction VS20; Judgement.h over TargetRules.h): its size by skill,
// that it is a steady opinion of each bot, and what it does to the choice of an enemy: a clear best stays, a close call
// goes wrong, never an enemy the bot cannot act on.
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Bot/Skill ... (tests/selftests.json lists the folders)

#include <array>
#include <cmath>
#include <cstdio>

#include "Judgement.h"
#include "TargetRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    ++(ok ? passed : failed);
    if (!ok)
        std::printf("FAIL %s\n", what);
}

constexpr uint32 DRAWS = 20000;

float Error(uint64 bot, uint64 enemy, float spread, uint32 nowMs)
{
    return Judgement::ErrorOf(bot, enemy, Judgement::Kind::Enemy, spread, nowMs);
}

// How often a bot of this Wisdom leaves the better of two enemies whose scores lie this far apart
double Wrong(uint8 wisdom, float gap)
{
    uint32 wrong = 0;
    for (uint32 bot = 1; bot <= DRAWS; ++bot)
    {
        std::array<TargetRules::Facts, 2> enemies;
        float const spread = Judgement::SpreadOf(Judgement::Kind::Enemy, wisdom);
        for (uint32 i = 0; i < 2; ++i)
        {
            enemies[i].unit = i + 1;
            enemies[i].extra = (i == 0 ? gap : 0.0f) + Error(bot, i + 1, spread, 500000);
        }
        wrong += TargetRules::Pick(enemies, TargetRules::NONE, false, 0).index == 1 ? 1 : 0;
    }
    return static_cast<double>(wrong) / DRAWS;
}

void Size()
{
    Check(Judgement::SpreadOf(Judgement::Kind::Enemy, 0) == 0.0f, "full ability has no error");
    Check(Judgement::SpreadOf(Judgement::Kind::Enemy, 99) == 0.0f, "the top has no error");
    Check(Judgement::SpreadOf(Judgement::Kind::Enemy, 1) == Judgement::ENEMY_SPREAD &&
              Judgement::SpreadOf(Judgement::Kind::Enemy, 20) == Judgement::ENEMY_SPREAD,
          "the bottom has the whole error");
    bool falls = true;
    for (uint8 wisdom = 21; wisdom <= 99; ++wisdom)
        falls = falls && Judgement::SpreadOf(Judgement::Kind::Enemy, wisdom) <
                             Judgement::SpreadOf(Judgement::Kind::Enemy, wisdom - 1);
    Check(falls, "above that every step up errs less");

    double sum = 0.0;
    double squares = 0.0;
    float widest = 0.0f;
    for (uint32 bot = 1; bot <= DRAWS; ++bot)
    {
        float const error = Error(bot, 7, 30.0f, 500000);
        sum += error;
        squares += static_cast<double>(error) * error;
        widest = std::max(widest, std::abs(error));
    }
    double const sigma = std::sqrt(squares / DRAWS);
    Check(std::abs(sum / DRAWS) < 1.0, "the errors lean to no side");
    Check(sigma > 28.0 && sigma < 31.0, "the spread is the one asked for");
    Check(widest <= 75.01f, "no error beyond the bound");
}

void Opinion()
{
    // Over an hour of looks every 250 ms the error changes once in OPINION_MS
    uint32 changes = 0;
    float last = Error(42, 7, 30.0f, 0);
    for (uint32 now = 250; now <= 3600000; now += 250)
    {
        float const error = Error(42, 7, 30.0f, now);
        changes += error != last ? 1 : 0;
        last = error;
    }
    Check(changes == 3600000 / Judgement::OPINION_MS, "an opinion lasts its time");

    // Two bots differ, two enemies differ, and two bots change their minds at different moments
    double both = 0.0;
    double enemies = 0.0;
    uint32 together = 0;
    for (uint32 bot = 1; bot <= DRAWS; ++bot)
    {
        both += static_cast<double>(Error(bot, 7, 1.0f, 500000)) * Error(bot + 1, 7, 1.0f, 500000);
        enemies += static_cast<double>(Error(bot, 7, 1.0f, 500000)) * Error(bot, 8, 1.0f, 500000);
        together += Error(bot, 7, 1.0f, 500000) != Error(bot, 7, 1.0f, 501000) ? 1 : 0;
    }
    Check(std::abs(both / DRAWS) < 0.03, "each bot has an opinion of its own");
    Check(std::abs(enemies / DRAWS) < 0.03, "of each enemy");
    double const share = static_cast<double>(together) / DRAWS;
    Check(share > 0.07 && share < 0.10, "only one in twelve changes its mind in the same second");

    // What it thinks of the way to an enemy says nothing about what it thinks of the enemy
    double kinds = 0.0;
    for (uint32 bot = 1; bot <= DRAWS; ++bot)
        kinds += static_cast<double>(Error(bot, 7, 1.0f, 500000)) *
                 Judgement::ErrorOf(bot, 7, Judgement::Kind::Reach, 1.0f, 500000);
    Check(std::abs(kinds / DRAWS) < 0.03, "each kind has a draw of its own");
    Check(Judgement::SpreadOf(Judgement::Kind::Reach, 20) == Judgement::REACH_SPREAD, "and a size of its own");
}

void Choices()
{
    Check(Wrong(99, 1.0f) == 0.0, "the top is never wrong");
    double const close = Wrong(20, 2.5f);
    double const wide = Wrong(20, 30.0f);
    Check(close > 0.40 && close < 0.50, "a close call goes wrong nearly every other time at 20");
    Check(wide > 0.04 && wide < 0.12, "a clear one seldom");
    Check(Wrong(80, 30.0f) < 0.001, "and never at 80");
    Check(Wrong(50, 7.5f) < Wrong(20, 7.5f) && Wrong(80, 7.5f) < Wrong(50, 7.5f), "more skill errs less");

    // An enemy the bot cannot act on stays behind one it can, whatever it thinks of it
    bool sound = true;
    for (uint32 bot = 1; bot <= DRAWS; ++bot)
    {
        std::array<TargetRules::Facts, 2> enemies;
        enemies[0].unit = 1;
        enemies[0].extra = Error(bot, 1, 30.0f, 500000);
        enemies[1].unit = 2;
        enemies[1].passes = 0.0f;
        enemies[1].extra = Error(bot, 2, 30.0f, 500000);
        sound = sound && TargetRules::Pick(enemies, TargetRules::NONE, false, 0).index == 0;
    }
    Check(sound, "never an enemy that takes no damage");
}
}  // namespace

int main()
{
    Size();
    Opinion();
    Choices();
    std::printf("judgement: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
