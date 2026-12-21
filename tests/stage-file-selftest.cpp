/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the stage's case file (src/Bot/Debug/StageFile.h, awareness-4 AU41): the lines the hub's
// `scene.js stage` writes (a case with a goal or "- - -", the trailing time and source, words a later version adds),
// the units in order with the holder first, the tracks per unit, and the faults that keep a list from being staged.
#include <iostream>
#include <sstream>
#include <string>

#include "StageFile.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    if (condition)
    {
        ++passed;
        return;
    }

    ++failed;
    std::cout << "FAIL: " << name << "\n";
}

StageFile::Parsed ParseText(std::string const& text)
{
    std::istringstream in(text);
    return StageFile::Parse(in);
}

// Lines as `scene.js stage w8` wrote them (2026-12-22), shortened to two units, plus a second case without a goal
std::string const SAMPLE =
    "case murloc-camp 0 -9841.70 -483.10 31.93 -1.42 7 100 0 -9839.78 -487.25 31.18 1797431996000 "
    "lab31-20261216-131653/20261216-144153-Stellena-theattack.jsonl\r\n"
    "unit 46 10 -9847.46 -522.91 25.13 0.00 standing 0 -9847.46 -522.91 25.13\n"
    "unit 524 7 -9849.21 -451.36 33.91 1.93 wandering 5 -9847.47 -448.34 34.01\n"
    "track 1 500 -9849.00 -451.00 33.90\n"
    "track 1 1000 -9848.50 -450.40 33.95\n"
    "\n"
    "# a comment\n"
    "case wolf-slope 0 -9220.13 443.62 91.83 2.88 9 80 1 - - - 1797492938000 lab31/x.jsonl holder=525\n"
    "unit 525 5 -9200.00 440.00 90.00 0.00 wandering 10 -9201.00 441.00 90.00\n";
}  // namespace

int main()
{
    StageFile::Parsed const p = ParseText(SAMPLE);
    Check(p.faults.empty(), "the sample has no fault");
    Check(p.cases.size() == 2, "two cases");
    if (p.cases.size() == 2)
    {
        StageFile::Case const& a = p.cases[0];
        Check(a.name == "murloc-camp" && a.map == 0 && a.level == 7 && a.healthPct == 100 && !a.mounted,
              "the first case's name, map, level, health, not mounted");
        Check(a.x < -9841.6f && a.x > -9841.8f && a.o < -1.41f && a.o > -1.43f, "place and a negative heading");
        Check(a.hasGoal && a.goalZ > 31.1f && a.goalZ < 31.2f, "the goal read");
        Check(a.tMs == 1797431996000ULL && a.source.find("Stellena") != std::string::npos,
              "the trailing time and source (a carriage return dropped)");
        Check(a.units.size() == 2 && a.units[0].entry == 46 && a.units[0].level == 10, "the holder first");
        Check(a.units[1].motion == "wandering" && a.units[1].wander == 5.0f && a.units[1].homeZ > 34.0f,
              "a unit's motion, wander and home");
        Check(a.units[0].track.empty() && a.units[1].track.size() == 2 && a.units[1].track[1].dtMs == 1000,
              "tracks go to their unit");
        StageFile::Case const& b = p.cases[1];
        Check(!b.hasGoal && b.mounted && b.healthPct == 80 && b.units.size() == 1,
              "no goal, mounted, health 80, a word after the source left alone");
    }

    Check(ParseText("case a 0 1 2 3 0 7 100 0 - - -\n").faults.size() == 1, "a case without time and source");
    Check(ParseText("unit 46 10 1 2 3 0 standing 0 1 2 3\n").faults.size() == 1, "a unit before any case");
    Check(ParseText("case a 0 1 2 3 0 7 100 0 - - - 1 s\ntrack 0 10 1 2 3\n").faults.size() == 1, "a track of no unit");
    Check(ParseText("case a 0 1 2 3 0 7 100 0 - - - 1 s\nunit 46 10 1 2 3 0 standing 0 1 2 3\n"
                    "track 0 900 1 2 3\ntrack 0 800 1 2 3\n")
                  .faults.size() == 1,
          "a track that goes back in time");
    Check(ParseText("case a 0 1 2 3 0 0 100 0 - - - 1 s\n").faults.size() == 1, "level 0");
    Check(ParseText("case a 0 1 2 3 0 7 101 0 - - - 1 s\n").faults.size() == 1, "health above 100");
    Check(ParseText("hello\n").faults.size() == 1, "an unknown line");
    Check(ParseText("").cases.empty() && ParseText("").faults.empty(), "an empty file is an empty list");
    StageFile::Parsed const faulty = ParseText("case a 0 1 2 3 0 7 100 0 - - - 1 s\nbad\n");
    Check(faulty.faults.size() == 1 && faulty.faults[0].rfind("line 2:", 0) == 0, "a fault names its line");

    Check(StageFile::IsListName("w8") && StageFile::IsListName("stage-check"), "list names");
    Check(!StageFile::IsListName("") && !StageFile::IsListName("../w8") && !StageFile::IsListName("W8") &&
              !StageFile::IsListName("a/b") && !StageFile::IsListName(std::string(49, 'a')),
          "no path, no capitals, not empty, not too long");
    Check(StageFile::NeedsYes(571, false) && StageFile::NeedsYes(36, true) && !StageFile::NeedsYes(0, false) &&
              !StageFile::NeedsYes(1, false) && !StageFile::NeedsYes(530, false),
          "instances and Northrend need the user's yes, the open world of 0, 1 and 530 does not");

    std::cout << "stage-file: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
