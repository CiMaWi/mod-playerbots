/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// PvP survival VR3 (AnswerRules.h): every survival tool of the class tables is classed as the fixture says, from the
// effects the client's data gives it (tests/fixtures/survival-tools.txt); fit, overlap, the order of answers and the
// saving of big ones.

#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "AnswerRules.h"

using namespace AnswerRules;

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

bool Near(float value, float expected) { return std::fabs(value - expected) <= 0.001f; }

std::string KindWord(Kind kind)
{
    constexpr std::array<char const*, 8> WORDS = {"none",   "control",   "escape",    "heal",
                                                  "absorb", "reduction", "avoidance", "immunity"};
    return WORDS[static_cast<std::size_t>(kind)];
}

std::vector<std::string> Split(std::string const& line, char mark)
{
    std::vector<std::string> parts;
    std::istringstream in(line);
    std::string part;
    while (std::getline(in, part, mark))
        parts.push_back(part);
    return parts;
}

void Tools(std::string const& path)
{
    std::ifstream file(path);
    std::string line;
    int rows = 0;
    while (std::getline(file, line))
    {
        if (line.empty() || line[0] == '#')
            continue;
        std::vector<std::string> const parts = Split(line, '|');
        if (parts.size() != 7)
        {
            Check(false, "a row of seven parts: " + line);
            continue;
        }
        ++rows;
        Facts facts;
        facts.firstRank = static_cast<std::uint32_t>(std::stoul(parts[0]));
        facts.cooldownMs = static_cast<std::uint32_t>(std::stoul(parts[1]));
        facts.channeled = std::stoi(parts[2]) != 0;
        facts.casts = std::stoi(parts[3]) != 0;
        std::size_t index = 0;
        for (std::string const& effect : Split(parts[4], ';'))
        {
            std::istringstream words(effect);
            Effect& into = facts.effects[index++];
            words >> into.effect >> into.aura >> into.amount >> into.misc >> into.onEnemy;
        }
        std::istringstream words(parts[5]);
        std::string kind, size, walk, speed;
        std::uint32_t schools = 0;
        float share = 0.0f;
        words >> kind >> schools >> share >> size >> walk >> speed;
        Tool const tool = ToolOf(facts);
        Check(KindWord(tool.kind) == kind, "kind " + kind + ", got " + KindWord(tool.kind) + ":" + parts[6]);
        Check(tool.schools == schools, "schools, got " + std::to_string(tool.schools) + ":" + parts[6]);
        Check(Near(tool.share, share), "share, got " + std::to_string(tool.share) + ":" + parts[6]);
        Check(tool.big == (size == "big"), "size " + size + ":" + parts[6]);
        Check(tool.stops == (walk == "stops"), "walk " + walk + ":" + parts[6]);
        Check(tool.instant == (speed == "instant"), "speed " + speed + ":" + parts[6]);
        // pvp-2 VZ10: Power Word: Shield, Ice Barrier, Barkskin, Shamanistic Rage, Cloak of Shadows, Anti-Magic Shell
        bool const small = facts.firstRank == 17 || facts.firstRank == 11426 || facts.firstRank == 22812 ||
                           facts.firstRank == 30823 || facts.firstRank == 31224 || facts.firstRank == 48707;
        Check(tool.lesser == small, std::string(small ? "small" : "not small") + ":" + parts[6]);
    }
    Check(rows >= 40, "the fixture has its rows: " + std::to_string(rows));
}

void Choice()
{
    Tool const evasion{Kind::Avoidance, PHYSICAL, 0.5f, true};
    Tool const cloak{Kind::Avoidance, MAGIC, 0.9f};
    Tool const wall{Kind::Reduction, 0, 0.6f, true};
    Tool const bark{Kind::Reduction, 0, 0.2f};
    Tool const block{Kind::Immunity, 0, 1.0f, true, true};
    Tool const fear{Kind::Control};
    Tool const heal{Kind::Heal};

    Check(Fits(evasion, 1.0f) && Fits(evasion, 0.6f) && !Fits(evasion, 0.5f), "fit: a physical tool");
    Check(Fits(cloak, 0.0f) && Fits(cloak, 0.4f) && !Fits(cloak, 0.5f), "fit: a magic tool");
    Check(Fits(wall, 0.0f) && Fits(wall, 1.0f) && Fits(heal, 0.5f), "fit: a tool of no school always");

    std::array<Protection, 1> const barked{{{0, 0.2f}}};
    std::array<Protection, 1> const warded{{{PHYSICAL, 1.0f}}};
    std::array<Protection, 2> const both{{{0, 0.4f}, {MAGIC, 0.9f}}};
    Check(Near(TakenAway({}, 0.5f), 0.0f), "overlap: nothing runs");
    Check(TakenAway(barked, 1.0f) >= STRONG_SHARE - 0.001f, "overlap: a fifth is strong");
    Check(TakenAway(warded, 1.0f) == 1.0f && TakenAway(warded, 0.0f) == 0.0f, "overlap: a ward of the other school");
    Check(Near(TakenAway(both, 0.0f), 0.94f), "overlap: two work one after another");

    Check(StepOf(fear) == Step::Control && StepOf(bark) == Step::Small && StepOf(wall) == Step::Big &&
              StepOf(block) == Step::Immunity,
          "order: the steps");
    Check(StepOf(Tool{Kind::Immunity, PHYSICAL, 1.0f, false}) == Step::Small, "order: a short immunity is small");

    Check(Near(LiveAfter(wall, 4.0f, 0.1f, 1.0f, 0.0f, 1), 10.0f), "after: less damage, a longer life");
    Check(Near(LiveAfter(evasion, 4.0f, 0.1f, 0.0f, 0.0f, 1), 4.0f), "after: the wrong school changes nothing");
    Check(Near(LiveAfter(heal, 4.0f, 0.1f, 1.0f, 0.25f, 1), 6.5f), "after: a heal");
    Check(Near(LiveAfter(fear, 4.0f, 0.1f, 1.0f, 0.0f, 1), 8.0f) &&
              Near(LiveAfter(fear, 4.0f, 0.1f, 1.0f, 0.0f, 2), 4.0f),
          "after: a hold helps against one");
    Check(LiveAfter(block, 1.0f, 0.5f, 0.5f, 0.0f, 3) >= 20.0f, "after: an immunity");
    Check(Enough(6.5f, PUSH_SECONDS) && !Enough(6.0f, PUSH_SECONDS), "enough: past the push");

    Check(Saves(wall, true, 10000) && !Saves(wall, true, SAVE_MS) && !Saves(wall, false, 10000) &&
              !Saves(bark, true, 10000),
          "saving: a big one, early in a match");
}
}  // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::cout << "answer-rules: the fixture is the first argument\n";
        return 1;
    }
    Tools(argv[1]);
    Choice();
    std::cout << "answer-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
