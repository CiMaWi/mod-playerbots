/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the line-up strengths (src/Bot/Factory/CompStrength.h): the file as the hub's tools/comp-fit.js
// writes it, what is refused, unknown specs, pairs and rosters above the team size. Exit code 1 on a failed check.
#include <cmath>
#include <iostream>
#include <string>

#include "CompStrength.h"

namespace
{
int failed = 0;
int checks = 0;

void Check(bool ok, std::string const& what)
{
    ++checks;
    if (ok)
        return;
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

void Near(float value, float want, std::string const& what)
{
    Check(std::fabs(value - want) < 1e-5f, what + ": " + std::to_string(value) + ", want " + std::to_string(want));
}

std::string const File = R"({
  "format": 2,
  "levelCap": 80,
  "build": "7b6bfa566",
  "generatedAt": "2026-12-23T12:00:00Z",
  "sizes": [
    {
      "size": 2,
      "matches": 14000,
      "specs": {
        "mage/fire": -0.1,
        "mage/frost": 0.3,
        "priest/disc": 0.5,
        "rogue/subtle": 2e-1
      },
      "pairs": {
        "mage/frost+priest/disc": -0.05,
        "priest/disc+rogue/subtle": 0.25
      }
    },
    {
      "size": 3,
      "matches": 13000,
      "specs": {
        "mage/frost": 0.1
      },
      "pairs": {}
    }
  ]
}
)";

std::string With(std::string const& from, std::string const& to)
{
    std::string text = File;
    return text.replace(text.find(from), from.size(), to);
}

void Refused(std::string const& text, std::string const& what)
{
    CompStrength::Table table;
    table.Build = "kept";
    std::string error;
    Check(!CompStrength::Parse(text, table, error) && !error.empty() && table.Build == "kept" && table.Sizes.empty(),
          "refused: " + what);
}
}  // namespace

int main()
{
    CompStrength::Table table;
    std::string error;
    Check(CompStrength::Parse(File, table, error), "the file is read: " + error);
    Check(table.LevelCap == 80 && table.Build == "7b6bfa566" && table.GeneratedAt == "2026-12-23T12:00:00Z", "head");
    Check(table.Sizes.size() == 2 && table.Sizes[2].Matches == 14000 && table.Sizes[2].Specs.size() == 4 &&
              table.Sizes[2].Pairs.size() == 2 && table.Sizes[3].Specs.size() == 1 && table.Sizes[3].Pairs.empty(),
          "sizes");
    Check(CompStrength::Parse(With("\"levelCap\": 80", "\"levelCap\": 70, \"more\": {\"a\": [1, 2]}"), table, error) &&
              table.LevelCap == 70,
          "another cap is read (the server compares it), unknown keys are passed over");
    CompStrength::Parse(File, table, error);

    Refused("", "a missing or empty file");
    Refused(File.substr(0, File.size() / 2), "half a file");
    Refused(File + "x", "text after the end");
    Refused(With("\"format\": 2", "\"format\": 1"), "the old format");
    Refused(With("\"size\": 2", "\"size\": 4"), "a team size that no arena has");
    Refused(With("0.3", "30"), "a number out of range");
    Refused(With("0.3", "\"x\""), "a name in the place of a number");
    Refused(With("0.3", "nan"), "not a number");
    Refused("{\"format\": 2, \"sizes\": []}", "no sizes");
    Refused(std::string(100000, '['), "lists without an end");

    CompStrength::SizeTable const& two = table.Sizes[2];
    Near(CompStrength::SpecStrength(two, "mage/frost"), 0.3f, "a spec");
    Near(CompStrength::SpecStrength(two, "mage"), 0.1f, "a class alone is the mean of its specs");
    Near(CompStrength::SpecStrength(two, "mage/arcane"), 0.0f, "an unknown spec is an average one");
    Near(CompStrength::SpecStrength(two, "mag"), 0.0f, "half a class name is no class");
    Near(CompStrength::SpecStrength(two, ""), 0.0f, "no name");
    Near(CompStrength::PairStrength(two, "rogue/subtle", "priest/disc"), 0.25f, "a pair, in either order");
    Near(CompStrength::PairStrength(two, "priest/disc", "rogue/subtle"), 0.25f, "a pair, in either order");
    Near(CompStrength::PairStrength(two, "mage/fire", "rogue/subtle"), 0.0f, "an unseen pair");

    Near(CompStrength::AddedStrength(two, 2, {"priest/disc"}, "rogue/subtle"), 0.45f, "a partner of its own kind");
    Near(CompStrength::AddedStrength(two, 2, {}, "rogue/subtle"), 0.2f, "the first member");
    Near(CompStrength::AddedStrength(two, 2, {"priest/disc", "mage/fire"}, "rogue/subtle"), 0.2f + 0.125f,
         "two partners for one place count half each");
    Near(CompStrength::Strength(two, {"priest/disc", "rogue/subtle"}), 0.95f, "a whole team");
    Near(CompStrength::Strength(two, {"priest/disc"}) +
             CompStrength::AddedStrength(two, 2, {"priest/disc"}, "mage/frost"),
         CompStrength::Strength(two, {"mage/frost", "priest/disc"}), "built one by one, a team has the same strength");
    Near(CompStrength::Chance(0.0f), 0.5f, "even");
    Check(CompStrength::Chance(0.5f) > 0.6f && CompStrength::Chance(-0.5f) < 0.4f, "stronger wins more");

    std::cout << "comp-strength: " << checks - failed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
