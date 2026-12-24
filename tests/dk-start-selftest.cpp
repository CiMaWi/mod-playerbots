/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the Death Knight start's table (src/Bot/DeathKnightStartRules.h, global progression GP48): every
// race with a Death Knight has its race quest (quest_template.AllowableRaces is the race's bit, read 2026-12-08) and a
// capital of its own faction; the chain of each race holds 46 distinct quests, the faction's quest last; the worn gear
// fills distinct slots with at least one option each; the rewards worn and carried are distinct items. Every wait ends:
// a failed index build is not waited for, and the teleports out of Ebon Hold are bounded.
#include <algorithm>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <set>
#include <string>

#include "DeathKnightStartRules.h"

using namespace DeathKnightStartRules;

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

struct RaceRow
{
    uint8_t race;
    bool alliance;
    uint32_t allowableRaces;  // the race quest's AllowableRaces in the world DB
};

constexpr RaceRow RaceRows[] = {
    {1, true, 1},   {2, false, 2}, {3, true, 4},    {4, true, 8},     {5, false, 16},
    {6, false, 32}, {7, true, 64}, {8, false, 128}, {10, false, 512}, {11, true, 1024},
};

constexpr uint32_t AllianceZones[] = {1519, 1537, 1657, 3557};
constexpr uint32_t HordeZones[] = {1637, 1497, 1638, 3487};
}  // namespace

int main()
{
    Check(Races.size() == std::size(RaceRows), "one race start per Death Knight race");
    std::set<uint32_t> raceQuests;
    for (RaceRow const& row : RaceRows)
    {
        std::string const name = "race " + std::to_string(row.race);
        RaceStart const* start = RaceStartOf(row.race);
        Check(start != nullptr, name + ": has a start");
        if (!start)
            continue;

        raceQuests.insert(start->quest);
        Check((1u << (row.race - 1)) == row.allowableRaces, name + ": its race quest is the race's bit");
        uint32_t const* zones = row.alliance ? AllianceZones : HordeZones;
        Check(std::find(zones, zones + 4, start->capitalZone) != zones + 4, name + ": a capital of its faction");

        std::vector<uint32_t> const chain = ChainQuests(row.race, row.alliance);
        Check(chain.size() == 46, name + ": 46 quests");
        std::vector<uint32_t> after;
        for (uint32_t const quest : QuestsAfterLightOfDawn(row.alliance))
            after.push_back(quest);
        Check(after.back() == chain.back(), name + ": The Light of Dawn's rest ends with the faction's quest");
        Check(std::find(after.begin(), after.end(), LightOfDawnQuest) == after.end() &&
                  std::all_of(after.begin(), after.end(), [&chain](uint32_t quest)
                              { return std::find(chain.begin(), chain.end(), quest) != chain.end(); }),
              name + ": the rest is of the chain, after The Light of Dawn");
        Check(std::set<uint32_t>(chain.begin(), chain.end()).size() == chain.size(), name + ": no quest twice");
        Check(!chain.empty() && chain.back() == FactionQuest(row.alliance), name + ": the faction's quest last");
        Check(std::count(chain.begin(), chain.end(), start->quest) == 1, name + ": its race quest once");
        Check(std::count(chain.begin(), chain.end(), FactionQuest(!row.alliance)) == 0,
              name + ": not the other faction's quest");
    }

    Check(raceQuests.size() == Races.size(), "every race has a quest of its own");
    Check(RaceStartOf(9) == nullptr && ChainQuests(9, false).empty(), "no start for a race without Death Knights");
    Check(std::find(CommonQuests.begin(), CommonQuests.end(), 12718u) == CommonQuests.end(),
          "the repeatable 12718 is left out");

    std::set<uint8_t> slots;
    std::set<uint32_t> items;
    uint32_t itemCount = 0;
    for (Gear const& gear : Worn)
    {
        slots.insert(gear.slot);
        Check(OptionCount(gear) >= 1, "slot " + std::to_string(gear.slot) + ": an option");
        Check(gear.options[0] != 0, "slot " + std::to_string(gear.slot) + ": options packed from the front");
        for (uint32_t item : gear.options)
            if (item)
            {
                items.insert(item);
                ++itemCount;
            }
    }

    for (uint32_t item : Carried)
    {
        items.insert(item);
        ++itemCount;
    }

    Check(slots.size() == Worn.size(), "each worn slot once");
    Check(items.size() == itemCount, "no reward item twice");
    Check(itemCount == 21, "21 reward items (16 slots, the choices' 3 extra, 2 carried)");

    Check(WaitsForIndex(false, false), "an index still building is waited for");
    Check(!WaitsForIndex(true, false), "a built index is not waited for");
    Check(!WaitsForIndex(false, true), "a failed build is not waited for");

    Check(NextWayOut(false, false, 0) == WayOut::Outside, "outside Ebon Hold the creation ends");
    Check(NextWayOut(false, false, MaxTeleports) == WayOut::Outside, "the last teleport's arrival counts");
    Check(NextWayOut(true, true, 0) == WayOut::NoInn, "bound in Ebon Hold: no way out");
    uint32_t teleports = 0;
    while (teleports <= MaxTeleports && NextWayOut(true, false, teleports) == WayOut::Teleport)
        ++teleports;
    Check(teleports == MaxTeleports && teleports > 0, "aborted transfers: MaxTeleports attempts");
    Check(NextWayOut(true, false, teleports) == WayOut::TeleportsSpent, "then the creation gives up");

    std::cout << "dk-start: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
