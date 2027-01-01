/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the settings per side (PvP test bench VT5; Tune.h): the text form, the range check, the printer
// and the read through the row `tactics`. The parser and the printer run on a table of this test, so the proof does
// not depend on which keys are under search. The model bot has the two members Tune::Value reads of PlayerbotAI.
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Bot/Tactics /I src/Ai/World/Rpg tests/tune-selftest.cpp

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>

#include "Tune.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool pass, std::string const& name)
{
    std::printf("%s %s\n", pass ? "PASS" : "FAIL", name.c_str());
    (pass ? passed : failed)++;
}

constexpr Tune::KeyInfo TABLE[] = {
    {"a.wait", "ms", 100.0f, 2000.0f},
    {"a.share", "%", 0.0f, 100.0f},
    {"b", "yd", -5.0f, 5.0f},
};

struct Bot
{
    TestConstraints::Set testConstraints{0};
    std::shared_ptr<Tune::TuneSet const> testTune;
};

bool Refused(std::string_view text, std::string const& part)
{
    Tune::TuneSet set;
    set.mask = 7;
    std::string error;
    return !Tune::Parse(text, TABLE, set, error) && set.Empty() && error.find(part) != std::string::npos;
}

bool RoundTrip(std::string const& text)
{
    Tune::TuneSet set;
    std::string error;
    return Tune::Parse(text, TABLE, set, error) && Tune::Format(set, TABLE) == text;
}

void Text()
{
    Tune::TuneSet set;
    std::string error;
    Check(Tune::Parse("b:-2.5+a.wait:400", TABLE, set, error) && set.mask == 5 && set.values[0] == 400.0f &&
              set.values[2] == -2.5f && !set.Has(1),
          "parse: two keys, a negative and a fraction");
    Check(Tune::Format(set, TABLE) == "a.wait:400+b:-2.5", "print: the order of the table");
    Check(RoundTrip("a.wait:400+a.share:33.3+b:0.1") && RoundTrip("none") && RoundTrip("a.wait:100") &&
              RoundTrip("a.wait:2000"),
          "round trip, the ends of a range included");
    Check(Tune::Parse("none", TABLE, set, error) && set.Empty(), "parse: none is the empty set");
    Check(Refused("", "not <key>:<value>") && Refused("b", "not <key>:<value>") &&
              Refused("b:1+", "not <key>:<value>") && Refused("+b:1", "not <key>:<value>"),
          "parse: an empty entry is refused");
    Check(Refused("c:1", "unknown key 'c' (a.wait, a.share, b)") && Refused("B:1", "unknown key"),
          "parse: an unknown key is refused, names are exact");
    Check(Refused("b:1+b:2", "twice"), "parse: a key twice is refused");
    Check(Refused("b:", "not a number") && Refused("b:x", "not a number") && Refused("b:1x", "not a number") &&
              Refused("b: 1", "not a number") && Refused("b:1,a.wait:400", "not a number"),
          "parse: the value is a number and nothing else");
    Check(Refused("a.wait:99", "a.wait is 100 to 2000 ms") && Refused("a.wait:2001", "a.wait is") &&
              Refused("b:nan", "b is -5 to 5 yd") && Refused("b:inf", "b is"),
          "range: a value a human player could not have is refused");
}

void Table()
{
    for (std::size_t index = 0; index < Tune::KEY_COUNT; ++index)
    {
        Tune::KeyInfo const& key = Tune::KEYS[index];
        bool const plain = !std::string_view(key.name).empty() &&
                           std::string_view(key.name).find_first_of(":+,= ") == std::string_view::npos &&
                           std::string_view(key.name) != "none";
        bool unique = true;
        for (std::size_t other = 0; other < index; ++other)
            unique = unique && std::string_view(key.name) != Tune::KEYS[other].name;
        Check(plain && unique && key.lowest <= key.highest, std::string("table: ") + key.name);
    }
}

// The keys of the list: a rule switched on or off, and two sides with different values reading their own
void Sides()
{
    Tune::TuneSet set;
    std::string error;
    Check(Tune::Parse("flee:0", set, error) && Tune::Parse("flee:1", set, error) &&
              !Tune::Parse("flee:0.5", set, error) && set.Empty() && error == "tune: flee is 0 or 1" &&
              !Tune::Parse("flee:2", set, error),
          "switch: an on/off rule takes 0 or 1 only");

    Tune::TuneSet first;
    Tune::TuneSet second;
    bool const parsed =
        Tune::Parse("flee:0+chase.lag:600", first, error) && Tune::Parse("chase.lag:100", second, error);
    Bot sideA;
    Bot sideB;
    sideA.testConstraints = sideB.testConstraints = TestConstraints::TACTICS;
    sideA.testTune = std::make_shared<Tune::TuneSet const>(first);
    sideB.testTune = std::make_shared<Tune::TuneSet const>(second);
    Check(parsed && !Tune::Value(&sideA, Tune::Key::Flee, true) && Tune::Value(&sideB, Tune::Key::Flee, true) &&
              Tune::Value(&sideA, Tune::Key::ChaseLag, 300u) == 600u &&
              Tune::Value(&sideB, Tune::Key::ChaseLag, 300u) == 100u,
          "sides: each reads its own values, a key it does not have gives the default");

    sideA.testTune = std::make_shared<Tune::TuneSet const>();
    Check(Tune::Parse("slow.mate:0", second, error), "switch: slow.mate");
    sideB.testTune = std::make_shared<Tune::TuneSet const>(second);
    Check(Tune::Value(&sideA, Tune::Key::SlowMate, true) && !Tune::Value(&sideB, Tune::Key::SlowMate, true),
          "sides: slow.mate off on one side only");

    sideA.testTune = std::make_shared<Tune::TuneSet const>();
    Check(Tune::Parse("def.sees:0", second, error), "switch: def.sees");
    sideB.testTune = std::make_shared<Tune::TuneSet const>(second);
    Check(Tune::Value(&sideA, Tune::Key::DefSees, true) && !Tune::Value(&sideB, Tune::Key::DefSees, true),
          "sides: def.sees off on one side only");

    constexpr Tune::KeyInfo MANY[Tune::CAPACITY] = {};
    static_assert(std::size(MANY) == 64);
    Tune::TuneSet high;
    high.mask = std::uint64_t{1} << 63;
    Check(high.Has(63) && !high.Has(31), "capacity: the set holds 64 keys");
}

void Read()
{
    Tune::Key const key = static_cast<Tune::Key>(0);
    Tune::TuneSet set;
    set.mask = 1;
    set.values[0] = 2.6f;

    Bot bot;
    Check(Tune::Value(&bot, key, 7.0f) == 7.0f && Tune::Value(&bot, key, 7u) == 7u, "read: no row, the default");
    bot.testConstraints = TestConstraints::TACTICS;
    Check(Tune::Value(&bot, key, 7.0f) == 7.0f, "read: the row without settings, the default");
    bot.testTune = std::make_shared<Tune::TuneSet const>(set);
    Check(Tune::Value(&bot, key, 7.0f) == 2.6f && Tune::Value(&bot, key, 7u) == 3u && Tune::Value(&bot, key, false),
          "read: the set value; an integer is rounded, a switch is on for a value not 0");
    bot.testConstraints = TestConstraints::NOFIGHT;
    Check(Tune::Value(&bot, key, 7.0f) == 7.0f, "read: the row off, the default again");
    bot.testConstraints = TestConstraints::TACTICS;
    bot.testTune = std::make_shared<Tune::TuneSet const>();
    Check(Tune::Value(&bot, key, 7.0f) == 7.0f, "read: a key not in the set, the default");
}
}  // namespace

int main()
{
    Text();
    Table();
    Read();
    Sides();
    std::printf("tune: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
