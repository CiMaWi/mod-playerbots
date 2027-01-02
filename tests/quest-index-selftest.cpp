/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the planner's quest index (travel plan WT13a): records, eligibility, chain links, givers and
// camps, objective areas and their cap, the camp-to-hub rule, guards against bad points, determinism, the memory
// estimate and the build time of a full-size synthetic world; and the quest statistics (QuestStats.h): bands,
// median, merge, the column text, the book's event rules and its use from several threads.
// Build (Git Bash, module root): clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg tests/quest-index-selftest.cpp

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <random>
#include <string>
#include <thread>

#include "QuestExecRules.h"
#include "QuestIndex.h"
#include "QuestStats.h"

using namespace Planner;

namespace
{
constexpr std::uint32_t MAP_A = 0;
constexpr std::uint32_t MAP_B = 1;
constexpr std::uint32_t ZONE_TOWN = 12;
constexpr std::uint32_t AREA_TOWN = 87;
constexpr std::uint32_t ZONE_FAR = 40;
constexpr std::uint32_t MARSHAL = 1001;  // gives the chain start and most quests
constexpr std::uint32_t DEPUTY = 1002;   // ends 1 and 2, gives 2
constexpr std::uint32_t SIGN = 2001;     // a gameobject giving the breadcrumb
constexpr std::uint32_t RANGER = 1003;   // far camp: chain end, exclusive group
constexpr std::uint32_t ORC = 1004;      // map B
constexpr std::uint32_t TWIN = 1005;     // two spawns, two maps
constexpr std::uint32_t FARMER = 1006;   // the filler quests
constexpr std::uint32_t WOLF = 5000;     // five spawn groups
constexpr std::uint32_t GHOST = 5001;    // no spawns, no POI
constexpr std::uint32_t CRATE = 6000;    // an object target
constexpr std::uint32_t PELT = 9000;     // an item objective with a POI
constexpr std::uint32_t TRIGGER = 77;
constexpr std::uint32_t FILLERS = 16;
constexpr std::uint32_t FILLER_FIRST = 100;
constexpr std::uint32_t FILLER_TARGET = 7000;
constexpr std::uint32_t ALLIANCE_RACES = 0x44D;
constexpr std::uint8_t HUMAN = 1;
constexpr std::uint8_t ORC_RACE = 2;
constexpr std::uint8_t WARRIOR = 1;
constexpr std::uint8_t PALADIN = 2;
constexpr int FULL_QUESTS = 9000;
constexpr int FULL_TARGET_SPAWNS = 120000;
constexpr float NAN_F = std::numeric_limits<float>::quiet_NaN();
constexpr float INF_F = std::numeric_limits<float>::infinity();
constexpr float HUGE_F = 1e30f;
constexpr long long GUARD_MS = 5000;  // load-proof; a lost clamp to the occupied cells costs about 4e9 lookups

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

QuestRecord Quest(std::uint32_t id, std::int32_t level, std::uint32_t minLevel)
{
    QuestRecord quest;
    quest.id = id;
    quest.level = level;
    quest.minLevel = minLevel;
    quest.zoneOrSort = static_cast<std::int32_t>(ZONE_TOWN);
    quest.xpBase = 100 * id;
    quest.copperReward = static_cast<std::int32_t>(10 * id);
    return quest;
}

QuestObjective Objective(ObjectiveKind kind, std::uint32_t target, std::uint32_t count, std::int32_t poiIndex)
{
    return {kind, target, count, poiIndex, {}};
}

// Map A: the town camp (Marshal, Deputy, a sign) at (100, 100); the ranger 1400 yd east; the farmer far out. Map B:
// the orc. The twin stands on both maps. Wolves in five groups (two on map B), crates near the town
QuestGather Synthetic()
{
    QuestGather in;
    auto add = [&in](QuestRecord quest) { in.quests.push_back(std::move(quest)); };
    auto relate = [&in](std::uint32_t quest, std::uint32_t entry, bool ender, bool object = false)
    { in.relations.push_back({quest, entry, object, ender}); };

    QuestRecord first = Quest(1, 5, 1);
    first.raceMask = ALLIANCE_RACES;
    first.nextInChain = 2;
    add(first);
    QuestRecord second = Quest(2, 6, 2);
    second.prev = 1;
    add(second);
    QuestRecord third = Quest(3, 8, 4);
    third.prev = 2;
    add(third);
    QuestRecord crumb = Quest(5, 7, 3);
    crumb.breadcrumbFor = 3;
    add(crumb);
    QuestRecord elite = Quest(10, 12, 10);
    elite.type = QuestType::ELITE;
    elite.flags = QuestFlag::ELITE;
    elite.objectives.push_back(Objective(ObjectiveKind::Object, CRATE, 2, 0));
    add(elite);
    QuestRecord group = Quest(11, 12, 10);
    group.suggestedPlayers = 3;
    group.flags = QuestFlag::GROUP;
    add(group);
    QuestRecord daily = Quest(12, 10, 8);
    daily.flags = QuestFlag::DAILY | QuestFlag::REPEATABLE;
    add(daily);
    QuestRecord paladin = Quest(13, 10, 8);
    paladin.classMask = 1u << (PALADIN - 1);
    paladin.maxLevel = 20;
    add(paladin);
    QuestRecord wolves = Quest(20, 9, 6);
    wolves.objectives.push_back(Objective(ObjectiveKind::Kill, WOLF, 10, 0));
    add(wolves);
    QuestRecord pelts = Quest(21, 9, 6);
    pelts.objectives.push_back(Objective(ObjectiveKind::Item, PELT, 5, POI_FIRST_ITEM));
    add(pelts);
    QuestRecord ghost = Quest(22, 9, 6);
    ghost.objectives.push_back(Objective(ObjectiveKind::Kill, GHOST, 1, 0));
    ghost.objectives.back().talk = {TalkHow::Select, 2871, 0, 1};  // WT35f: the gather's talk credit
    add(ghost);
    QuestRecord left = Quest(30, 15, 12);
    left.exclusiveGroup = 30;
    add(left);
    QuestRecord right = Quest(31, 15, 12);
    right.exclusiveGroup = 30;
    add(right);
    QuestRecord raid = Quest(40, 60, 58);
    raid.type = QuestType::RAID;
    raid.flags = QuestFlag::RAID;
    add(raid);
    QuestRecord dungeon = Quest(41, 30, 25);
    dungeon.type = QuestType::DUNGEON;
    dungeon.flags = QuestFlag::DUNGEON;
    add(dungeon);
    QuestRecord pvp = Quest(42, 30, 25);
    pvp.type = QuestType::PVP;
    pvp.flags = QuestFlag::PVP;
    add(pvp);
    add(Quest(50, 20, 15));
    add(Quest(60, 20, 15));  // started by an item: no giver
    QuestRecord scaled = Quest(12000, -1, 1);
    add(scaled);

    for (std::uint32_t q : {1u, 10u, 11u, 12u, 13u, 20u, 21u, 22u})
        relate(q, MARSHAL, false);
    relate(1, DEPUTY, true);
    relate(2, DEPUTY, false);
    relate(2, DEPUTY, true);
    relate(5, SIGN, false, true);
    for (std::uint32_t q : {3u, 30u, 31u})
        relate(q, RANGER, false);
    relate(3, RANGER, true);
    relate(5, RANGER, true);
    for (std::uint32_t q : {40u, 41u, 42u})
        relate(q, ORC, false);
    relate(50, TWIN, false);
    relate(12000, MARSHAL, false);
    relate(999, MARSHAL, false);  // a relation to an unknown quest is ignored

    in.places.push_back({MAP_A, 100.0f, 100.0f, 10.0f, MARSHAL, false, ZONE_TOWN, AREA_TOWN});
    in.places.push_back({MAP_A, 130.0f, 110.0f, 10.0f, DEPUTY, false, ZONE_TOWN, AREA_TOWN});
    in.places.push_back({MAP_A, 110.0f, 140.0f, 10.0f, SIGN, true, ZONE_TOWN, AREA_TOWN});
    in.places.push_back({MAP_A, 1500.0f, 100.0f, 20.0f, RANGER, false, ZONE_FAR, ZONE_FAR});
    in.places.push_back({MAP_B, 0.0f, 0.0f, 0.0f, ORC, false, 0, 0});  // unresolved
    in.places.push_back({MAP_A, 2000.0f, 2000.0f, 0.0f, TWIN, false, ZONE_FAR, ZONE_FAR});
    in.places.push_back({MAP_B, 500.0f, 500.0f, 0.0f, TWIN, false, 0, 0});
    in.places.push_back({MAP_A, 3000.0f, 3000.0f, 0.0f, FARMER, false, ZONE_FAR, ZONE_FAR});
    in.places.push_back(in.places.front());  // a duplicate spawn record collapses
    in.unresolved = 2;

    for (std::uint32_t i = 0; i < FILLERS; ++i)
    {
        QuestRecord filler = Quest(FILLER_FIRST + i, 25, 20);
        filler.objectives.push_back(Objective(ObjectiveKind::Kill, FILLER_TARGET + i, 3, 0));
        add(filler);
        relate(FILLER_FIRST + i, FARMER, false);
        in.targets.push_back({FILLER_TARGET + i, false, MAP_A, 3100.0f + 10.0f * static_cast<float>(i), 3100.0f, 0.0f});
    }

    // Wolves: 6 spawns at (500, 500), 3 at (1500, 1500), 2 on map B, single ones at (2500, 2500) and (3500, 500)
    for (int i = 0; i < 6; ++i)
        in.targets.push_back({WOLF, false, MAP_A, 480.0f + 8.0f * static_cast<float>(i), 500.0f, 5.0f});
    for (int i = 0; i < 3; ++i)
        in.targets.push_back({WOLF, false, MAP_A, 1500.0f, 1490.0f + 10.0f * static_cast<float>(i), 5.0f});
    in.targets.push_back({WOLF, false, MAP_B, 900.0f, 900.0f, 5.0f});
    in.targets.push_back({WOLF, false, MAP_B, 920.0f, 900.0f, 5.0f});
    in.targets.push_back({WOLF, false, MAP_A, 2500.0f, 2500.0f, 5.0f});
    in.targets.push_back({WOLF, false, MAP_A, 3500.0f, 500.0f, 5.0f});
    in.targets.push_back({CRATE, true, MAP_A, 300.0f, 300.0f, 0.0f});
    in.targets.push_back({CRATE, true, MAP_A, 320.0f, 300.0f, 0.0f});

    in.pois.push_back({21,
                       POI_FIRST_ITEM,
                       MAP_A,
                       {{800.0f, 800.0f}, {900.0f, 800.0f}, {900.0f, 900.0f}, {800.0f, 900.0f}},
                       {3.0f, 3.0f, 3.0f, 3.0f}});
    in.pois.push_back({21, POI_TURNIN, MAP_A, {{100.0f, 100.0f}}, {1.0f}});
    in.pois.push_back({20, 0, MAP_A, {{0.0f, 0.0f}}, {0.0f}});  // a POI for a target with spawns: the spawns win
    in.triggers.push_back({12, TRIGGER, MAP_A, 400.0f, 400.0f, 0.0f, 10.0f});
    in.triggers.push_back({998, TRIGGER + 1, MAP_A, 0.0f, 0.0f, 0.0f, 5.0f});  // unknown quest: ignored
    return in;
}

std::uint32_t PlaceOf(QuestIndex const& index, std::uint32_t entry, std::uint32_t map)
{
    for (std::uint32_t i = 0; i < index.places.size(); ++i)
        if (index.places[i].entry == entry && index.places[i].mapId == map)
            return i;
    return NO_CAMP;
}

bool SameIndex(QuestIndex const& a, QuestIndex const& b)
{
    if (a.quests.size() != b.quests.size() || a.places.size() != b.places.size() || a.camps.size() != b.camps.size())
        return false;
    for (std::size_t i = 0; i < a.quests.size(); ++i)
    {
        QuestRecord const& qa = a.quests[i];
        QuestRecord const& qb = b.quests[i];
        if (qa.id != qb.id || qa.givers != qb.givers || qa.enders != qb.enders ||
            qa.objectives.size() != qb.objectives.size())
            return false;
        for (std::size_t o = 0; o < qa.objectives.size(); ++o)
        {
            std::vector<AreaPoint> const& aa = qa.objectives[o].areas;
            std::vector<AreaPoint> const& ab = qb.objectives[o].areas;
            if (aa.size() != ab.size())
                return false;
            for (std::size_t k = 0; k < aa.size(); ++k)
                if (aa[k].x != ab[k].x || aa[k].y != ab[k].y || aa[k].points != ab[k].points)
                    return false;
        }
    }
    for (std::size_t i = 0; i < a.camps.size(); ++i)
        if (a.camps[i].places != b.camps[i].places || a.camps[i].quests != b.camps[i].quests ||
            a.camps[i].x != b.camps[i].x)
            return false;
    return true;
}

void Records(QuestIndex const& idx)
{
    QuestIndexStats const& s = idx.stats;
    Check(s.quests == 19 + FILLERS, "quests: 19 named + 16 fillers (" + std::to_string(s.quests) + ")");
    Check(s.places == 8 && s.unresolved == 2, "8 places (a duplicate collapsed), 2 unresolved carried");
    Check(s.givers == 8 && s.enders == 2, "8 giver places, 2 ender places");
    Check(s.withoutGiver == 1, "one quest without a giver (60)");
    QuestRecord const* elite = idx.Find(10);
    Check(elite && elite->level == 12 && elite->minLevel == 10 && elite->type == QuestType::ELITE &&
              elite->Has(QuestFlag::ELITE) && !elite->Has(QuestFlag::GROUP) && elite->xpBase == 1000 &&
              elite->copperReward == 100,
          "record fields carried (level, min level, type, flags, xp, money)");
    Check(idx.Find(11) && idx.Find(11)->Has(QuestFlag::GROUP) && idx.Find(11)->suggestedPlayers == 3, "group quest");
    Check(idx.Find(12) && idx.Find(12)->Has(QuestFlag::DAILY), "daily quest");
    Check(idx.Find(40) && idx.Find(40)->Has(QuestFlag::RAID) && idx.Find(41)->Has(QuestFlag::DUNGEON) &&
              idx.Find(42)->Has(QuestFlag::PVP),
          "raid, dungeon and PvP flags");
    Check(idx.Find(12000) && idx.Find(12000)->level == -1, "a scaling quest keeps level -1");
    Check(!idx.Find(999) && !idx.Find(0) && !idx.Find(4), "unknown ids are absent");
    bool sorted = true;
    for (std::size_t i = 1; i < idx.quests.size(); ++i)
        sorted = sorted && idx.quests[i - 1].id < idx.quests[i].id;
    Check(sorted, "quests ascend by id");
}

void Eligibility(QuestIndex const& idx)
{
    QuestRecord const& first = *idx.Find(1);
    Check(Eligible(first, HUMAN, WARRIOR, 1) && !Eligible(first, ORC_RACE, WARRIOR, 1), "race mask");
    QuestRecord const& paladin = *idx.Find(13);
    Check(Eligible(paladin, ORC_RACE, PALADIN, 8) && !Eligible(paladin, HUMAN, WARRIOR, 8), "class mask");
    Check(!Eligible(paladin, HUMAN, PALADIN, 7) && !Eligible(paladin, HUMAN, PALADIN, 21) &&
              Eligible(paladin, HUMAN, PALADIN, 20),
          "minimum and maximum level");
    Check(!Eligible(first, 0, WARRIOR, 10) && Eligible(*idx.Find(10), 0, 0, 10), "race 0 fails a mask, passes none");
}

// WT36a: Eligible reads the capability refusal of the race's side, and the invariant over the fixture index (with an
// escort and a one-sided talk added): for every record, race, class and level Eligible is the template's limits and
// "the executor refuses nothing for the race's side". Mutants: Eligible without the refusal, the sides swapped
using EligibleFn = bool (*)(QuestRecord const&, std::uint8_t, std::uint8_t, std::uint8_t);

bool Limits(QuestRecord const& quest, std::uint8_t race, std::uint8_t cls, std::uint8_t level)
{
    auto const allows = [](std::uint32_t mask, std::uint8_t id)
    { return !mask || (id >= 1 && id <= 32 && (mask & (1u << (id - 1)))); };
    return allows(quest.raceMask, race) && allows(quest.classMask, cls) && level >= quest.minLevel &&
           (!quest.maxLevel || level <= quest.maxLevel);
}

// The mismatches of `eligible` against the rule over the records; `refusedPairs` counts (record, side) refused
std::uint32_t FeedMismatches(std::vector<QuestRecord> const& quests, EligibleFn eligible, std::uint32_t& refusedPairs)
{
    std::uint32_t mismatches = 0;
    refusedPairs = 0;
    for (QuestRecord const& quest : quests)
        for (std::uint8_t race = 1; race <= 11; ++race)
        {
            std::uint8_t const side = SideOfRace(race);
            if (side >= SIDES)
                continue;
            bool const refused = QuestExec::FirstRefusal(quest, side).act == QuestExec::Act::Refused;
            refusedPairs += refused && race <= 2 ? 1 : 0;  // human, orc: once per side
            for (std::uint8_t cls = 1; cls <= 11; ++cls)
                for (std::uint8_t level = 1; level <= 80; level += 3)
                    mismatches += eligible(quest, race, cls, level) != (Limits(quest, race, cls, level) && !refused);
        }
    return mismatches;
}

void Capability(QuestIndex const& idx)
{
    QuestRecord quest = *idx.Find(10);
    quest.refused[0] = static_cast<std::uint8_t>(QuestExec::Work::Item) + 1;
    Check(!Eligible(quest, HUMAN, WARRIOR, 10) && Eligible(quest, ORC_RACE, WARRIOR, 10) &&
              Eligible(quest, 0, WARRIOR, 10),
          "a quest refused for the Alliance: no human takes it, an orc and race 0 (no side) still may");
    Check(SideOfRace(HUMAN) == 0 && SideOfRace(ORC_RACE) == 1 && SideOfRace(10) == 1 && SideOfRace(11) == 0 &&
              SideOfRace(9) == SIDES && SideOfRace(0) == SIDES,
          "the sides of the races (the goblin and race 0 have none)");

    std::vector<QuestRecord> quests = idx.quests;
    QuestRecord escort = *idx.Find(10);
    escort.id = 900;
    escort.event = QuestEvent::Escort;
    QuestRecord talk = *idx.Find(10);
    talk.id = 901;
    talk.objectives.assign(1, QuestObjective{ObjectiveKind::Kill, WOLF, 1, 0, {}});
    talk.objectives[0].talk = {TalkHow::Unknown, 0, 0, 1};  // friendly to the Alliance only
    quests.push_back(escort);
    quests.push_back(talk);
    QuestExec::MarkRefusals(quests);
    Check(quests.back().refused[0] == static_cast<std::uint8_t>(QuestExec::Work::Talk) + 1 && !quests.back().refused[1],
          "the one-sided talk is refused for the Alliance only");
    std::uint32_t refusedPairs = 0;
    std::uint32_t const real = FeedMismatches(quests, Eligible, refusedPairs);
    Check(real == 0 && refusedPairs >= 3, "invariant: Eligible is the limits and no refusal, over " +
                                              std::to_string(quests.size()) + " records (" +
                                              std::to_string(refusedPairs) + " refused record sides)");
    std::uint32_t unused = 0;
    Check(FeedMismatches(quests, Limits, unused) > 0, "mutant: Eligible without the refusal is caught");
    Check(FeedMismatches(
              quests,
              [](QuestRecord const& q, std::uint8_t race, std::uint8_t cls, std::uint8_t level)
              {
                  std::uint8_t const side = SideOfRace(race);
                  return Limits(q, race, cls, level) &&
                         !RefusedFor(q, side < SIDES ? static_cast<std::uint8_t>(1 - side) : side);
              },
              unused) > 0,
          "mutant: the sides swapped is caught");
}

void Chains(QuestIndex const& idx)
{
    Check(idx.Find(2)->prev == 1 && idx.Find(3)->prev == 2 && idx.Find(1)->nextInChain == 2, "chain links stored");
    std::vector<std::uint32_t> const& afterFirst = idx.Unlocks(1);
    std::vector<std::uint32_t> const& afterSecond = idx.Unlocks(2);
    Check(afterFirst == std::vector<std::uint32_t>{2}, "Unlocks(1) = {2} (prev and next in chain, once)");
    Check(afterSecond == std::vector<std::uint32_t>{3} && idx.Unlocks(3).empty(),
          "Unlocks(2) = {3}, the end opens none");
    Check(idx.Find(5)->breadcrumbFor == 3, "the breadcrumb leads to 3");
    Check(idx.Find(30)->exclusiveGroup == 30 && idx.Find(31)->exclusiveGroup == 30, "the exclusive group");
}

void Givers(QuestIndex const& idx)
{
    std::uint32_t const marshal = PlaceOf(idx, MARSHAL, MAP_A);
    std::uint32_t const deputy = PlaceOf(idx, DEPUTY, MAP_A);
    std::uint32_t const sign = PlaceOf(idx, SIGN, MAP_A);
    Check(marshal != NO_CAMP && deputy != NO_CAMP && sign != NO_CAMP && idx.places[sign].isObject, "places found");
    Check(idx.QuestsGivenAt(marshal) == std::vector<std::uint32_t>{1, 10, 11, 12, 13, 20, 21, 22, 12000},
          "the marshal gives 9 quests");
    Check(idx.QuestsEndedAt(deputy) == std::vector<std::uint32_t>{1, 2}, "the deputy ends 1 and 2");
    Check(idx.Find(1)->givers == std::vector<std::uint32_t>{marshal} &&
              idx.Find(1)->enders == std::vector<std::uint32_t>{deputy},
          "quest 1: giver and ender");
    Check(idx.Find(50)->givers.size() == 2, "the twin gives quest 50 on both maps");
    Check(idx.GiversNear(MAP_A, 100.0f, 100.0f, 50.0f) == std::vector<std::uint32_t>{marshal, deputy, sign},
          "GiversNear 50 yd: nearest first");
    Check(idx.GiversNear(MAP_A, 100.0f, 100.0f, 35.0f).size() == 2, "GiversNear 35 yd: two");
    Check(idx.GiversNear(MAP_B, 0.0f, 0.0f, 10.0f).size() == 1 && idx.GiversNear(7, 0.0f, 0.0f, 100.0f).empty(),
          "GiversNear per map; an unknown map is empty");
    Check(idx.QuestsGivenAt(9999).empty() && idx.QuestsOfGiverCluster(9999).empty(), "out-of-range indices are empty");
}

void Camps(QuestIndex const& idx)
{
    Check(idx.stats.camps == 6, "six camps (" + std::to_string(idx.stats.camps) + ")");
    std::uint32_t const camp = idx.places[PlaceOf(idx, MARSHAL, MAP_A)].camp;
    Check(camp != NO_CAMP && idx.camps[camp].places.size() == 3 && idx.camps[camp].zoneId == ZONE_TOWN,
          "the town camp holds the marshal, the deputy and the sign");
    Check(idx.QuestsOfGiverCluster(camp) == std::vector<std::uint32_t>{1, 2, 5, 10, 11, 12, 13, 20, 21, 22, 12000},
          "the town camp gives 11 quests");
    Check(idx.camps[idx.places[PlaceOf(idx, ORC, MAP_B)].camp].zoneId == 0, "an unresolved camp has zone 0");
    std::vector<Nearby> const nearest = idx.NearestCamps(MAP_A, 1400.0f, 100.0f, 20.0f, 2);
    Check(nearest.size() == 2 && nearest[0].index == idx.places[PlaceOf(idx, RANGER, MAP_A)].camp,
          "NearestCamps: the ranger's first");
    Check(idx.NearestCamps(MAP_A, 1400.0f, 100.0f, 20.0f, 5, 200.0f).size() == 1, "NearestCamps within 200 yd");
}

void Objectives(QuestIndex const& idx)
{
    std::vector<QuestObjective> const& wolves = idx.Find(20)->objectives;
    Check(wolves.size() == 1 && wolves[0].areas.size() == MAX_OBJECTIVE_AREAS,
          "five wolf groups capped at " + std::to_string(MAX_OBJECTIVE_AREAS));
    if (wolves.size() == 1 && wolves[0].areas.size() == MAX_OBJECTIVE_AREAS)
    {
        std::vector<AreaPoint> const& a = wolves[0].areas;
        Check(a[0].points == 6 && a[1].points == 3 && a[2].points == 2 && a[3].points == 1,
              "largest groups first: 6, 3, 2, 1");
        Check(a[0].x == 496.0f && a[0].y == 500.0f && a[0].radius == 24.0f,
              "the first area's place (the spawn nearest the centre, the lower of two as near) and radius");
        Check(a[2].mapId == MAP_B && a[3].x == 2500.0f, "the map B group; of two singles the lower position stays");
    }
    std::vector<QuestObjective> const& pelts = idx.Find(21)->objectives;
    Check(pelts.size() == 2 && pelts[0].kind == ObjectiveKind::Item && pelts[0].areas.size() == 1 &&
              pelts[0].areas[0].x == 800.0f && pelts[0].areas[0].y == 800.0f &&
              std::fabs(pelts[0].areas[0].radius - 141.42f) < 0.1f,
          "an item objective takes its POI polygon: a floored point (four as near the centre: the lowest)");
    Check(pelts.size() == 2 && pelts[1].kind == ObjectiveKind::Turnin && pelts[1].areas.size() == 1 &&
              pelts[1].placeFrom == PlaceFrom::Poi && pelts[1].areas[0].z == 1.0f,
          "without an ender spawn the floored turn-in POI makes the Turnin objective");
    Check(idx.Find(10)->objectives[0].areas.size() == 1 && idx.Find(10)->objectives[0].areas[0].points == 2,
          "an object target's spawns");
    std::vector<QuestObjective> const& explore = idx.Find(12)->objectives;
    Check(explore.size() == 1 && explore[0].kind == ObjectiveKind::Explore && explore[0].target == TRIGGER &&
              explore[0].areas.size() == 1 && explore[0].areas[0].radius == 10.0f &&
              explore[0].placeFrom == PlaceFrom::Trigger,
          "an area trigger makes an Explore objective, placed by its trigger");
    Check(idx.Find(22)->objectives.size() == 1 && idx.Find(22)->objectives[0].areas.empty(),
          "a target without spawns or POI has no area");
    QuestObjective const& ghost = idx.Find(22)->objectives[0];
    Check(ghost.talk.how == TalkHow::Select && ghost.talk.menu == 2871 && ghost.talk.option == 0 &&
              QuestExec::WorkOf(ghost, 0) == QuestExec::Work::Talk &&
              QuestExec::WorkOf(ghost, 1) == QuestExec::Work::Kill,
          "the gather's talk credit stays on the kill objective: talked to by its friendly side (WT35f)");
    // WT33b: quests 1, 2, 3 and 5 have ender spawns, so each gets a Turnin objective at them
    Check(idx.stats.objectives == FILLERS + 10 && idx.stats.withoutArea == 1 && idx.stats.turnins == 5,
          "objectives " + std::to_string(idx.stats.objectives) + ", without area " +
              std::to_string(idx.stats.withoutArea));
}

void Hubs(QuestIndex const& idx)
{
    // A small hub on the town camp; a wide hub (services 80 yd apart along x) around the ranger's camp at its edge
    GatherInput services;
    std::uint32_t entry = 1;
    for (int i = 0; i < 5; ++i)
        services.spawns.push_back({MAP_A, 100.0f + 10.0f * static_cast<float>(i), 110.0f, 10.0f, entry++,
                                   NpcFlag::VENDOR, 1, ZONE_TOWN, AREA_TOWN, 0, false});
    for (int i = 0; i < 12; ++i)
        services.spawns.push_back({MAP_A, 1500.0f + 80.0f * static_cast<float>(i), 100.0f, 20.0f, entry++,
                                   NpcFlag::VENDOR, 1, ZONE_FAR, ZONE_FAR, 0, false});
    PlannerIndexes const hubs = PlannerIndexes::Build(services);
    Check(hubs.hubs.size() == 2 && hubs.hubs[1].radius > HUB_CORE_YARDS, "two hubs, the second wider than its core");
    std::optional<Nearby> const town = CampHub(idx.camps[idx.places[PlaceOf(idx, MARSHAL, MAP_A)].camp], hubs);
    Check(town && town->index == 0, "the town camp joins the town hub");
    Check(!CampHub(idx.camps[idx.places[PlaceOf(idx, RANGER, MAP_A)].camp], hubs),
          "the ranger's camp at the wide hub's edge joins none");
    Check(!CampHub(idx.camps[idx.places[PlaceOf(idx, FARMER, MAP_A)].camp], hubs), "the farmer's camp joins none");
}

void Guards(QuestIndex const& idx)
{
    auto const start = std::chrono::steady_clock::now();
    Check(idx.GiversNear(MAP_A, NAN_F, 100.0f, 50.0f).empty() && idx.GiversNear(MAP_A, 100.0f, INF_F, 50.0f).empty() &&
              idx.GiversNear(MAP_A, 100.0f, 100.0f, INF_F).empty() &&
              idx.GiversNear(MAP_A, 100.0f, 100.0f, NAN_F).empty() &&
              idx.GiversNear(MAP_A, 100.0f, 100.0f, -5.0f).empty(),
          "GiversNear: NaN, inf and negative input give none");
    Check(idx.GiversNear(MAP_A, HUGE_F, 100.0f, 50.0f).empty() && idx.GiversNear(MAP_A, -HUGE_F, 100.0f, 50.0f).empty(),
          "GiversNear: 1e30 gives none");
    Check(idx.GiversNear(MAP_A, 100.0f, 100.0f, HUGE_F).size() == 6, "GiversNear: a 1e30 yd radius is every giver");
    Check(
        idx.NearestCamps(MAP_A, NAN_F, 0.0f, 0.0f, 3).empty() && idx.NearestCamps(MAP_A, 0.0f, 0.0f, INF_F, 3).empty(),
        "NearestCamps: NaN and inf give none");
    Check(idx.NearestCamps(MAP_A, HUGE_F, 0.0f, 0.0f, 3).size() == 3, "NearestCamps: 1e30 still answers");
    long long const ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    Check(ms < GUARD_MS, "the guard queries return at once (" + std::to_string(ms) + " ms)");
}

void Determinism(QuestIndex const& idx, QuestGather const& input)
{
    Check(SameIndex(idx, QuestIndex::Build(input)), "two builds are equal");
    QuestGather shuffled = input;
    std::mt19937 rng(777);
    std::shuffle(shuffled.quests.begin(), shuffled.quests.end(), rng);
    std::shuffle(shuffled.relations.begin(), shuffled.relations.end(), rng);
    std::shuffle(shuffled.places.begin(), shuffled.places.end(), rng);
    std::shuffle(shuffled.targets.begin(), shuffled.targets.end(), rng);
    std::shuffle(shuffled.pois.begin(), shuffled.pois.end(), rng);
    std::shuffle(shuffled.triggers.begin(), shuffled.triggers.end(), rng);
    Check(SameIndex(idx, QuestIndex::Build(shuffled)), "the build does not depend on the input order");
}

// GP8: a tier-1 set (Northrend closed, Hellfire closed on Outland's map; the zone resolver puts Outland's x < 0 in
// Eversong) takes every quest place, target, source spawn, POI and trigger there out of the gather and nothing else
constexpr std::uint32_t OUTLAND = 530;
constexpr std::uint32_t NORTHREND = 571;
constexpr std::uint32_t HELLFIRE = 3483;
constexpr std::uint32_t EVERSONG = 3430;
constexpr std::uint32_t PORTAL_TRIGGER = 4354;
constexpr std::uint32_t ELF = 1101;     // Eversong's giver
constexpr std::uint32_t HERALD = 1102;  // Hellfire's giver
constexpr std::uint32_t LYNX = 1103;    // a kill target in both lands and in Northrend

void AddLockTestPlaces(QuestGather& in, bool closed)
{
    QuestRecord lynxes = Quest(70001, 8, 5);
    lynxes.objectives.push_back(Objective(ObjectiveKind::Kill, LYNX, 4, 0));
    in.quests.push_back(lynxes);
    in.quests.push_back(Quest(70002, 60, 58));
    in.relations.push_back({70001, ELF, false, false});
    in.relations.push_back({70001, ELF, false, true});
    in.relations.push_back({70002, HERALD, false, false});
    in.places.push_back({OUTLAND, -800.0f, 300.0f, 20.0f, ELF, false, EVERSONG, EVERSONG});
    in.places.push_back({OUTLAND, 50.0f, 50.0f, 0.0f, HERALD, false, 0, 0});  // unresolved: open
    in.targets.push_back({LYNX, false, OUTLAND, -700.0f, 400.0f, 15.0f});
    in.targets.push_back({LYNX, false, OUTLAND, -690.0f, 410.0f, 15.0f});
    in.sources.spawns.push_back({LYNX, false, OUTLAND, -700.0f, 400.0f, 15.0f});
    in.pois.push_back({70001, 0, OUTLAND, {{-650.0f, 420.0f}, {-600.0f, 420.0f}}, {NO_FLOOR, NO_FLOOR}});
    in.triggers.push_back({70001, TRIGGER + 10, OUTLAND, -720.0f, 380.0f, 15.0f, 8.0f});
    if (!closed)
        return;
    in.places.push_back({OUTLAND, 900.0f, 900.0f, 60.0f, HERALD, false, HELLFIRE, HELLFIRE});
    in.places.push_back({NORTHREND, 900.0f, 900.0f, 60.0f, HERALD, false, 3537, 3537});
    in.targets.push_back({LYNX, false, OUTLAND, 800.0f, 400.0f, 15.0f});
    in.targets.push_back({LYNX, false, NORTHREND, 800.0f, 400.0f, 15.0f});
    in.sources.spawns.push_back({LYNX, false, OUTLAND, 800.0f, 400.0f, 15.0f});
    in.sources.spawns.push_back({LYNX, false, NORTHREND, 800.0f, 400.0f, 15.0f});
    in.pois.push_back({70001, 0, OUTLAND, {{650.0f, 420.0f}}, {NO_FLOOR}});
    in.pois.push_back({70002, 0, NORTHREND, {{650.0f, 420.0f}}, {1.0f}});
    in.triggers.push_back({70001, TRIGGER + 11, OUTLAND, 720.0f, 380.0f, 15.0f, 8.0f});
    in.triggers.push_back({70002, PORTAL_TRIGGER, MAP_A, -11891.0f, -3207.0f, -15.0f, 8.0f});  // closed wherever it is
}

void Locks(QuestGather const& input)
{
    std::uint32_t asked = 0;
    std::uint32_t askedElsewhere = 0;
    ZoneAt const zoneAt = [&asked, &askedElsewhere](std::uint32_t map, float x, float, float) -> std::uint32_t
    {
        ++asked;
        askedElsewhere += map != OUTLAND ? 1 : 0;
        return map == OUTLAND ? (x < 0.0f ? EVERSONG : HELLFIRE) : 0;
    };

    QuestGather same = input;
    AddLockTestPlaces(same, true);
    QuestGather const before = same;
    QuestLeftOut const none = LeaveOutClosed(same, ContentLocks::LockSet{}, zoneAt);
    Check(none.places + none.targets + none.sources + none.pois + none.triggers == 0 && asked == 0 &&
              same.places.size() == before.places.size() && same.triggers.size() == before.triggers.size() &&
              SameIndex(QuestIndex::Build(same), QuestIndex::Build(before)),
          "the empty lock set changes nothing and asks no zone");

    ContentLocks::LockSet locks;
    locks.tier = 1;
    locks.maps.insert(NORTHREND);
    locks.CloseZone(OUTLAND, HELLFIRE);
    locks.triggers.insert(PORTAL_TRIGGER);
    QuestGather world = input;
    AddLockTestPlaces(world, true);
    QuestGather open = input;
    AddLockTestPlaces(open, false);
    QuestLeftOut const left = LeaveOutClosed(world, locks, zoneAt);
    Check(left.places == 2 && left.targets == 2 && left.sources == 2 && left.pois == 2 && left.triggers == 2,
          "tier 1 takes 2 places, targets, source spawns, POIs and triggers out");
    Check(askedElsewhere == 0, "only a map with a closed zone asks for zones");
    bool allOpen = true;
    for (QuestPlace const& place : world.places)
        allOpen = allOpen && locks.Open(place.mapId, place.zoneId);
    auto const openAt = [&locks, &zoneAt](std::uint32_t map, float x, float y, float z)
    { return locks.Open(map, locks.HasClosedZones(map) ? zoneAt(map, x, y, z) : 0); };
    for (TargetSpawn const& target : world.targets)
        allOpen = allOpen && openAt(target.mapId, target.x, target.y, target.z);
    for (SourceSpawn const& source : world.sources.spawns)
        allOpen = allOpen && openAt(source.mapId, source.x, source.y, source.z);
    for (PoiInput const& poi : world.pois)
        allOpen = allOpen && openAt(poi.mapId, poi.points.front().first, poi.points.front().second, 0.0f);
    for (TriggerInput const& trigger : world.triggers)
        allOpen =
            allOpen && locks.TriggerOpen(trigger.triggerId) && openAt(trigger.mapId, trigger.x, trigger.y, trigger.z);
    Check(allOpen, "tier 1: no quest place, target, source spawn, POI or trigger in a closed place");
    Check(world.places.size() == open.places.size() && world.targets.size() == open.targets.size() &&
              world.sources.spawns.size() == open.sources.spawns.size() && world.pois.size() == open.pois.size() &&
              world.triggers.size() == open.triggers.size(),
          "tier 1: Eversong and the open world keep all of theirs");
    QuestIndex const idx = QuestIndex::Build(world);
    Check(SameIndex(idx, QuestIndex::Build(open)), "tier 1: the index equals the build without the closed places");
    bool placesOpen = true;
    for (QuestPlace const& place : idx.places)
        placesOpen = placesOpen && locks.Open(place.mapId, place.zoneId);
    std::uint32_t const elf = PlaceOf(idx, ELF, OUTLAND);
    Check(placesOpen && elf != NO_CAMP && PlaceOf(idx, HERALD, NORTHREND) == NO_CAMP,
          "tier 1: the index keeps Eversong's giver and no closed one");
}

// GP41: tier 2's closed area, the land behind the Gate of Ahn'Qiraj (a box of Kalimdor in the open Silithus): every
// quest place, target, source spawn, POI and trigger in the box goes, the same north of the gate stays; no zone is
// asked (Silithus is open)
constexpr std::uint32_t KALIMDOR = 1;
constexpr std::uint32_t SILITHUS = 1377;
constexpr std::uint32_t SCOUT = 1104;   // a giver north of the gate, and once behind it
constexpr std::uint32_t BEETLE = 1105;  // a kill target on both sides

void AddAreaTestPlaces(QuestGather& in, bool closed)
{
    QuestRecord beetles = Quest(70003, 58, 55);
    beetles.objectives.push_back(Objective(ObjectiveKind::Kill, BEETLE, 4, 0));
    in.quests.push_back(beetles);
    in.relations.push_back({70003, SCOUT, false, false});
    in.relations.push_back({70003, SCOUT, false, true});
    in.places.push_back({KALIMDOR, -8000.0f, 1600.0f, 5.0f, SCOUT, false, SILITHUS, SILITHUS});
    in.targets.push_back({BEETLE, false, KALIMDOR, -8050.0f, 1700.0f, 5.0f});
    in.sources.spawns.push_back({BEETLE, false, KALIMDOR, -8050.0f, 1700.0f, 5.0f});
    in.pois.push_back({70003, 0, KALIMDOR, {{-8050.0f, 1700.0f}, {-8600.0f, 1500.0f}}, {NO_FLOOR, NO_FLOOR}});
    in.triggers.push_back({70003, TRIGGER + 20, KALIMDOR, -8020.0f, 1650.0f, 5.0f, 8.0f});
    if (!closed)
        return;
    in.places.push_back({KALIMDOR, -8500.0f, 1525.0f, 5.0f, SCOUT, false, SILITHUS, SILITHUS});
    in.targets.push_back({BEETLE, false, KALIMDOR, -9000.0f, 2000.0f, 5.0f});
    in.sources.spawns.push_back({BEETLE, false, KALIMDOR, -9000.0f, 2000.0f, 5.0f});
    in.pois.push_back({70003, 1, KALIMDOR, {{-9000.0f, 2000.0f}, {-8000.0f, 2000.0f}}, {NO_FLOOR, NO_FLOOR}});
    in.triggers.push_back({70003, TRIGGER + 21, KALIMDOR, -9000.0f, 2000.0f, 5.0f, 8.0f});
}

void AreaLocks(QuestGather const& input)
{
    std::uint32_t asked = 0;
    ZoneAt const zoneAt = [&asked](std::uint32_t, float, float, float) -> std::uint32_t
    {
        ++asked;
        return SILITHUS;
    };
    ContentLocks::LockSet locks;
    locks.tier = 2;
    locks.areas.push_back({KALIMDOR, -9800.0f, -8130.0f, 1000.0f, 2600.0f});
    locks.spells = {28596, 29356};

    QuestGather same = input;
    AddAreaTestPlaces(same, true);
    QuestGather const before = same;
    QuestLeftOut const none = LeaveOutClosed(same, ContentLocks::LockSet{}, zoneAt);
    Check(none.places + none.targets + none.sources + none.pois + none.triggers == 0 &&
              SameIndex(QuestIndex::Build(same), QuestIndex::Build(before)),
          "tier 2's places: the empty lock set changes nothing");

    QuestGather world = input;
    AddAreaTestPlaces(world, true);
    QuestGather open = input;
    AddAreaTestPlaces(open, false);
    QuestLeftOut const left = LeaveOutClosed(world, locks, zoneAt);
    Check(left.places == 1 && left.targets == 1 && left.sources == 1 && left.pois == 1 && left.triggers == 1 &&
              asked == 0,
          "tier 2 takes the place, target, source spawn, POI and trigger behind the gate out, asking no zone");
    bool outside = true;
    for (QuestPlace const& place : world.places)
        outside = outside && !locks.InClosedArea(place.mapId, place.x, place.y);
    for (TargetSpawn const& target : world.targets)
        outside = outside && !locks.InClosedArea(target.mapId, target.x, target.y);
    for (SourceSpawn const& source : world.sources.spawns)
        outside = outside && !locks.InClosedArea(source.mapId, source.x, source.y);
    for (PoiInput const& poi : world.pois)
        outside = outside && !locks.InClosedArea(poi.mapId, poi.points.front().first, poi.points.front().second);
    for (TriggerInput const& trigger : world.triggers)
        outside = outside && !locks.InClosedArea(trigger.mapId, trigger.x, trigger.y);
    Check(outside, "tier 2: no quest place, target, source spawn, POI or trigger behind the gate");
    QuestIndex const idx = QuestIndex::Build(world);
    Check(SameIndex(idx, QuestIndex::Build(open)) && PlaceOf(idx, SCOUT, KALIMDOR) != NO_CAMP,
          "tier 2: the index equals the build without the land behind and keeps the giver north of the gate");
}

// About lab4's size: 9000 quests, a giver and an ender each among 4000 places, two objectives each, 120k spawns
void FullSize()
{
    QuestGather in;
    std::mt19937 rng(4242);
    std::uniform_real_distribution<float> coord(-8000.0f, 8000.0f);
    for (int i = 0; i < 4000; ++i)
        in.places.push_back({static_cast<std::uint32_t>(i % 2), coord(rng), coord(rng), 0.0f,
                             static_cast<std::uint32_t>(10000 + i), false, ZONE_TOWN, AREA_TOWN});
    for (int q = 1; q <= FULL_QUESTS; ++q)
    {
        QuestRecord quest = Quest(static_cast<std::uint32_t>(q), 10, 5);
        quest.objectives.push_back(Objective(ObjectiveKind::Kill, static_cast<std::uint32_t>(20000 + q % 3000), 8, 0));
        quest.objectives.push_back(
            Objective(ObjectiveKind::Item, static_cast<std::uint32_t>(30000 + q), 4, POI_FIRST_ITEM));
        in.quests.push_back(std::move(quest));
        in.relations.push_back(
            {static_cast<std::uint32_t>(q), static_cast<std::uint32_t>(10000 + q % 4000), false, false});
        in.relations.push_back(
            {static_cast<std::uint32_t>(q), static_cast<std::uint32_t>(10000 + (q * 7) % 4000), false, true});
        in.pois.push_back({static_cast<std::uint32_t>(q), POI_FIRST_ITEM, 0, {{coord(rng), coord(rng)}}, {0.0f}});
    }
    for (int i = 0; i < FULL_TARGET_SPAWNS; ++i)
        in.targets.push_back({static_cast<std::uint32_t>(20000 + i % 3000), false, static_cast<std::uint32_t>(i % 2),
                              coord(rng), coord(rng), 0.0f});
    auto const start = std::chrono::steady_clock::now();
    QuestIndex const idx = QuestIndex::Build(std::move(in));
    long long const ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    Check(idx.stats.quests == FULL_QUESTS && idx.stats.withoutArea == 0 && idx.stats.withoutGiver == 0,
          "the full-size index is complete");
    Check(idx.stats.estimatedBytes > 0, "the memory estimate is not zero");
    std::printf(
        "QUEST index full size: %u quests, %u places, %u camps, %u objectives, built in %lld ms (unoptimised),"
        " about %.1f MB\n",
        idx.stats.quests, idx.stats.places, idx.stats.camps, idx.stats.objectives, ms,
        static_cast<double>(idx.stats.estimatedBytes) / (1024.0 * 1024.0));
}

constexpr std::uint64_t MINUTE = MS_PER_MINUTE;
constexpr std::uint32_t BOT = 42;
constexpr std::uint32_t STAT_QUEST = 783;
constexpr int STAT_THREADS = 4;
constexpr int STAT_EVENTS = 5000;  // per thread: an accept and a turn-in each
constexpr int STAT_QUESTS = 50;
constexpr int STAT_RUNS = 5;

bool Near(float a, float b) { return std::fabs(a - b) < 0.001f; }

// Bands, median, deaths per completion, merge, the over-cap sample and the column text
void StatRules()
{
    Check(LevelBandOf(0) == 0 && LevelBandOf(4) == 0 && LevelBandOf(5) == 1 && LevelBandOf(80) == 16,
          "level bands are five levels wide");
    QuestStatCell empty;
    Check(!MedianMinutes(empty) && !DeathsPerCompletion(empty) && Samples(empty) == 0, "an empty cell has no median");
    QuestStatCell cell;
    for (int i = 0; i < 2; ++i)
    {
        AddSample(cell, 30 * MINUTE);
        AddSample(cell, 60 * MINUTE);
    }
    std::optional<float> const median = MedianMinutes(cell);
    Check(median && Near(*median, 30.0f), "median of 30, 30, 60, 60 minutes is the top of the 30 minute bucket");
    QuestStatCell five;
    for (int i = 0; i < 5; ++i)
        AddSample(five, 8 * MINUTE);
    std::optional<float> const inside = MedianMinutes(five);
    Check(inside && *inside > 7.0f && *inside <= 10.0f, "median of five 8 minute samples lies in their bucket");
    QuestStatCell one;
    AddSample(one, MINUTE / 2);
    Check(MedianMinutes(one) && *MedianMinutes(one) <= 1.0f, "one half-minute sample has a median within a minute");
    QuestStatCell capped;
    Check(!AddSample(capped, SAMPLE_CAP_MS + 1) && Samples(capped) == 0, "a sample over the cap is ignored");
    Check(AddSample(capped, SAMPLE_CAP_MS) && capped.minutes[MINUTE_BUCKETS - 1] == 1, "a sample at the cap counts");
    QuestStatCell deaths;
    deaths.completed = 2;
    deaths.deaths = 3;
    Check(DeathsPerCompletion(deaths) && Near(*DeathsPerCompletion(deaths), 1.5f), "3 deaths over 2 turn-ins is 1.5");
    QuestStatCell merged = cell;
    merged.accepted = 4;
    Merge(merged, five);
    Merge(merged, deaths);
    Check(merged.accepted == 4 && merged.completed == 2 && merged.deaths == 3 && Samples(merged) == 9,
          "merge adds counts and buckets");
    QuestStatCell decoded;
    Check(DecodeMinutes(EncodeMinutes(merged), decoded) && decoded.minutes == merged.minutes,
          "the minutes column round-trips");
    QuestStatCell untouched = decoded;
    Check(!DecodeMinutes("1,2", untouched) && !DecodeMinutes("a", untouched) &&
              !DecodeMinutes(EncodeMinutes(merged) + ",1", untouched) && untouched == decoded,
          "a malformed minutes column is rejected and changes nothing");
    Check(DecodeMinutes("", untouched) && Samples(untouched) == 0, "an empty minutes column is no sample");
}

QuestStatCell CellOf(QuestStatsBook const& book, std::uint32_t questId, std::uint8_t band)
{
    for (auto const& [b, cell] : book.CellsOf(questId))
        if (b == band)
            return cell;
    return {};
}

// The event rules: bands of the accept, samples, abandons counted once, deaths, pruning, restore and the view
void StatBook()
{
    QuestStatsBook book;
    book.Accept(BOT, STAT_QUEST, 12, 0);
    book.Death(BOT, STAT_QUEST, 13);
    book.Reward(BOT, STAT_QUEST, 13, 10 * MINUTE);
    QuestStatCell const band2 = CellOf(book, STAT_QUEST, 2);
    Check(band2.accepted == 1 && band2.completed == 1 && band2.deaths == 1 && Samples(band2) == 1 &&
              band2.minutes[MinuteBucket(10 * MINUTE)] == 1 && CellOf(book, STAT_QUEST, 3).completed == 0,
          "accept, death and turn-in count in the band of the accept, with a 10 minute sample");
    book.Reward(BOT, STAT_QUEST + 1, 20, MINUTE);
    QuestStatCell const lost = CellOf(book, STAT_QUEST + 1, 4);
    Check(lost.completed == 1 && Samples(lost) == 0, "a turn-in without a known accept counts, without a sample");
    book.Accept(BOT, STAT_QUEST + 2, 20, 0);
    book.Reward(BOT, STAT_QUEST + 2, 20, SAMPLE_CAP_MS + MINUTE);
    QuestStatCell const late = CellOf(book, STAT_QUEST + 2, 4);
    Check(late.completed == 1 && Samples(late) == 0, "a turn-in after the cap counts, without a sample");
    book.Accept(BOT, STAT_QUEST + 3, 20, 0);
    book.Abandon(BOT, STAT_QUEST + 3, 20, MINUTE);
    book.Abandon(BOT, STAT_QUEST + 3, 20, 2 * MINUTE);
    book.Drop(BOT, STAT_QUEST + 3, 20);
    Check(CellOf(book, STAT_QUEST + 3, 4).abandoned == 1, "abandon, abandon again and the drop count one abandon");
    book.Accept(BOT, STAT_QUEST + 4, 20, 0);
    book.Drop(BOT, STAT_QUEST + 4, 20);
    book.Drop(BOT + 1, STAT_QUEST + 4, 21);
    Check(CellOf(book, STAT_QUEST + 4, 4).abandoned == 2, "a drop with or without an accept counts an abandon");
    book.Abandon(BOT, STAT_QUEST + 5, 30, 0);
    book.Reward(BOT, STAT_QUEST + 5, 30, MINUTE);
    QuestStatCell const marked = CellOf(book, STAT_QUEST + 5, 6);
    Check(marked.abandoned == 1 && marked.completed == 1 && Samples(marked) == 0,
          "an abandon without an accept, then a turn-in: both count, no sample");
    book.Death(BOT + 2, STAT_QUEST + 6, 44);
    Check(CellOf(book, STAT_QUEST + 6, 8).deaths == 1, "a death without an accept counts in the current band");

    QuestBookCounts const before = book.Counts();
    Check(before.open == 0 && before.dirty == before.cells && before.samples == 1 && before.unsampled == 3,
          "the counters follow the events");
    auto const rows = book.TakeDirty(0);
    Check(rows.size() == before.cells && book.Counts().dirty == 0 && book.TakeDirty(0).empty(),
          "a flush takes each changed cell once");
    book.Accept(BOT, STAT_QUEST + 7, 20, 0);
    book.TakeDirty(OPEN_QUEST_MAX_AGE_MS + 1);
    book.Reward(BOT, STAT_QUEST + 7, 20, OPEN_QUEST_MAX_AGE_MS + MINUTE);
    Check(book.Counts().pruned == 1 && Samples(CellOf(book, STAT_QUEST + 7, 4)) == 0,
          "an open quest older than the cap is forgotten at the flush");
    book.Accept(BOT, STAT_QUEST + 8, 20, 0);
    book.TakeDirty(SAMPLE_CAP_MS + MINUTE);
    book.Reward(BOT, STAT_QUEST + 8, 25, SAMPLE_CAP_MS + 2 * MINUTE);
    Check(CellOf(book, STAT_QUEST + 8, 4).completed == 1 && Samples(CellOf(book, STAT_QUEST + 8, 4)) == 0,
          "a quest open for longer than the sample's cap still counts in the band of its accept");

    QuestStatsBook loaded;
    QuestStatCell stored = band2;
    stored.completed = 2;
    stored.deaths = 3;
    loaded.Restore(STAT_QUEST, 2, stored);
    Check(loaded.TakeDirty(0).empty() && loaded.Counts().cells == 1, "restored totals are not dirty");
    loaded.Accept(BOT, STAT_QUEST, 14, 0);
    loaded.Reward(BOT, STAT_QUEST, 14, 10 * MINUTE);
    auto const written = loaded.TakeDirty(0);
    Check(written.size() == 1 && written[0].second.completed == 3 && written[0].second.accepted == 2 &&
              Samples(written[0].second) == 2,
          "after a load the flush writes the stored totals plus the new events");
    std::shared_ptr<QuestStatsView const> const view = loaded.View();
    QuestStatSummary const* found = view->Find(STAT_QUEST, 2);
    Check(found && found->completed == 3 && Near(found->deathsPerCompletion, 1.0f) && found->samples == 2 &&
              found->medianMinutes > 7.0f && found->medianMinutes <= 10.0f && !view->Find(STAT_QUEST, 3),
          "the view holds the summary: median, deaths per turn-in");
}

// Several map threads recording while the world thread flushes and publishes views
void StatThreads()
{
    bool all = true;
    for (int run = 0; run < STAT_RUNS; ++run)
    {
        QuestStatsBook book;
        QuestStatsSlot slot;
        std::atomic<bool> done{false};
        std::uint64_t flushed = 0;
        std::thread world(
            [&]
            {
                for (bool last = false; !last;)
                {
                    last = done.load();  // the flush after the map threads ended takes what they left
                    flushed += book.TakeDirty(0).size();
                    slot.Publish(book.View());
                }
            });
        std::vector<std::thread> maps;
        for (int t = 0; t < STAT_THREADS; ++t)
            maps.emplace_back(
                [&book, t]
                {
                    for (int i = 0; i < STAT_EVENTS; ++i)
                    {
                        std::uint32_t const bot = static_cast<std::uint32_t>(t * 100000 + i);
                        std::uint32_t const questId = static_cast<std::uint32_t>(1 + i % STAT_QUESTS);
                        book.Accept(bot, questId, 10, static_cast<std::uint64_t>(i));
                        book.Reward(bot, questId, 10, static_cast<std::uint64_t>(i) + MINUTE);
                    }
                });
        for (std::thread& thread : maps)
            thread.join();
        done.store(true);
        world.join();
        slot.Publish(book.View());
        std::uint64_t accepted = 0;
        std::uint64_t completed = 0;
        std::uint64_t samples = 0;
        for (auto const& [key, row] : slot.Current()->rows)
        {
            accepted += row.accepted;
            completed += row.completed;
            samples += row.samples;
        }
        QuestBookCounts const counts = book.Counts();
        std::uint64_t const events = static_cast<std::uint64_t>(STAT_THREADS) * STAT_EVENTS;
        all = all && accepted == events && completed == events && samples == events && counts.open == 0 &&
              counts.cells == STAT_QUESTS && slot.Current()->rows.size() == STAT_QUESTS && flushed > 0;
    }
    Check(all, "4 threads x 5000 accepts and turn-ins beside a flushing, publishing thread add up, 5 runs");
}
}  // namespace

// WT32b: item objectives take their places from the sources. Quests 1 to 9 each hold one item objective
constexpr std::uint8_t ALLIANCE = 0;
constexpr std::uint8_t HORDE = 1;
constexpr std::uint16_t SKINNING = 393;
constexpr std::uint16_t HERBALISM = 182;

bool CanUse(AreaPoint const& area, std::uint8_t team, std::vector<std::uint16_t> const& skills)
{
    return AreaUsable(area, team, [&skills](std::uint16_t id, std::uint16_t)
                      { return std::find(skills.begin(), skills.end(), id) != skills.end(); });
}

// The areas a bot of the team with the skills may use for the quest's only objective
std::vector<AreaPoint> UsableAreas(QuestIndex const& idx, std::uint32_t quest, std::uint8_t team,
                                   std::vector<std::uint16_t> const& skills)
{
    std::vector<AreaPoint> usable;
    QuestRecord const* record = idx.Find(quest);
    if (record && !record->objectives.empty())
        for (AreaPoint const& area : record->objectives[0].areas)
            if (CanUse(area, team, skills))
                usable.push_back(area);
    return usable;
}

void SourcePlaces()
{
    QuestGather in;
    LootRow row;
    auto const item = [&in](std::uint32_t quest, std::uint32_t entry, bool poi)
    {
        QuestRecord record = Quest(quest, 5, 1);
        record.objectives.push_back(Objective(ObjectiveKind::Item, entry, 4, POI_FIRST_ITEM));
        in.quests.push_back(record);
        if (poi)
            in.pois.push_back(
                {quest, POI_FIRST_ITEM, MAP_A, {{50.0f, 50.0f}, {90.0f, 50.0f}, {90.0f, 90.0f}}, {5.0f, 5.0f, 5.0f}});
    };
    auto const drop =
        [&in, &row](SourceKind kind, std::uint32_t lootId, std::uint32_t entry, std::uint32_t itemId, float percent)
    {
        row = {};
        row.lootId = lootId;
        row.item = itemId;
        row.chance = percent;
        in.sources.tables[static_cast<std::size_t>(kind)].push_back(row);
        in.sources.owners.push_back({kind, lootId, entry});
    };
    auto const spawn = [&in](std::uint32_t entry, bool isObject, float x, float y, std::uint16_t skill = 0,
                             std::uint8_t friendlyTo = 0)
    {
        SourceSpawn s{entry, isObject, MAP_A, x, y, 20.0f};
        s.skill = skill;
        s.friendlyTo = friendlyTo;
        in.sources.spawns.push_back(s);
    };

    // 1: a creature source (two spawns near each other, 30 %); the POI polygon is not used
    item(1, 9001, true);
    drop(SourceKind::Corpse, 5001, 5001, 9001, 30.0f);
    spawn(5001, false, 1000.0f, 1000.0f);
    spawn(5001, false, 1040.0f, 1000.0f);
    // 2: an object source (a chest, 100 %)
    item(2, 9002, true);
    drop(SourceKind::Object, 6002, 6002, 9002, 100.0f);
    spawn(6002, true, 2000.0f, 2000.0f);
    // 3: a skinning source: wolves skinned with skinning, 100 %
    item(3, 9003, false);
    drop(SourceKind::Skin, 5003, 5003, 9003, 100.0f);
    spawn(5003, false, 3000.0f, 3000.0f, SKINNING);
    // 4: a world drop: 40 creatures at 0.5 % each, no source place; its POI stays
    item(4, 9004, true);
    for (std::uint32_t i = 0; i < 40; ++i)
    {
        drop(SourceKind::Corpse, 5100 + i, 5100 + i, 9004, 0.5f);
        spawn(5100 + i, false, 4000.0f + 300.0f * static_cast<float>(i), 4000.0f);
    }
    // 5: no source and no POI
    item(5, 9005, false);
    // 6: a source of the Alliance side only: no place for them, a place for the Horde
    item(6, 9006, false);
    drop(SourceKind::Corpse, 5006, 5006, 9006, 100.0f);
    spawn(5006, false, 5000.0f, 5000.0f, 0, 1u << ALLIANCE);
    // 7: a source friendly to both sides: no place at all, the POI stays
    item(7, 9007, true);
    drop(SourceKind::Corpse, 5007, 5007, 9007, 100.0f);
    spawn(5007, false, 6000.0f, 6000.0f, 0, TEAM_BOTH);
    // 8: a skinning source at 1 % beside a corpse source at 50 %: below the floor loses to the better one
    item(8, 9008, false);
    drop(SourceKind::Skin, 5008, 5008, 9008, 1.0f);
    drop(SourceKind::Corpse, 5009, 5009, 9008, 50.0f);
    spawn(5008, false, 7000.0f, 7000.0f, SKINNING);
    spawn(5009, false, 8000.0f, 8000.0f);
    // 9: a herb-skinned creature and a plain one for the same item: classes stay apart
    item(9, 9009, false);
    drop(SourceKind::Skin, 5010, 5010, 9009, 100.0f);
    drop(SourceKind::Corpse, 5011, 5011, 9009, 100.0f);
    spawn(5010, false, 9000.0f, 9000.0f, HERBALISM);
    spawn(5011, false, 9500.0f, 9500.0f);

    QuestIndex const idx = QuestIndex::Build(in);
    std::vector<std::uint16_t> const none;
    auto const placeOf = [&idx](std::uint32_t quest) { return idx.Find(quest)->objectives[0].placeFrom; };

    QuestObjective const& creature = idx.Find(1)->objectives[0];
    Check(creature.areas.size() == 1 && creature.areas[0].points == 2 && creature.areas[0].z == 20.0f &&
              creature.areas[0].x == 1000.0f && placeOf(1) == PlaceFrom::Sources,
          "an item objective takes its creature source's spawns, with their height, not the POI");
    QuestObjective const& chest = idx.Find(2)->objectives[0];
    Check(chest.areas.size() == 1 && chest.areas[0].x == 2000.0f && placeOf(2) == PlaceFrom::Sources &&
              !chest.areas[0].need,
          "an item objective takes its object source's spawns");
    Check(idx.Find(3)->objectives[0].areas.size() == 1 && idx.Find(3)->objectives[0].areas[0].need == SKINNING,
          "a skinning source's area needs the skill");
    Check(UsableAreas(idx, 3, ALLIANCE, {SKINNING}).size() == 1 && UsableAreas(idx, 3, HORDE, none).empty(),
          "a skinning source is a place for a bot with the skill, none for one without");
    Check(placeOf(4) == PlaceFrom::Poi && idx.Find(4)->objectives[0].areas.size() == 1 &&
              idx.Find(4)->objectives[0].areas[0].z == 5.0f,
          "a world drop (40 owners at 0.5 %) has no source place: its POI stays");
    Check(idx.Find(5)->objectives[0].areas.empty() && placeOf(5) == PlaceFrom::None,
          "an item with no source and no POI has no place");
    Check(UsableAreas(idx, 6, ALLIANCE, none).empty() && UsableAreas(idx, 6, HORDE, none).size() == 1,
          "a creature of the bot's own side is no place for it, one for the other side");
    Check(placeOf(7) == PlaceFrom::Poi, "a source friendly to both sides gives no place: the POI stays");
    Check(idx.Find(8)->objectives[0].areas.size() == 1 && idx.Find(8)->objectives[0].areas[0].x == 8000.0f &&
              !idx.Find(8)->objectives[0].areas[0].need,
          "a source below the floor is dropped when a better one exists");
    QuestObjective const& mixed = idx.Find(9)->objectives[0];
    Check(mixed.areas.size() == 2 && UsableAreas(idx, 9, ALLIANCE, none).size() == 1 &&
              UsableAreas(idx, 9, ALLIANCE, {HERBALISM}).size() == 2 &&
              UsableAreas(idx, 9, ALLIANCE, {SKINNING}).size() == 1,
          "areas are clustered per requirement class: the herb skill adds its area");
    Check(idx.stats.itemPlaceFrom[static_cast<std::size_t>(PlaceFrom::Sources)] == 6 &&
              idx.stats.itemPlaceFrom[static_cast<std::size_t>(PlaceFrom::Poi)] == 2 &&
              idx.stats.itemPlaceFrom[static_cast<std::size_t>(PlaceFrom::None)] == 1 &&
              idx.stats.placeFrom[static_cast<std::size_t>(PlaceFrom::Sources)] == 6,
          "the census counts item objectives by place source: 6 sources, 2 poi, 1 none");
    Check(idx.stats.itemBeforePoi == 4 && idx.stats.itemBeforeNone == 5,
          "the census's before: 4 had a POI polygon, 5 none (" + std::to_string(idx.stats.itemBeforePoi) + ", " +
              std::to_string(idx.stats.itemBeforeNone) + ")");
    QuestIndex const again = QuestIndex::Build(in);
    Check(SameIndex(idx, again), "the build with sources is deterministic");
}

// Questing-coverage: a place that a quest's state opens stays only for a side without another one for the quest; the
// items that call a person go through the build as they are
void Gates()
{
    constexpr std::uint32_t OPEN = 1101;    // always there
    constexpr std::uint32_t PHASED = 1102;  // in a phase
    constexpr std::uint32_t MASKED = 1103;  // hostile to the Horde until an aura
    constexpr std::uint32_t ENEMY = 1104;   // hostile to the Horde for good
    QuestGather in;
    for (std::uint32_t const id : {201, 202, 203, 204})
        in.quests.push_back(Quest(id, 10, 8));
    auto const place = [&in](std::uint32_t entry, float x)
    {
        QuestPlace one;
        one.mapId = MAP_A;
        one.x = x;
        one.entry = entry;
        in.places.push_back(one);
        return &in.places.back();
    };
    in.places.reserve(4);
    place(OPEN, 0.0f);
    place(PHASED, 200.0f)->gatePhase = 2;
    QuestPlace* const masked = place(MASKED, 400.0f);
    masked->gateFaction = 7;
    masked->gateSides = 1u << 1;
    place(ENEMY, 600.0f)->hostileTo = 1u << 1;
    in.relations = {{201, OPEN, false, true},   {201, PHASED, false, true}, {202, PHASED, false, true},
                    {203, ENEMY, false, true},  {203, PHASED, false, true}, {204, MASKED, false, true},
                    {204, PHASED, false, true}, {204, PHASED, false, false}};
    in.calls = {{202, 9001, 1105, false, true}};
    QuestIndex const idx = QuestIndex::Build(in);
    auto const enders = [&idx](std::uint32_t quest)
    {
        std::vector<std::uint32_t> entries;
        for (std::uint32_t const at : idx.Find(quest)->enders)
            entries.push_back(idx.places[at].entry);
        return entries;
    };
    using Entries = std::vector<std::uint32_t>;
    Check(enders(201) == Entries{OPEN}, "an ender that is always there leaves the gated one out");
    Check(enders(202) == Entries{PHASED}, "a gated ender stays where it is the only one");
    Check(enders(203) == Entries{PHASED, ENEMY}, "a gated ender stays for the side the other one is hostile to");
    Check(enders(204) == Entries{PHASED, MASKED}, "enders gated for a side without another one stay");
    Check(idx.Find(204)->givers.size() == 1, "givers and enders are weighed apart");
    Check(idx.calls.size() == 1 && idx.calls.front().item == 9001, "the calls reach the index");
}

// A creature's script as steps on its npc flags: which hit makes an ender that lies without its quest flag give it back
void Revivals()
{
    using Step = NpcFlagStep;
    constexpr std::uint32_t SYMBOL = 8593;
    std::uint32_t const quest = QUESTGIVER_FLAG;
    auto const revives = [](std::uint32_t flags, std::vector<Step> const& steps)
    { return RevivingSpells(flags, steps); };
    using Spells = std::vector<std::uint32_t>;
    Step const cleared{0, Step::Do::Set, 0};
    Check(revives(quest, {cleared, {SYMBOL, Step::Do::Set, quest}}) == Spells{SYMBOL},
          "an ender that loses the flag at its reset and gets it by a spell is revived by that spell");
    Check(revives(quest, {{SYMBOL, Step::Do::Set, quest}, cleared}) == Spells{SYMBOL}, "the rows' order is no matter");
    Check(revives(0, {{SYMBOL, Step::Do::Add, quest | 1}}) == Spells{SYMBOL}, "so is one whose template lacks it");
    Check(revives(quest | 1, {{0, Step::Do::Remove, quest}, {SYMBOL, Step::Do::Add, quest}}) == Spells{SYMBOL},
          "the flag taken alone counts as well");
    Check(revives(quest | 1, {{SYMBOL, Step::Do::Set, 3}}).empty(), "an ender that stands with the flag needs none");
    Check(revives(quest, {{0, Step::Do::Remove, 1}, {SYMBOL, Step::Do::Set, quest}}).empty(),
          "nor does one that loses another flag");
    Check(revives(quest, {cleared, {0, Step::Do::Add, quest}, {SYMBOL, Step::Do::Set, quest}}).empty(),
          "nor one that has it again within the reset");
    Check(revives(quest, {cleared, {SYMBOL, Step::Do::Set, 1}}).empty(), "a hit that sets another flag revives none");
}

// q321 pays 1 of the 5 ingots that q324 asks for
void RewardCounts()
{
    std::array<std::uint32_t, 4> const items{2702, 40, 2702, 0};
    std::array<std::uint32_t, 4> const itemCounts{1, 3, 1, 0};
    std::array<std::uint32_t, 6> const choices{50, 51, 40, 0, 0, 0};
    std::array<std::uint32_t, 6> const choiceCounts{5, 1, 2, 0, 0, 0};
    auto const covers = [&](std::uint32_t item, std::uint32_t asked)
    { return RewardCovers(items, itemCounts, choices, choiceCounts, item, asked); };
    Check(!covers(2702, 5), "a reward smaller than the demand does not cover it");
    Check(covers(2702, 2) && !covers(2702, 3), "the same item in two of the rewards is paid twice");
    Check(covers(40, 3), "a reward of the asked count covers it");
    Check(covers(50, 5) && !covers(51, 2), "a choice covers the demand only with its count");
    Check(covers(40, 5) && !covers(40, 6), "the choice comes beside the rewards");
    Check(!covers(60, 1), "an item that the quest does not pay is not covered");
}

// What gives a quest its event when its giver answers the accept
void SceneOrTrigger()
{
    Check(!SceneGivesEvent(true, false), "a trigger quest is explored, not read as the giver's scene");
    Check(SceneGivesEvent(true, true), "a trigger quest with an escort stays with the scene");
    Check(SceneGivesEvent(false, false) && SceneGivesEvent(false, true), "the scene of another quest stays");
}

// Three creatures that share their spawns give one area three times (q9051): it takes one of the places
void SameAreas()
{
    AreaPoint const shared{1, -7781.0f, -1448.0f, 10.0f, 150.0f, 2};
    AreaPoint wider = shared;
    wider.radius = 173.0f;
    std::vector<AreaPoint> areas{shared, wider, shared};
    for (std::uint32_t i = 0; i < MAX_OBJECTIVE_AREAS; ++i)
        areas.push_back({1, 100.0f * static_cast<float>(i), 0.0f, 0.0f, 0.0f, 1});
    Detail::KeepLargest(areas);
    Check(areas.size() == MAX_OBJECTIVE_AREAS && areas[0].points == 2 && areas[1].points == 1,
          "the same area is kept once and leaves the places to the others");
    Check(areas[0].radius == 173.0f, "of the same area the wider radius stays");

    AreaPoint hordeOnly = shared;
    hordeOnly.notTeams = 1u << ALLIANCE;
    AreaPoint otherFloor = shared;
    otherFloor.floors = {FloorKey(1, 0, 0)};
    areas = {shared, hordeOnly, otherFloor};
    Detail::KeepLargest(areas);
    Check(areas.size() == 3, "one point for other bots or with an own floor is another area");
}

// Questing-coverage: an item goal at the places of herbs and ore, which a skill at the lock's rank opens
void GatherLocks()
{
    constexpr std::uint16_t MINING = 186;
    QuestGather in;
    auto const item = [&in](std::uint32_t quest, std::uint32_t entry)
    {
        QuestRecord record = Quest(quest, 5, 1);
        record.objectives.push_back(Objective(ObjectiveKind::Item, entry, 4, POI_FIRST_ITEM));
        in.quests.push_back(record);
    };
    auto const source = [&in](SourceKind kind, std::uint32_t entry, std::uint32_t itemId, float x,
                              std::uint16_t skill = 0, std::uint16_t rank = 0, std::uint8_t friendlyTo = 0)
    {
        LootRow row;
        row.lootId = entry;
        row.item = itemId;
        row.chance = 100.0f;
        in.sources.tables[static_cast<std::size_t>(kind)].push_back(row);
        in.sources.owners.push_back({kind, entry, entry});
        SourceSpawn spawn{entry, kind == SourceKind::Object, MAP_A, x, x, 20.0f};
        spawn.skill = skill;
        spawn.rank = rank;
        spawn.friendlyTo = friendlyTo;
        in.sources.spawns.push_back(spawn);
    };
    // 1: veins of two ranks side by side (q466)
    item(1, 9101);
    source(SourceKind::Object, 6101, 9101, 1000.0f, MINING, 65);
    source(SourceKind::Object, 6102, 9101, 1000.0f, MINING, 125);
    // 2: a vein, or a chest for everybody
    item(2, 9102);
    source(SourceKind::Object, 6103, 9102, 2000.0f, MINING, 65);
    source(SourceKind::Object, 6104, 9102, 3000.0f);
    // 3: a hide, or a kill that is open to the Horde alone
    item(3, 9103);
    source(SourceKind::Skin, 5101, 9103, 4000.0f, SKINNING);
    source(SourceKind::Corpse, 5102, 9103, 5000.0f, 0, 0, 1u << ALLIANCE);
    // 4: a vein, and the item comes with the quest. 5: a kill of a creature that skinning also opens
    item(4, 9101);
    item(5, 9105);
    source(SourceKind::Corpse, 5103, 9105, 6000.0f, SKINNING);

    QuestIndex idx = QuestIndex::Build(in);
    for (QuestRecord& quest : idx.quests)
        if (quest.id == 4)
            quest.objectives[0].given = true;
    std::vector<AreaPoint> const& veins = idx.Find(1)->objectives[0].areas;
    Check(
        veins.size() == 2 && veins[0].need == MINING && veins[1].need == MINING && veins[0].rank + veins[1].rank == 190,
        "gather locks: the veins of each rank are an area with its skill and rank");
    auto const usable = [&idx](std::uint32_t quest, std::uint16_t value)
    {
        std::vector<AreaPoint> const& areas = idx.Find(quest)->objectives[0].areas;
        return std::count_if(areas.begin(), areas.end(),
                             [value](AreaPoint const& area)
                             {
                                 return AreaUsable(area, ALLIANCE, [value](std::uint16_t id, std::uint16_t rank)
                                                   { return id == MINING && value >= rank; });
                             });
    };
    Check(usable(1, 0) == 0 && usable(1, 1) == 0 && usable(1, 64) == 0, "gather locks: a new miner opens no vein");
    Check(usable(1, 65) == 1 && usable(1, 125) == 2, "gather locks: a miner opens the veins of its rank");
    auto const bars =
        [&idx](std::uint32_t quest, std::uint8_t team, std::uint16_t skill, std::uint16_t value, std::uint32_t held = 0)
    {
        return SkillBars(
            *idx.Find(quest), team,
            [skill, value](std::uint16_t id, std::uint16_t rank) { return id == skill && value >= rank; },
            [held](std::uint32_t, std::uint32_t count) { return held >= count; });
    };
    Check(bars(1, ALLIANCE, MINING, 0) && bars(1, ALLIANCE, HERBALISM, 300),
          "skill bars: a goal of ore keeps out a bot that does not mine");
    Check(bars(1, ALLIANCE, MINING, 64) && !bars(1, ALLIANCE, MINING, 65),
          "skill bars: the rank of the lowest vein opens the goal");
    Check(bars(1, ALLIANCE, MINING, 0, 3) && !bars(1, ALLIANCE, MINING, 0, 4),
          "skill bars: a bot that holds the items needs no skill");
    Check(!bars(2, ALLIANCE, MINING, 0), "skill bars: a chest for everybody keeps the goal open");
    Check(bars(3, ALLIANCE, SKINNING, 0) && !bars(3, ALLIANCE, SKINNING, 1) && !bars(3, HORDE, SKINNING, 0),
          "skill bars: a kill counts only for the side that can attack");
    Check(!bars(4, ALLIANCE, MINING, 0), "skill bars: an item that comes with the quest needs no skill");
    Check(!bars(5, ALLIANCE, SKINNING, 0), "skill bars: a corpse gives its loot without a skill");
}

int main()
{
    QuestGather const input = Synthetic();
    QuestIndex const idx = QuestIndex::Build(input);
    Records(idx);
    Eligibility(idx);
    Capability(idx);
    Chains(idx);
    Givers(idx);
    Camps(idx);
    Objectives(idx);
    Gates();
    SourcePlaces();
    GatherLocks();
    RewardCounts();
    Revivals();
    SameAreas();
    SceneOrTrigger();
    Hubs(idx);
    Guards(idx);
    Determinism(idx, input);
    Locks(input);
    AreaLocks(input);
    FullSize();
    StatRules();
    StatBook();
    StatThreads();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
