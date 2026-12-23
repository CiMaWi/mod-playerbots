/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_OBJECTIVETABLE_H
#define _PLAYERBOT_OBJECTIVETABLE_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// The outdoor PvP objectives (outdoor-pvp-objectives WOP10, plan section 3.2): what each of the seven areas is made
// of. Plain data, game-free; ObjectiveCatalog compares it with the loaded world at startup and switches a row off that
// does not hold. Sources: the core's src/server/scripts/OutdoorPvP and the hub's docs/outdoor-pvp-inventory.
// tests/objective-table-selftest.cpp checks it.
namespace Objectives
{
// The core's TeamId numbers
constexpr std::uint8_t SIDE_ALLIANCE = 0;
constexpr std::uint8_t SIDE_HORDE = 1;
constexpr std::uint8_t SIDE_NEUTRAL = 2;
constexpr std::size_t SIDES = 2;

enum class Area : std::uint8_t
{
    EasternPlaguelands,
    Silithus,
    HellfirePeninsula,
    TerokkarForest,
    Zangarmarsh,
    Halaa,
    VentureBay,
    Count
};
constexpr std::size_t AREA_COUNT = static_cast<std::size_t>(Area::Count);

// The kind of work an area asks for (plan section 3.4)
enum class Work : std::uint8_t
{
    Hold,   // be inside a point's radius
    Carry,  // fetch a load and bring it to the own depot
    Plant,  // Hold both points, then carry the standard to the graveyard
    Town    // a group: bomb the guards from the air (ObjectiveTownRules.h), then Hold
};

// The world-state ids that show a point's state to a client; 0: the area shows no such state
struct PointStates
{
    std::int32_t neutral{0};
    std::int32_t alliance{0};
    std::int32_t horde{0};
    std::int32_t allianceTakes{0};  // neutral ground, the alliance is taking it
    std::int32_t hordeTakes{0};
};

struct Point
{
    std::uint32_t entry;  // the capture point's game object
    float x;
    float y;
    float z;
    char const* word;
    PointStates states;
    std::uint32_t credit{0};  // the creature its capture counts as in the area's quests; 0: none of its own
    float rise{0.0f};         // it hangs this far above the ground, atop a tower no way leads up to
    // Where a way to it goes, from the point: aside of a tower whose own floor no walk joins and no flight lands on
    float asideX{0.0f};
    float asideY{0.0f};

    constexpr float FootX() const { return x + asideX; }
    constexpr float FootY() const { return y + asideY; }
    constexpr float FootZ() const { return z - rise; }
};

// A place where a load is handed over: an area trigger
struct Depot
{
    std::uint32_t trigger{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

// A side's standard for a Plant area's graveyard: the scout who hands it out while the side holds both points, and the
// carrier's aura
struct Standard
{
    std::uint32_t scout{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    std::uint32_t aura{0};
};

// Where a standard is planted: the banner there is one of these objects, by its owner
struct Graveyard
{
    std::array<std::uint32_t, 3> banners{};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

// What a Carry area's bots carry: the object a load is taken from, the one a lost load leaves, the carrier's aura
struct Load
{
    std::uint32_t source{0};
    std::uint32_t dropped{0};
    std::uint32_t aura{0};
};

// Where a side's party for the area asks and meets, at its own camp nearby
struct Camp
{
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

// Where a flight over a Town area's town starts. Its three objects are indexed by the side that may fly from it, the
// one that does not hold the town
struct RoostSite
{
    float x;
    float y;
    float z;
    std::array<std::uint32_t, SIDES> roost;      // a click starts the flight and hands out bombs
    std::array<std::uint32_t, SIDES> wagon;      // stands beside a roost: the holders burn it, and the roost with it
    std::array<std::uint32_t, SIDES> destroyed;  // the attackers build the roost anew from it
};

// A Town area's guards by the side they serve, and the bomb the flights hand out
struct Garrison
{
    std::array<std::uint32_t, SIDES> guards{};
    std::uint32_t bomb{0};
    std::uint32_t area{0};  // the town's area: the bomb can be thrown over it only
    std::span<RoostSite const> sites{};
};

struct ObjectiveQuest
{
    std::uint32_t id;
    std::uint8_t side;
    bool repeats;       // a daily
    bool earned{true};  // a visit's work gives its credit. False: kills of players there do, which no visit seeks yet
};

struct AreaRow
{
    Area area;
    char const* word;
    std::uint32_t map;
    std::uint32_t zone;
    std::uint32_t scriptType;  // the core's OutdoorPvPTypes
    Work work;
    std::uint8_t minLevel;  // the lowest level of its quests
    std::uint8_t company;   // own-side bots welcome at one place before it counts as crowded
    std::uint8_t party;     // bots it takes: 1, or a group's size
    std::span<Point const> points;
    std::span<ObjectiveQuest const> quests;
    std::array<Depot, SIDES> depots{};
    Load load{};
    std::array<Standard, SIDES> standards{};
    Graveyard graveyard{};
    std::array<Camp, SIDES> camps{};  // of an area that takes a party
    Garrison garrison{};
};

inline constexpr Point PLAGUELANDS_POINTS[] = {
    {182097, 2574.51f, -4794.89f, 144.704f, "eastwall", {2361, 2354, 2356, 2359, 2360}, 17690, 34.5f},
    {181899, 3181.08f, -4379.36f, 174.123f, "northpass", {2352, 2372, 2373, 2362, 2363}, 17696, 34.5f},
    // The client has no icon of its own for the horde taking it: the core sends the neutral one's id twice,
    // the last time as 0, so a player there sees no icon at all and a bot reads "unknown"
    {182098, 2962.71f, -3042.31f, 154.789f, "plaguewood", {2353, 2370, 2371, 2366, 0}, 17698, 34.5f},
    {182096, 1860.85f, -3731.23f, 196.716f, "crownguard", {2355, 2378, 2379, 2374, 2375}, 17689, 34.5f},
};
inline constexpr Point HELLFIRE_POINTS[] = {
    {182175, -471.462f, 3451.09f, 34.6432f, "broken_hill", {2485, 2483, 2484}, 19032},
    {182174, -184.889f, 3476.93f, 38.205f, "overlook", {2482, 2480, 2481}, 19028},
    {182173, -290.016f, 3702.42f, 56.6729f, "stadium", {2472, 2471, 2470}, 19029},
};
inline constexpr Point TEROKKAR_POINTS[] = {
    {183104, -3081.65f, 5335.03f, 17.1853f, "northwest", {2681, 2683, 2682}, 0, 38.6f, 0.0f, 34.0f},
    {183411, -2939.9f, 4788.73f, 18.987f, "north", {2686, 2684, 2685}, 0, 39.1f, 0.0f, 34.0f},
    {183412, -3174.94f, 4440.97f, 16.2281f, "northeast", {2690, 2688, 2689}, 0, 38.0f, 0.0f, 34.0f},
    {183413, -3603.31f, 4529.15f, 20.9077f, "southeast", {2696, 2694, 2695}, 0, 38.7f, -24.0f, 24.0f},
    {183414, -3812.37f, 4899.3f, 17.7249f, "south", {2693, 2691, 2692}, 0, 38.8f, 24.0f, -24.0f},
};
inline constexpr Point ZANGARMARSH_POINTS[] = {
    {182523, 303.243f, 6841.36f, 40.1245f, "east", {2652, 2650, 2651}},
    {182522, 336.466f, 7340.26f, 41.4984f, "west", {2646, 2644, 2645}},
};
inline constexpr Point HALAA_POINTS[] = {
    {182210, -1572.57f, 7945.3f, -22.475f, "halaa", {2671, 2673, 2672, 2676, 2677}},
};
// In the order of the zone's signs (AreaState::roosts): north, south, west, east
inline constexpr RoostSite HALAA_SITES[] = {
    {-1384.5f, 7779.3f, -11.2f, {182281, 182303}, {182273, 182307}, {182276, 182299}},
    {-1815.8f, 8036.5f, -26.2f, {182267, 182301}, {182222, 182305}, {182266, 182297}},
    {-1507.9f, 8132.1f, -19.6f, {182280, 182302}, {182272, 182306}, {182275, 182298}},
    {-1650.1f, 7732.6f, -15.5f, {182282, 182304}, {182274, 182308}, {182277, 182300}},
};
// Nothing of its state is shown: two game events tell who took it last (ObjectiveBoard)
inline constexpr Point VENTURE_BAY_POINTS[] = {
    {189310, 2483.68f, -1873.6f, 10.6877f, "lighthouse", {}},
};

inline constexpr ObjectiveQuest PLAGUELANDS_QUESTS[] = {{9664, SIDE_ALLIANCE, false}, {9665, SIDE_HORDE, false}};
inline constexpr ObjectiveQuest SILITHUS_QUESTS[] = {{9419, SIDE_ALLIANCE, false}, {9422, SIDE_HORDE, false}};
inline constexpr ObjectiveQuest HELLFIRE_QUESTS[] = {
    {13408, SIDE_ALLIANCE, false}, {13410, SIDE_ALLIANCE, false}, {10106, SIDE_ALLIANCE, true},
    {13409, SIDE_HORDE, false},    {13411, SIDE_HORDE, false},    {10110, SIDE_HORDE, true},
};
inline constexpr ObjectiveQuest TEROKKAR_QUESTS[] = {{11505, SIDE_ALLIANCE, true}, {11506, SIDE_HORDE, true}};
inline constexpr ObjectiveQuest HALAA_QUESTS[] = {{11502, SIDE_ALLIANCE, true, false},
                                                  {11503, SIDE_HORDE, true, false}};
inline constexpr ObjectiveQuest VENTURE_BAY_QUESTS[] = {
    {12316, SIDE_ALLIANCE, true, false},
    {12317, SIDE_HORDE, true, false},
};

// In Area's order
inline constexpr std::array<AreaRow, AREA_COUNT> AREAS = {{
    {Area::EasternPlaguelands, "eastern_plaguelands", 0, 139, 6, Work::Hold, 55, 5, 1, PLAGUELANDS_POINTS,
     PLAGUELANDS_QUESTS},
    {Area::Silithus,
     "silithus",
     1,
     1377,
     5,
     Work::Carry,
     55,
     10,
     1,
     {},
     SILITHUS_QUESTS,
     {{{4162, -7142.04f, 1397.92f, 4.32689f}, {4168, -7588.48f, 756.806f, -16.4248f}}},
     {181598, 181597, 29519}},
    {Area::HellfirePeninsula, "hellfire_peninsula", 530, 3483, 1, Work::Hold, 55, 5, 1, HELLFIRE_POINTS,
     HELLFIRE_QUESTS},
    {Area::TerokkarForest, "terokkar_forest", 530, 3519, 3, Work::Hold, 62, 5, 1, TEROKKAR_POINTS, TEROKKAR_QUESTS},
    {Area::Zangarmarsh,
     "zangarmarsh",
     530,
     3521,
     4,
     Work::Plant,
     60,
     5,
     1,
     ZANGARMARSH_POINTS,
     {},
     {},
     {},
     {{{18581, 374.395f, 6230.08f, 22.8351f, 32430}, {18564, 296.625f, 7818.4f, 42.6294f, 32431}}},
     {{182529, 182527, 182528}, 253.54f, 7083.81f, 36.7728f}},
    {Area::Halaa,
     "halaa",
     530,
     3518,
     2,
     Work::Town,
     64,
     10,
     5,
     HALAA_POINTS,
     HALAA_QUESTS,
     {},
     {},
     {},
     {},
     {{{-2761.4f, 7300.4f, 43.6f}, {-1256.6f, 7136.2f, 57.3f}}},
     {{18256, 18192}, 24538, 3628, HALAA_SITES}},
    {Area::VentureBay, "venture_bay", 571, 394, 7, Work::Hold, 73, 5, 1, VENTURE_BAY_POINTS, VENTURE_BAY_QUESTS},
}};

constexpr AreaRow const& RowOf(Area area) { return AREAS[static_cast<std::size_t>(area)]; }

// The area of a zone; null: the zone has no objective
constexpr AreaRow const* RowOfZone(std::uint32_t zone)
{
    for (AreaRow const& row : AREAS)
        if (row.zone == zone)
            return &row;
    return nullptr;
}
// The quests a visit earns, of every area, sorted: what the take rules let through for a bot that visits for them
inline std::vector<std::uint32_t> const& QuestIds()
{
    static std::vector<std::uint32_t> const ids = []
    {
        std::vector<std::uint32_t> all;
        for (AreaRow const& row : AREAS)
            for (ObjectiveQuest const& quest : row.quests)
                if (quest.earned)
                    all.push_back(quest.id);
        std::sort(all.begin(), all.end());
        return all;
    }();
    return ids;
}
}  // namespace Objectives

#endif
