/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of src/Ai/World/Rpg/ObjectiveTable.h (outdoor-pvp-objectives)

#include <cstdint>
#include <iostream>
#include <string>

#include "ObjectiveCatalogRules.h"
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

// The loaded world as the table describes it
struct TableWorld
{
    float RadiusOf(std::uint32_t entry) const
    {
        for (AreaRow const& row : AREAS)
            for (Point const& point : row.points)
                if (point.entry == entry)
                    return 80.0f;
        return 0.0f;
    }

    std::optional<QuestFacts> QuestOf(std::uint32_t id) const
    {
        for (AreaRow const& row : AREAS)
            for (ObjectiveQuest const& quest : row.quests)
                if (quest.id == id)
                    return QuestFacts{quest.side == SIDE_ALLIANCE, quest.side == SIDE_HORDE, quest.repeats,
                                      row.minLevel};
        return std::nullopt;
    }

    std::optional<TriggerFacts> TriggerOf(std::uint32_t id) const
    {
        for (AreaRow const& row : AREAS)
            for (Depot const& depot : row.depots)
                if (depot.trigger == id)
                    return TriggerFacts{row.map, depot.x, depot.y};
        return std::nullopt;
    }

    bool HasObject(std::uint32_t entry) const { return entry != 1; }
    bool HasCreature(std::uint32_t entry) const { return entry != 1; }
    bool HasSpell(std::uint32_t id) const { return id != 1; }
};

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
        Check((row.work == Work::Carry) == (row.load.source && row.load.dropped && row.load.aura),
              name + ": carrying has a load");
        Check((row.work == Work::Carry) == row.points.empty(), name + ": every work but carrying has points");
        Check((row.work == Work::Carry) == (row.depots[SIDE_ALLIANCE].trigger && row.depots[SIDE_HORDE].trigger),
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
        Check(perSide[SIDE_ALLIANCE] == perSide[SIDE_HORDE], name + ": both sides have the same number of quests");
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
    Check(std::is_sorted(QuestIds().begin(), QuestIds().end()) && QuestIds().size() == 12,
          "the quests a visit earns, sorted");
    for (AreaRow const& row : AREAS)
        for (Point const& point : row.points)
            for (Point const& twin : row.points)
                Check(
                    &twin == &point || (!twin.credit == !point.credit && (!twin.credit || twin.credit != point.credit)),
                    std::string(row.word) + ": all its points have a credit of their own, or none has");
    Check(!RowOfZone(1), "a zone without an objective has no row");

    // The startup check: a world built from the table holds; one wrong id is named
    for (AreaRow const& row : AREAS)
        Check(!FlawOf(row, TableWorld{}), std::string(row.word) + ": the table's own world holds");
    AreaRow const& plaguelands = RowOf(Area::EasternPlaguelands);
    auto const flaw = [](AreaRow const& row, TableWorld const& world)
    {
        std::optional<Flaw> const found = FlawOf(row, world);
        return found ? std::string(found->word) + " " + std::to_string(found->id) : std::string("none");
    };
    Point const broken[] = {{1, 0.0f, 0.0f, 0.0f, "broken", {}}};
    AreaRow copy = plaguelands;
    copy.points = broken;
    Check(flaw(copy, {}) == "capture_point 1", "a wrong capture point is refused");
    ObjectiveQuest const missing[] = {{2, SIDE_ALLIANCE, false}};
    copy = plaguelands;
    copy.quests = missing;
    Check(flaw(copy, {}) == "quest 2", "a wrong quest is refused");
    ObjectiveQuest const swapped[] = {{9664, SIDE_HORDE, false}};
    copy.quests = swapped;
    Check(flaw(copy, {}) == "quest_side 9664", "a quest of the other side is refused");
    ObjectiveQuest const daily[] = {{9664, SIDE_ALLIANCE, true}};
    copy.quests = daily;
    Check(flaw(copy, {}) == "quest_repeats 9664", "a daily that is none is refused");
    copy = plaguelands;
    copy.minLevel = 40;
    Check(flaw(copy, {}) == "level 55", "a wrong level is refused");
    copy = RowOf(Area::Silithus);
    copy.depots[SIDE_HORDE].x += 50.0f;
    Check(flaw(copy, {}) == "area_trigger 4168", "a depot away from its trigger is refused");
    copy = RowOf(Area::Silithus);
    copy.load.dropped = 1;
    Check(flaw(copy, {}) == "load 1", "a load's object that is missing is refused");
    copy.load.dropped = 181597;
    copy.load.aura = 1;
    Check(flaw(copy, {}) == "load_aura 1", "a load's aura that is missing is refused");

    std::cout << "objective-table: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
