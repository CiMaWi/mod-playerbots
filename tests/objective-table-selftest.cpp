/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of src/Ai/World/Rpg/ObjectiveTable.h (outdoor-pvp-objectives)

#include <cstdint>
#include <iostream>
#include <string>

#include "ObjectiveTable.h"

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
}  // namespace

using namespace Objectives;

int main()
{
    for (std::size_t at = 0; at < AREA_COUNT; ++at)
    {
        AreaRow const& row = AREAS[at];
        std::string const name = row.word;
        Check(static_cast<std::size_t>(row.area) == at, name + ": rows stand in the enum's order");
        Check(RowOfZone(row.zone) == &row, name + ": found by its zone");
        Check(row.minLevel >= 55 && row.minLevel <= 80, name + ": a level");
        Check(row.party >= 1 && row.company >= row.party, name + ": its company holds its party");
        Check((row.work == Work::Carry) == row.points.empty(), name + ": every work but carrying has points");
        Check((row.work == Work::Carry) == (row.depots[ALLIANCE].trigger && row.depots[HORDE].trigger),
              name + ": carrying has a depot for each side");
        Check(row.points.size() <= 5, name + ": the board holds its points");
        std::size_t perSide[SIDES] = {};
        for (ObjectiveQuest const& quest : row.quests)
        {
            Check(quest.side < SIDES, name + ": a quest is a side's");
            ++perSide[quest.side];
            for (AreaRow const& other : AREAS)
                for (ObjectiveQuest const& twin : other.quests)
                    Check(&twin == &quest || twin.id != quest.id, name + ": a quest stands once");
        }
        Check(perSide[ALLIANCE] == perSide[HORDE], name + ": both sides have the same number of quests");
        for (Point const& point : row.points)
            for (AreaRow const& other : AREAS)
                for (Point const& twin : other.points)
                    Check(&twin == &point || (twin.entry != point.entry &&
                                              (!point.states.neutral || twin.states.neutral != point.states.neutral)),
                          name + ": a point stands once");
        for (std::size_t other = at + 1; other < AREA_COUNT; ++other)
            Check(AREAS[other].zone != row.zone && AREAS[other].scriptType != row.scriptType,
                  name + ": its zone and script are its own");
    }
    Check(!RowOfZone(1), "a zone without an objective has no row");

    std::cout << "objective-table: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
