// Standalone check of the PvP harness's comp parser and roster draws (src/Bot/Debug/PvpTestRoster.h, PvP test bench
// VT3): the 50 expected draws were made with the draw code as it was before the move, so a seed still gives the same
// roster; then the parser's answers.
#include <cstdint>
#include <iostream>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "PvpTestRoster.h"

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

// The fixed pool, teams and cases the recorded draws were made with
struct FixtureCase
{
    uint32_t Seed;
    uint32_t Launched;
    std::set<uint32_t> InUse;
    std::set<uint32_t> Played;  // bots a real player plays with: no draw takes them
};

char const* const FixtureComps =
    "warlock/affliction+priest/shadow;Mage/fire+mage/frost;dk/unholy+paladin/holy+druid/restoration;"
    "warrior/arms+shaman/resto+rogue/subtlety+hunter/marks+priest/disc";

constexpr uint32_t FixtureCandidateCount = 90;
constexpr uint32_t FixtureTeamCount = 7;

// Guid, class, spec and item level of the i-th candidate (1-based); classes by the core's ids
struct FixtureBot
{
    uint32_t Number;
    uint8_t ClassId;
    char const* Spec;
    uint32_t ItemLevel;
};

inline FixtureBot FixtureBotAt(uint32_t number)
{
    struct Build
    {
        uint8_t ClassId;
        char const* Spec;
    };
    static Build const builds[] = {{9, "afflic"}, {5, "shadow"}, {8, "fire"},  {8, "frost"}, {6, "unholydps"},
                                   {2, "holy"},   {11, "resto"}, {1, "arms"},  {7, "resto"}, {4, "subtle"},
                                   {3, "marks"},  {5, "disc"},   {9, "destro"}};
    Build const& build = builds[(number * 5 + number / 13) % 13];
    return {number, build.ClassId, build.Spec, 3000 + (number * 7919) % 211};
}

inline std::vector<uint32_t> FixtureTeam(uint32_t index)
{
    return {100 + index * 2, 101 + index * 2 + (index % 3 == 0 ? 1 : 0)};
}

inline FixtureCase FixtureCaseAt(uint32_t index)
{
    FixtureCase test;
    test.Seed = 1000 + index * 2654435761u;
    test.Launched = index;
    for (uint32_t number = 1; number <= FixtureCandidateCount + FixtureTeamCount * 2; ++number)
    {
        uint32_t const id = number <= FixtureCandidateCount ? number : number - FixtureCandidateCount + 99;
        if ((id * 31 + index) % 11 == 0)
            test.InUse.insert(id);
        else if ((id * 17 + index * 3) % 13 == 0)
            test.Played.insert(id);
    }

    // A few cases with a pool that is nearly all busy
    if (index % 17 == 5)
    {
        for (uint32_t number = 4; number <= FixtureCandidateCount + 20; ++number)
            test.InUse.insert(number);
    }

    return test;
}

// Case 0-29 comps draws, 30-39 bots draws (2v2, 3v3, 5v5), 40-49 teams draws
constexpr uint32_t FixtureCompCases = 30;
constexpr uint32_t FixtureBotCases = 40;
constexpr uint32_t FixtureCases = 50;

char const* const ExpectedDraws[FixtureCases] = {
    "b41,b90 / b18,b54",
    "b85,b34 / b21,b57",
    "b29,b37,b50 / b6,b65,b14",
    "b4,b76,b25,b2,b10 / b68,b12,b89,b38,b74",
    "b18,b31 / b82,b8",
    "wait: mage/fire free 1/2 (7 in the pool), mage/frost free 0/2 (7 in the pool)",
    "b24,b42,b55 / b88,b19,b78",
    "b22,b12,b48,b43,b15 / b45,b40,b25,b84,b79",
    "b77,b13 / b41,b90",
    "b85,b39 / b44,b75",
    "b70,b65,b9 / b6,b1,b73",
    "b27,b81,b48,b38,b15 / b63,b58,b25,b2,b79",
    "b36,b90 / b59,b54",
    "b44,b16 / b21,b80",
    "b47,b60,b50 / b24,b37,b14",
    "b86,b12,b48,b66,b15 / b22,b76,b25,b38,b56",
    "b18,b31 / b82,b54",
    "b67,b34 / b44,b57",
    "b24,b37,b14 / b88,b1,b78",
    "b27,b35,b53,b20,b79 / b63,b12,b89,b84,b56",
    "b18,b90 / b82,b13",
    "b21,b11 / b44,b75",
    ("wait: deathknight/unholydps free 0/2 (7 in the pool), paladin/holy free 1/2 (7 in the pool), druid/resto free "
     "0/2 "
     "(7 in the pool)"),
    "b4,b40,b71,b20,b15 / b68,b76,b7,b84,b79",
    "b77,b72 / b41,b49",
    "b3,b11 / b67,b75",
    "b29,b42,b50 / b6,b19,b14",
    "b27,b12,b25,b66,b51 / b4,b76,b89,b2,b10",
    "b82,b90 / b59,b54",
    "b21,b39 / b85,b11",
    "b41,b79 / b8,b86",
    "b20,b86,b28 / b73,b70,b63",
    "b77,b56,b17,b34,b20 / b40,b88,b30,b26,b85",
    "b10,b61 / b7,b23",
    "b73,b18,b75 / b47,b26,b82",
    "b33,b84,b21,b50,b52 / b14,b83,b66,b19,b54",
    "b16,b86 / b78,b80",
    "b16,b89,b71 / b43,b29,b5",
    "b6,b66,b22,b65,b45 / b64,b73,b2,b20,b62",
    "none",
    "t1 / t2",
    "t3 / t0",
    "t1 / t5",
    "t0 / t3",
    "t3 / t1",
    "t0 / t3",
    "t3 / t1",
    "t4 / t2",
    "t5 / t0",
    "t0 / t5",
};

struct Candidate
{
    uint32_t Guid;
    std::string Name;
    uint8_t ClassId;
    std::string Spec;
    uint32_t ItemLevel;
};

struct Team
{
    std::string Label;
    std::vector<uint32_t> Members;
};

std::string Name(uint32_t number) { return "b" + std::to_string(number); }

// One draw as PvpTestMgr::DrawRoster makes it: "side A / side B", "wait: <shortage>" or "none"
std::string Draw(uint32_t index, std::vector<std::vector<PvpTestCompSlot>> const& comps)
{
    FixtureCase const test = FixtureCaseAt(index);
    auto const usable = [&test](uint32_t id) { return !test.Played.count(id); };
    std::string sideA;
    std::string sideB;
    auto const add = [](std::string& side, std::string const& name) { side += side.empty() ? name : "," + name; };
    std::vector<uint32_t> ids;
    std::vector<Candidate> candidates;
    for (uint32_t number = 1; number <= FixtureCandidateCount; ++number)
    {
        FixtureBot const bot = FixtureBotAt(number);
        candidates.push_back({number, Name(number), bot.ClassId, bot.Spec, bot.ItemLevel});
        ids.push_back(number);
    }

    if (index < FixtureCompCases)
    {
        std::vector<std::pair<Candidate const*, Candidate const*>> picks;
        std::string const shortage = PvpTestRoster::DrawComp(comps[test.Launched % comps.size()], candidates,
                                                             test.InUse, test.Seed, usable, picks);
        if (!shortage.empty())
            return "wait: " + shortage;

        for (auto const& pick : picks)
        {
            add(sideA, pick.first->Name);
            add(sideB, pick.second->Name);
        }
    }
    else if (index < FixtureBotCases)
    {
        size_t const sizes[] = {2, 3, 5};
        size_t const perSide = sizes[index % 3];
        std::vector<uint32_t> const drawn = PvpTestRoster::DrawBots(ids, test.InUse, perSide, test.Seed, usable);
        if (drawn.empty())
            return "none";

        for (size_t place = 0; place < drawn.size(); ++place)
            add(place < perSide ? sideA : sideB, Name(drawn[place]));
    }
    else
    {
        std::vector<Team> teams;
        for (uint32_t team = 0; team < FixtureTeamCount; ++team)
            teams.push_back({"t" + std::to_string(team), FixtureTeam(team)});

        size_t first = 0;
        size_t second = 0;
        if (!PvpTestRoster::DrawTeams(teams, test.InUse, test.Seed, first, second))
            return "none";

        sideA = teams[first].Label;
        sideB = teams[second].Label;
    }

    return sideA + " / " + sideB;
}
}  // namespace

int main()
{
    using PvpTestRoster::ParseComps;

    std::vector<std::vector<PvpTestCompSlot>> comps;
    std::string error;
    for (std::string const& comp : PvpTestUtil::Split(FixtureComps, ';'))
    {
        uint8_t const size = static_cast<uint8_t>(PvpTestUtil::Split(comp, '+').size());
        Check(ParseComps(comp, size, comps, error), "comp parses: " + comp);
    }

    for (uint32_t index = 0; index < FixtureCases; ++index)
    {
        std::string const got = Draw(index, comps);
        Check(got == ExpectedDraws[index], "draw " + std::to_string(index) + ": " + got);
    }

    // The long names give the engine's spec names, several comps come in order
    std::vector<std::vector<PvpTestCompSlot>> parsed;
    Check(ParseComps(" Warlock/Destruction + death-knight/blood ;priest/disc+druid/feral", 2, parsed, error) &&
              parsed.size() == 2 && PvpTestRoster::SlotText(parsed[0][0]) == "warlock/destro" &&
              PvpTestRoster::SlotText(parsed[0][1]) == "deathknight/blooddps" &&
              PvpTestRoster::SlotText(parsed[1][1]) == "druid/feraldps",
          "long names and spaces");
    Check(!ParseComps("mage/holy+mage/fire", 2, parsed, error) &&
              error == "Bad comp slot 'mage/holy' (class/spec, e.g. warlock/afflic)",
          "bad slot: " + error);
    Check(!ParseComps("mage/fire+mage/frost", 3, parsed, error) &&
              error == "Comp 'mage/fire+mage/frost' has 2 slots, a 3v3 match needs 3",
          "wrong size: " + error);
    std::vector<std::vector<PvpTestCompSlot>> none;
    Check(!ParseComps(" ; ", 2, none, error) && error == "A comps pool lists at least one comp", "empty: " + error);
    Check(PvpTestRoster::ClassName(10).empty() && PvpTestRoster::ClassName(12).empty() &&
              PvpTestRoster::ClassName(11) == "druid",
          "class names");

    std::cout << "pvp-test-roster: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
