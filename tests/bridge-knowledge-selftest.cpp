/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of what a bot knows of the world's places and of the `where` answer (living-conversation LC18a,
// BridgeKnowledgeRules.h): each clause of the rule, the words, the line's form, then a search for a counterexample.
// The search builds a synthetic world through the planner index's own build (towns of both sides, contested zones,
// sanctuaries, capitals, zones without a level range, LC18g: a contested zone with a town of each side and a town of no
// side, each town's side from its NPCs' reactions, on four maps), runs the answer for every town and every sample
// bot (side x level x flight points x stays) and checks each named town against an oracle that is a hand-written
// table, not the rule. Brackets are set for the boundaries the grid of levels hits, not the game's.
// Build (Git Bash, module root, inside vcvars64): clang-cl /std:c++20 /EHsc /W4 /WX /I src/Bot
// /I src/Ai/World/Rpg /I src/Mgr/Travel /I src/Ai/Awareness tests/bridge-knowledge-selftest.cpp

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "BridgeKnowledgeRules.h"

namespace
{
using namespace PlayerbotBridge;
using namespace PlayerbotBridge::Knowledge;
namespace L = BridgeTexts::Lookups;

int passed = 0;
int failed = 0;

void Check(bool pass, char const* name)
{
    std::printf("%s %s\n", pass ? "PASS" : "FAIL", name);
    (pass ? passed : failed)++;
}

bool HasDigit(std::string_view text)
{
    for (char const c : text)
        if (c >= '0' && c <= '9')
            return true;
    return false;
}

bool IsRowWord(std::string_view word)
{
    if (word.empty() || word.size() > 64)
        return false;
    for (char const c : word)
        if (!((c >= 'a' && c <= 'z') || c == '_'))
            return false;
    return true;
}

bool Holds(std::string_view text, std::string_view part) { return text.find(part) != std::string_view::npos; }

PlaceFact Place(std::uint32_t zone, Side side, std::uint32_t low, MapPoint at = {0, 100.0f, 100.0f, 0.0f},
                float radius = 40.0f)
{
    return {zone, side, low, at, radius};
}

BotKnowledge Bot(Side side, std::uint32_t level) { return {side, level, {}, {}}; }

void RuleChecks()
{
    BotKnowledge const ally = Bot(Side::Alliance, 12);
    Check(Knows(ally, Place(40, Side::Alliance, 10)), "own side, range starts below the level: known");
    Check(Knows(ally, Place(40, Side::Alliance, 12)), "own side, range starts at the level: known");
    Check(!Knows(ally, Place(40, Side::Alliance, 13)), "own side, range starts above the level: unknown");
    Check(Knows(ally, Place(33, Side::Neither, 12)), "neither side, range starts at the level: known");
    Check(Knows(ally, Place(17, Side::Horde, 10)), "LC.54: the other side's place, range below the level: known");
    Check(!Knows(ally, Place(17, Side::Horde, 13)), "the other side's place, range above the level: unknown");
    PlaceFact sideless = Place(45, Side::Neither, 10);
    sideless.noSide = true;
    Check(!Knows(ally, sideless), "a place the game gives no side: unknown by level");
    Check(!Knows(ally, Place(36, Side::Alliance, 0)), "a zone without a level range: unknown by level");
    Check(!Knows(Bot(Side::Alliance, 80), Place(4395, Side::Neither, 0)), "a sanctuary without a range: unknown");

    BotKnowledge stayed = ally;
    stayed.stayedZones = {17};
    Check(Knows(stayed, Place(17, Side::Horde, 30)), "a stay in the zone: known above the level");
    Check(!Knows(stayed, Place(14, Side::Horde, 15)), "a stay elsewhere, range above the level: unknown");
    sideless.zoneId = 17;
    Check(Knows(stayed, sideless), "a stay in the zone: a place of no side known");

    // LC18e: the zones of the Visit rows are first-hand, kept for good; without them the deeds and the level band rule
    {
        std::uint32_t const now = 1000000;
        RecordRules::VisitBook book;
        std::uint32_t lastId = 0;
        RecordRules::VisitAt redridge;
        redridge.Zone = 44;
        redridge.Continent = 0;
        book.Enter(redridge, now - 90 * 86400, lastId);
        RecordRules::Row deed;
        deed.EventKind = RecordRules::Kind::Quest;
        deed.Zone = 40;
        deed.Expires = now + 100;
        RecordRules::Row faded = deed;
        faded.Zone = 10;
        faded.Expires = now - 1;
        BotKnowledge visitor = ally;
        visitor.stayedZones = StayedZones({deed, faded}, book.Rows(), now, 12);
        Check(visitor.stayedZones == std::vector<std::uint32_t>{44, 40, 12},
              "stayed zones: the visits, the living deeds, then the zone the bot stands in");
        Check(Knows(visitor, Place(44, Side::Alliance, 15)), "a place above the level band in a visited zone: known");
        Check(Knows(visitor, Place(44, Side::Horde, 15)), "a visited zone's place of the other side: known");
        Check(!Knows(visitor, Place(10, Side::Alliance, 18)), "a faded deed's zone above the band: unknown");
        BotKnowledge homebody = ally;
        homebody.stayedZones = StayedZones({}, {}, now, 12);
        Check(homebody.stayedZones == std::vector<std::uint32_t>{12} &&
                  !Knows(homebody, Place(44, Side::Alliance, 15)) && Knows(homebody, Place(44, Side::Alliance, 12)),
              "no visit rows: the level band as before");
    }

    BotKnowledge flown = ally;
    flown.flightPoints = {{0, 180.0f, 100.0f, 0.0f}};
    Check(Knows(flown, Place(17, Side::Horde, 60)), "a flight point within the radius and margin: known");
    flown.flightPoints = {{0, 191.0f, 100.0f, 0.0f}};
    Check(!Knows(flown, Place(17, Side::Horde, 60)), "a flight point beyond the radius and margin: unknown");
    flown.flightPoints = {{1, 100.0f, 100.0f, 0.0f}};
    Check(!Knows(flown, Place(17, Side::Horde, 60)), "a flight point on another map: unknown");

    Check(Knows(Bot(Side::Alliance, 1), Place(1519, Side::Alliance, 0)), "own capital at level one: known");
    Check(Knows(Bot(Side::Alliance, 1), Place(1657, Side::Alliance, 10)), "own capital above its range: known");
    Check(Knows(Bot(Side::Horde, 1), Place(3487, Side::Horde, 0)), "a horde capital to the horde: known");
    Check(Knows(Bot(Side::Horde, 1), Place(1519, Side::Alliance, 0)), "LC.54: the other side's capital: known");
    Check(SideOfTeam(0) == Side::Alliance && SideOfTeam(1) == Side::Horde, "team ids to sides");
    Check(
        SideOf(Planner::ZoneSide::Sanctuary) == Side::Neither && SideOf(Planner::ZoneSide::Contested) == Side::Neither,
        "sanctuaries and contested zones belong to neither side");
    PlaceFact set;
    SetSide(set, Planner::PlaceSide::Horde);
    bool sides = set.side == Side::Horde && !set.noSide && SideWord(set) == "horde";
    SetSide(set, Planner::PlaceSide::Alliance);
    sides = sides && set.side == Side::Alliance && SideWord(set) == "alliance";
    SetSide(set, Planner::PlaceSide::Neutral);
    sides = sides && set.side == Side::Neither && !set.noSide && SideWord(set) == "neutral";
    SetSide(set, Planner::PlaceSide::None);
    sides = sides && set.noSide && SideWord(set).empty();
    Check(sides, "a place's own side and its row word; none for a place of no side");
}

void WordChecks()
{
    Check(std::string_view(DistanceWord(99.0f)) == "close by" && std::string_view(DistanceWord(100.0f)) == "near" &&
              std::string_view(DistanceWord(1999.0f)) == "far" && std::string_view(DistanceWord(2000.0f)) == "very far",
          "distance bands");
    MapPoint const at{0, 0.0f, 0.0f, 0.0f};
    Check(std::string_view(DirectionWord(at, {0, 50.0f, 0.0f, 0.0f})) == "north" &&
              std::string_view(DirectionWord(at, {0, 0.0f, -50.0f, 0.0f})) == "east" &&
              std::string_view(DirectionWord(at, {0, -50.0f, 0.0f, 0.0f})) == "south" &&
              std::string_view(DirectionWord(at, {0, 0.0f, 50.0f, 0.0f})) == "west" &&
              std::string_view(DirectionWord(at, {0, 50.0f, -50.0f, 0.0f})) == "north-east" &&
              std::string_view(DirectionWord(at, {0, -50.0f, 50.0f, 0.0f})) == "south-west",
          "compass words: the game's x runs north, its y west");

    Check(AskedService("Inn") == Planner::ServiceKind::Innkeeper &&
              AskedService("Flight Master") == Planner::ServiceKind::FlightMaster &&
              AskedService("auction-house") == Planner::ServiceKind::Auctioneer &&
              AskedService("bank") == Planner::ServiceKind::Banker &&
              AskedService("repairs") == Planner::ServiceKind::Repairer &&
              AskedService("mailbox") == Planner::ServiceKind::Mailbox &&
              AskedService("quest giver") == Planner::ServiceKind::QuestGiver &&
              AskedService("trainer") == Planner::ServiceKind::Trainer &&
              AskedService("vendor") == Planner::ServiceKind::Vendor,
          "the plan's service words name their kinds");
    Check(!AskedService("Goldshire") && !AskedService("") && !AskedService("?"), "a name that is no service word");
    bool roundTrip = true;
    bool clean = true;
    for (std::size_t kind = 0; kind < Planner::SERVICE_KINDS; ++kind)
    {
        for (char const* asked : L::WHERE_SERVICES[kind].Asked)
            if (*asked)
                roundTrip &= AskedService(asked) == static_cast<Planner::ServiceKind>(kind);
        clean &= *L::WHERE_SERVICES[kind].What && !HasDigit(L::WHERE_SERVICES[kind].What);
    }
    Check(roundTrip, "every asked word names its own kind, none two");
    Check(std::string_view(ServiceWhat(Planner::ServiceKind::Innkeeper)) == "innkeeper" &&
              std::string_view(ServiceWhat(Planner::ServiceKind::FlightMaster)) == "flight master" &&
              std::string_view(ServiceWhat(Planner::ServiceKind::QuestGiver)) == "quest giver",
          "the service words follow the planner's kinds");

    // WGU4f: services that are objects are not people; what a spawn is by each flag alone and by their overlaps
    namespace F = Planner::NpcFlag;
    using Kind = Planner::ServiceKind;
    auto const is = [](std::uint32_t flags, Kind kind)
    {
        Planner::Service service;
        service.npcFlags = flags;
        return KindOf(service) == kind;
    };
    Check(is(F::INNKEEPER, Kind::Innkeeper) && is(F::FLIGHTMASTER, Kind::FlightMaster) && is(F::BANKER, Kind::Banker) &&
              is(F::AUCTIONEER, Kind::Auctioneer) && is(F::TRAINER, Kind::Trainer) &&
              is(F::TRAINER_CLASS, Kind::Trainer) && is(F::TRAINER_PROFESSION, Kind::Trainer) &&
              is(F::REPAIR, Kind::Repairer) && is(F::VENDOR, Kind::Vendor) && is(F::QUESTGIVER, Kind::QuestGiver) &&
              is(0, Kind::QuestGiver),
          "each flag alone names its kind");
    Check(is(F::STABLEMASTER, Kind::StableMaster), "a stable master is one, not a quest giver");
    Check(is(F::GUILDMASTER, Kind::GuildMaster), "a guild master is one, not a quest giver");
    Check(is(F::PETITIONER, Kind::QuestGiver) && is(F::TABARDDESIGNER, Kind::QuestGiver),
          "half a guild master's flags make none");
    Check(is(F::VENDOR | F::STABLEMASTER, Kind::Vendor), "a vendor who is also a stable master stays a vendor");
    Planner::Service mailbox;
    mailbox.mailbox = true;
    Planner::Service station;
    station.focus = 4;
    Planner::Service vault;
    vault.guildBank = true;
    Check(KindOf(mailbox) == Kind::Mailbox, "a mailbox");
    Check(KindOf(station) == Kind::Station, "a forge or campfire is a station, not a person");
    Check(KindOf(vault) == Kind::GuildBank, "a guild vault");

    for (char const* text : {L::WHERE_SENTENCE, L::WHERE_UNKNOWN, L::WHERE_PENDING, L::WHERE_TOWN,
                             L::WHERE_OTHER_CONTINENT, L::NOT_SERVED})
        clean &= !HasDigit(text);
    for (char const* word : L::PLACE_SIDE_WORDS)
        clean &= IsRowWord(word);
    for (char const* word : L::WHERE_DISTANCES)
        clean &= *word && !HasDigit(word);
    for (char const* word : L::WHERE_DIRECTIONS)
        clean &= *word && !HasDigit(word);
    Check(clean, "no where text holds a digit");
    Check(IsRowWord(RowWord(WhereRow::Found)) && IsRowWord(RowWord(WhereRow::Unknown)) &&
              IsRowWord(RowWord(WhereRow::Pending)) && std::string_view(RowWord(WhereRow::Found)) != "unknown",
          "row words of [a-z_], one per kind of line");
}

void AnswerChecks()
{
    BotKnowledge const bot = Bot(Side::Alliance, 12);
    MapPoint const from{0, 0.0f, 0.0f, 0.0f};
    PlaceFact const goldshire = Place(12, Side::Alliance, 5);
    PlaceFact const crossroads = Place(17, Side::Horde, 10, {1, 0.0f, 0.0f, 0.0f});
    PlaceFact goldshireSided = goldshire;
    std::vector<WhereCandidate> const things = {
        {"Innkeeper Farley", "innkeeper", "Goldshire", {0, 300.0f, -300.0f, 0.0f}, goldshire},
        {"Mailbox", "mailbox", "Goldshire", {0, 50.0f, 0.0f, 0.0f}, goldshire},
        {"Innkeeper Boorand",
         "innkeeper",
         "the Crossroads",
         {1, 10.0f, 0.0f, 0.0f},
         crossroads,
         Planner::PlaceSide::Horde},
        {"Innkeeper Allison", "innkeeper", "Stormwind", {0, 3000.0f, 0.0f, 0.0f}, Place(1519, Side::Alliance, 0)},
        {"Innkeeper Heather", "innkeeper", "Kharanos", {1, 0.0f, 0.0f, 0.0f}, Place(1, Side::Alliance, 5)},
        {"Innkeeper Firebrew", "innkeeper", "Ironforge", {0, -900.0f, 0.0f, 0.0f}, Place(1537, Side::Alliance, 0)}};

    std::vector<BotStateItem> items;
    WhereItems(bot, from, {things[0]}, items);
    Check(items.size() == 1 && items[0].text == "Innkeeper Farley, innkeeper in Goldshire; near, to the north-east." &&
              items[0].name == "Innkeeper Farley" && items[0].word == "found" && items[0].value == 424 &&
              items[0].side == "alliance",
          "a found line: name, what, town, how far, direction; its place's side word");
    WhereItems(bot, from, {things[1]}, items);
    Check(items.size() == 1 && items[0].text == "Mailbox in Goldshire; close by, to the north.",
          "a thing named by what it is is not named twice");
    WhereItems(bot, from, {things[4]}, items);
    Check(items.size() == 1 && items[0].text == "Innkeeper Heather, innkeeper in Kharanos; on another continent.",
          "another continent: no direction");
    WhereItems(bot, from, {things[2]}, items);
    Check(items.size() == 1 && items[0].word == "found" && items[0].side == "horde" &&
              items[0].text == "Innkeeper Boorand in the Crossroads; on another continent. They do not serve you.",
          "U2: a person of the other side: named with its place's side, no service word, not served");
    WhereCandidate hidden = things[2];
    hidden.fact.lowLevel = 20;
    WhereItems(bot, from, {hidden}, items);
    Check(items.size() == 1 && items[0].word == "unknown" && items[0].name == items[0].word &&
              items[0].text == L::WHERE_UNKNOWN && !Holds(items[0].text, "Boorand") &&
              !Holds(items[0].text, "Crossroads") && items[0].side.empty(),
          "the other side's town above the level: one unknown line without the name or a side");
    WhereCandidate camp{
        "Splintertree Post",      L::WHERE_TOWN, "Ashenvale", {0, 0.0f, 400.0f, 0.0f}, Place(331, Side::Horde, 10),
        Planner::PlaceSide::Horde};
    WhereItems(bot, from, {camp}, items);
    Check(items.size() == 1 && items[0].side == "horde" &&
              items[0].text == "Splintertree Post, town in Ashenvale; near, to the west. They do not serve you.",
          "the other side's camp: named as a town with its side, not served");
    goldshireSided.noSide = true;
    WhereCandidate lone{
        "Mailbox", "mailbox", "Goldshire", {0, 50.0f, 0.0f, 0.0f}, goldshireSided, Planner::PlaceSide::None};
    BotKnowledge here = bot;
    here.stayedZones = {12};
    WhereItems(here, from, {lone}, items);
    Check(items.size() == 1 && items[0].side.empty() && Holds(items[0].text, L::NOT_SERVED),
          "a place of no side known by a stay: no side word, not served");
    WhereItems(bot, from, {}, items);
    Check(items.size() == 1 && items[0].word == "unknown", "no candidate: one unknown line");
    WhereItems(bot, from, things, items);
    Check(items.size() == WHERE_SHOWN && items[0].name == "Mailbox" && items[1].name == "Innkeeper Farley" &&
              items[2].name == "Innkeeper Firebrew",
          "known things on the bot's map nearest first, cut to three");
    std::vector<WhereCandidate> const far = {things[4], things[3]};
    WhereItems(bot, from, far, items);
    Check(items.size() == 2 && items[0].name == "Innkeeper Allison" && items[1].name == "Innkeeper Heather",
          "other maps after the bot's own");
    WherePending(items);
    Check(items.size() == 1 && items[0].word == "pending" && items[0].text == L::WHERE_PENDING,
          "not ready: one pending line");

    Planner::GatherInput input;
    input.zones.push_back({12, 5, 12, Planner::ZoneSide::Alliance, 0});
    input.zones.push_back({17, 10, 25, Planner::ZoneSide::Horde, 1});
    input.spawns.push_back(
        {1, 500.0f, 500.0f, 0.0f, 7, Planner::NpcFlag::VENDOR, 0, 17, 380, 0, false, 0.0f, 0, 0.0f, true, false, true});
    Planner::PlannerIndexes const index = Planner::PlannerIndexes::Build(input);
    PlaceFact const lonely = PlaceOfService(index, index.services.front());
    Check(index.hubs.empty() && lonely.zoneId == 17 && lonely.side == Side::Alliance && !lonely.noSide &&
              lonely.lowLevel == 10 && lonely.at.mapId == 1 && lonely.radius == 0.0f,
          "a service outside a town is judged at its own spot, by its own side (an Alliance vendor in a Horde zone)");
}

// The oracle: a town of the synthetic world, its own side (its NPCs' reactions) and the lowest level each side knows
// it at by level or capital, set by hand from the plan's rule (NEVER: not by level; LC.54: both sides alike)
constexpr std::uint32_t NEVER = 1000;

struct Town
{
    char const* name;
    char const* zoneName;
    std::uint32_t zone;
    Planner::ZoneSide side;
    Planner::PlaceSide own;
    std::uint32_t low;
    std::uint32_t map;
    std::uint32_t minAlliance;
    std::uint32_t minHorde;
};

using ZS = Planner::ZoneSide;
using PS = Planner::PlaceSide;
constexpr Town TOWNS[] = {
    {"Stormwind", "Stormwind City", 1519, ZS::Alliance, PS::Alliance, 0, 0, 0, 0},
    {"Ironforge", "Ironforge City", 1537, ZS::Alliance, PS::Alliance, 0, 0, 0, 0},
    {"Darnassus", "Darnassus City", 1657, ZS::Alliance, PS::Alliance, 10, 1, 0, 0},
    {"Exodar", "Exodar City", 3557, ZS::Alliance, PS::Alliance, 0, 530, 0, 0},
    {"Orgrimmar", "Orgrimmar City", 1637, ZS::Horde, PS::Horde, 0, 1, 0, 0},
    {"Thunder Bluff", "Thunder Bluff City", 1638, ZS::Horde, PS::Horde, 0, 1, 0, 0},
    {"Undercity", "Undercity Ruins", 1497, ZS::Horde, PS::Horde, 10, 0, 0, 0},
    {"Silvermoon", "Silvermoon City", 3487, ZS::Horde, PS::Horde, 0, 530, 0, 0},
    {"Goldshire", "Elwynn Forest", 12, ZS::Alliance, PS::Alliance, 5, 0, 5, 5},
    {"Razor Hill", "Durotar", 14, ZS::Horde, PS::Horde, 5, 1, 5, 5},
    {"Sentinel Hill", "Westfall", 40, ZS::Alliance, PS::Alliance, 10, 0, 10, 10},
    {"Crossroads", "The Barrens", 17, ZS::Horde, PS::Horde, 10, 1, 10, 10},
    {"Bloodhoof Village", "Mulgore", 215, ZS::Horde, PS::Horde, 1, 1, 1, 1},
    {"Booty Bay", "Stranglethorn Vale", 33, ZS::Contested, PS::Neutral, 32, 0, 32, 32},
    {"Darkshire", "Duskwood", 10, ZS::Contested, PS::Alliance, 19, 0, 19, 19},
    {"Nighthaven", "Moonglade", 493, ZS::Sanctuary, PS::Neutral, 15, 1, 15, 15},
    {"Strahnbrad", "Alterac Mountains", 36, ZS::Alliance, PS::Neutral, 0, 0, NEVER, NEVER},
    {"Karazhan Gate", "Deadwind Pass", 41, ZS::Contested, PS::Neutral, 0, 0, NEVER, NEVER},
    {"Honor Hold", "Hellfire Peninsula", 3483, ZS::Contested, PS::Alliance, 58, 530, 58, 58},
    {"Telredor", "Zangarmarsh", 3521, ZS::Contested, PS::Alliance, 61, 530, 61, 61},
    {"Shattrath", "Terokkar", 3703, ZS::Sanctuary, PS::Neutral, 0, 530, NEVER, NEVER},
    {"Valiance Keep", "Borean Tundra", 3537, ZS::Alliance, PS::Alliance, 71, 571, 71, 71},
    {"Vengeance Landing", "Howling Fjord", 495, ZS::Horde, PS::Horde, 71, 571, 71, 71},
    {"Dalaran", "Crystalsong", 4395, ZS::Sanctuary, PS::Neutral, 0, 571, NEVER, NEVER},
    {"Bouldercrag", "Storm Peaks", 67, ZS::Contested, PS::Neutral, 80, 571, 80, 80},
    // LC18g: one contested zone with a town of each side, and a camp whose NPCs are hostile to both
    {"Astranaar", "Ashenvale", 331, ZS::Contested, PS::Alliance, 18, 1, 18, 18},
    {"Splintertree Post", "Ashenvale", 331, ZS::Contested, PS::Horde, 18, 1, 18, 18},
    {"Bloodsail Camp", "Arathi Highlands", 45, ZS::Contested, PS::None, 30, 0, NEVER, NEVER},
};
constexpr std::size_t TOWN_COUNT = sizeof(TOWNS) / sizeof(TOWNS[0]);
constexpr std::uint32_t LEVELS[] = {1, 5, 10, 11, 18, 20, 30, 40, 59, 60, 61, 70, 71, 80};
constexpr float TOWN_SPACING_YARDS = 2500.0f;
constexpr float FLIGHT_X = 30.0f;  // the flight master's spot from the town's first spawn
constexpr float FLIGHT_Y = 10.0f;

struct World
{
    Planner::PlannerIndexes index;
    std::vector<std::size_t> hubOf;  // the town's hub
    std::vector<MapPoint> centre;    // the town's first spawn
    std::vector<std::size_t> innOf;  // the town's innkeeper, into index.services
};

World Build()
{
    Planner::GatherInput input;
    std::uint32_t entry = 100;
    std::vector<std::uint32_t> perMap(1000, 0);
    World world;
    for (std::size_t town = 0; town < TOWN_COUNT; ++town)
    {
        Town const& row = TOWNS[town];
        input.zones.push_back({row.zone, row.low, row.low ? row.low + 10 : 0, row.side, row.map});
        std::uint32_t const slot = perMap[row.map]++;
        float const x = TOWN_SPACING_YARDS * static_cast<float>(slot);
        float const y = slot % 2 ? 1200.0f : -800.0f;
        std::uint32_t const area = 5000 + static_cast<std::uint32_t>(town);
        world.centre.push_back({row.map, x, y, 10.0f});
        // The reactions the game would give the town's NPCs (Planner::SideOfReactions' inverse)
        bool const hostileToAlliance = row.own == PS::Horde || row.own == PS::None;
        bool const hostileToHorde = row.own == PS::Alliance || row.own == PS::None;
        auto add = [&](float dx, float dy, std::uint32_t flags, bool mailbox = false)
        {
            input.spawns.push_back({row.map, x + dx, y + dy, 10.0f, ++entry, flags, 0, row.zone, area, 0, mailbox, 0.0f,
                                    0, 0.0f, !mailbox, hostileToAlliance, hostileToHorde});
        };
        add(0.0f, 0.0f, Planner::NpcFlag::INNKEEPER);
        add(FLIGHT_X, FLIGHT_Y, Planner::NpcFlag::FLIGHTMASTER);
        add(-10.0f, 5.0f, Planner::NpcFlag::VENDOR);
        add(0.0f, -15.0f, Planner::NpcFlag::REPAIR);
        add(5.0f, 20.0f, 0, true);
    }
    world.index = Planner::PlannerIndexes::Build(std::move(input));
    world.hubOf.assign(TOWN_COUNT, TOWN_COUNT);
    world.innOf.assign(TOWN_COUNT, 0);
    for (std::size_t hub = 0; hub < world.index.hubs.size(); ++hub)
        world.hubOf[world.index.hubs[hub].areaId - 5000] = hub;
    for (std::size_t service = 0; service < world.index.services.size(); ++service)
        if (world.index.services[service].npcFlags & Planner::NpcFlag::INNKEEPER)
            world.innOf[world.index.services[service].areaId - 5000] = service;
    return world;
}

// The sample bots: side x level x flight points (none, each town's, all) x stays (none, each town's zone, all)
struct Sample
{
    BotKnowledge bot;
    std::size_t flight;  // TOWN_COUNT = none, TOWN_COUNT + 1 = all
    std::size_t stay;
    MapPoint from;
};

bool OracleKnows(Sample const& sample, std::size_t town)
{
    Town const& row = TOWNS[town];
    if (sample.stay == TOWN_COUNT + 1 || (sample.stay < TOWN_COUNT && TOWNS[sample.stay].zone == row.zone))
        return true;
    if (sample.flight == TOWN_COUNT + 1 || sample.flight == town)
        return true;
    std::uint32_t const least = sample.bot.side == Side::Alliance ? row.minAlliance : row.minHorde;
    return sample.bot.level >= least;
}

// The one town a line names (by the town names of the table), TOWN_COUNT for none or more than one
std::size_t NamedTown(std::string_view text)
{
    std::size_t found = TOWN_COUNT;
    for (std::size_t town = 0; town < TOWN_COUNT; ++town)
        if (Holds(text, TOWNS[town].name))
        {
            if (found != TOWN_COUNT)
                return TOWN_COUNT;
            found = town;
        }
    return found;
}

float PlainYards(MapPoint const& a, MapPoint const& b) { return std::hypot(a.x - b.x, a.y - b.y); }

struct Search
{
    std::uint64_t pairs = 0;
    std::uint64_t lists = 0;
    std::uint64_t knownPairs = 0;
    std::uint64_t counterexamples = 0;

    void Report(char const* what, Sample const& sample, std::size_t town)
    {
        if (++counterexamples <= 5)
            std::printf("COUNTEREXAMPLE %s: side %d level %u flight %zu stay %zu town %s\n", what,
                        static_cast<int>(sample.bot.side), sample.bot.level, sample.flight, sample.stay,
                        town < TOWN_COUNT ? TOWNS[town].name : "-");
    }
};

// One town asked alone: a known town gives one line that names it with a distance and a direction, an unknown one
// gives one unknown line without its name
void AskTown(World const& world, Sample const& sample, std::size_t town, Search& search)
{
    Planner::Hub const& hub = world.index.hubs[world.hubOf[town]];
    WhereCandidate const thing{TOWNS[town].name,
                               L::WHERE_TOWN,
                               TOWNS[town].zoneName,
                               {hub.mapId, hub.x, hub.y, hub.z},
                               PlaceOfHub(world.index, hub),
                               hub.side};
    std::vector<BotStateItem> items;
    WhereItems(sample.bot, sample.from, {thing}, items);
    ++search.pairs;
    bool const known = OracleKnows(sample, town);
    search.knownPairs += known;
    if (items.size() != 1 || HasDigit(items[0].text))
        return search.Report("not one clean line", sample, town);
    BotStateItem const& line = items[0];
    if (known)
    {
        bool direction = hub.mapId != sample.from.mapId;
        for (char const* word : L::WHERE_DIRECTIONS)
            direction |= Holds(line.text, word);
        if (line.word != L::ROW_WHERE_FOUND || NamedTown(line.text) != town || !direction)
            search.Report("a known town not named", sample, town);
        // LC18g: the town's own side word, and NOT_SERVED exactly when it does not serve the bot's side
        PS const own = TOWNS[town].own;
        std::string const word = own == PS::None       ? ""
                                 : own == PS::Neutral  ? "neutral"
                                 : own == PS::Alliance ? "alliance"
                                                       : "horde";
        bool const serves = own == PS::Neutral || (own == PS::Alliance && sample.bot.side == Side::Alliance) ||
                            (own == PS::Horde && sample.bot.side == Side::Horde);
        if (hub.side != own || line.side != word || Holds(line.text, L::NOT_SERVED) == serves)
            search.Report("a known town's side or service wrong", sample, town);
    }
    else if (line.word != L::ROW_WHERE_UNKNOWN || line.name != line.word || Holds(line.text, TOWNS[town].name) ||
             Holds(line.text, TOWNS[town].zoneName) || !line.side.empty())
        search.Report("an unknown town named", sample, town);
}

// Every town or every innkeeper at once: each line names a town the oracle knows, the nearest known ones on the bot's
// map first, as many as the answer holds
void AskAll(World const& world, Sample const& sample, bool inns, Search& search)
{
    std::vector<WhereCandidate> things;
    for (std::size_t town = 0; town < TOWN_COUNT; ++town)
    {
        if (inns)
        {
            Planner::Service const& inn = world.index.services[world.innOf[town]];
            things.push_back({std::string("Innkeeper of ") + TOWNS[town].name,
                              ServiceWhat(Planner::ServiceKind::Innkeeper),
                              TOWNS[town].name,
                              {inn.mapId, inn.x, inn.y, inn.z},
                              PlaceOfService(world.index, inn),
                              inn.side});
        }
        else
        {
            Planner::Hub const& hub = world.index.hubs[world.hubOf[town]];
            things.push_back({TOWNS[town].name,
                              L::WHERE_TOWN,
                              TOWNS[town].zoneName,
                              {hub.mapId, hub.x, hub.y, hub.z},
                              PlaceOfHub(world.index, hub),
                              hub.side});
        }
    }
    std::vector<std::pair<float, std::size_t>> expected;
    for (std::size_t town = 0; town < TOWN_COUNT; ++town)
        if (OracleKnows(sample, town))
            expected.emplace_back(things[town].at.mapId == sample.from.mapId ? PlainYards(sample.from, things[town].at)
                                                                             : 1.0e9f + static_cast<float>(town),
                                  town);
    std::sort(expected.begin(), expected.end());
    if (expected.size() > WHERE_SHOWN)
        expected.resize(WHERE_SHOWN);

    std::vector<BotStateItem> items;
    WhereItems(sample.bot, sample.from, things, items);
    ++search.lists;
    if (expected.empty())
    {
        if (items.size() != 1 || items[0].word != L::ROW_WHERE_UNKNOWN || NamedTown(items[0].text) != TOWN_COUNT)
            search.Report(inns ? "inns: unknown answer names a town" : "towns: unknown answer names a town", sample,
                          TOWN_COUNT);
        return;
    }
    if (items.size() != expected.size())
        return search.Report(inns ? "inns: wrong count" : "towns: wrong count", sample, TOWN_COUNT);
    for (std::size_t line = 0; line < items.size(); ++line)
    {
        std::size_t const named = NamedTown(items[line].text);
        if (named == TOWN_COUNT || !OracleKnows(sample, named))
            search.Report(inns ? "inns: an unknown town named" : "towns: an unknown town named", sample, named);
        else if (expected[line].second != named)
            search.Report(inns ? "inns: not nearest first" : "towns: not nearest first", sample, named);
    }
}

void CounterexampleSearch()
{
    World const world = Build();
    bool everyTown = world.index.hubs.size() == TOWN_COUNT;
    for (std::size_t town = 0; town < TOWN_COUNT; ++town)
        everyTown &= world.hubOf[town] < TOWN_COUNT &&
                     (world.index.services[world.innOf[town]].npcFlags & Planner::NpcFlag::INNKEEPER);
    Check(everyTown, "the synthetic world: a hub and an innkeeper per town");
    if (!everyTown)
        return;

    Search search;
    std::size_t sampleIndex = 0;
    for (Side const side : {Side::Alliance, Side::Horde})
        for (std::uint32_t const level : LEVELS)
            for (std::size_t flight = 0; flight <= TOWN_COUNT + 1; ++flight)
                for (std::size_t stay = 0; stay <= TOWN_COUNT + 1; ++stay)
                {
                    Sample sample{Bot(side, level), flight, stay, world.centre[(sampleIndex++ * 7) % TOWN_COUNT]};
                    sample.from.x += 200.0f;
                    sample.from.y -= 300.0f;
                    for (std::size_t town = 0; town < TOWN_COUNT; ++town)
                    {
                        MapPoint const& at = world.centre[town];
                        if (flight == town || flight == TOWN_COUNT + 1)
                            sample.bot.flightPoints.push_back({at.mapId, at.x + FLIGHT_X, at.y + FLIGHT_Y, at.z});
                        if (stay == town || stay == TOWN_COUNT + 1)
                            sample.bot.stayedZones.push_back(TOWNS[town].zone);
                    }
                    for (std::size_t town = 0; town < TOWN_COUNT; ++town)
                        AskTown(world, sample, town, search);
                    AskAll(world, sample, false, search);
                    AskAll(world, sample, true, search);
                }
    std::printf("pairs tried: %llu (bot x town, %llu of them known), lists tried: %llu, counterexamples: %llu\n",
                static_cast<unsigned long long>(search.pairs), static_cast<unsigned long long>(search.knownPairs),
                static_cast<unsigned long long>(search.lists), static_cast<unsigned long long>(search.counterexamples));
    Check(search.knownPairs > 0 && search.knownPairs < search.pairs, "the search meets known and unknown towns");
    Check(search.counterexamples == 0, "no answer names a town the rule calls unknown, none leaves a known one out");
}
}  // namespace

// LC18a-2: the towns as the reader and the order resolver see them: a candidate under each hub's area name and once
// under its zone's name; a town named is a literal "x,y,z,map" only when the rule lets the bot know it
void TownChecks()
{
    World const world = Build();
    auto const nameOf = [](std::uint32_t id)
    {
        for (std::size_t town = 0; town < TOWN_COUNT; ++town)
        {
            if (id == TOWNS[town].zone)
                return std::string(TOWNS[town].zoneName);
            if (id == 5000 + town)
                return std::string(TOWNS[town].name);
        }
        return std::string();
    };
    MapPoint const from{0, 0.0f, 0.0f, 0.0f};
    std::vector<WhereCandidate> const towns = TownCandidates(world.index, from, nameOf);
    std::vector<std::uint32_t> zones;
    for (Town const& town : TOWNS)
        if (std::find(zones.begin(), zones.end(), town.zone) == zones.end())
            zones.push_back(town.zone);
    Check(towns.size() == TOWN_COUNT + zones.size(),
          "a candidate under the area name per town and one under the zone name per zone");
    BotKnowledge const ally = Bot(Side::Alliance, 1);
    Planner::Hub const& stormwind = world.index.hubs[world.hubOf[0]];
    char expected[96];
    std::snprintf(expected, sizeof(expected), "%.2f,%.2f,%.2f,%u", stormwind.x, stormwind.y, stormwind.z,
                  stormwind.mapId);
    auto const literal = [](std::optional<TownMatch> const& town) { return town ? town->literal : std::string(); };
    auto const named = [](std::optional<TownMatch> const& town) { return town ? town->name : std::string(); };
    Check(literal(TownSpot(ally, towns, from, "Stormwind")) == expected &&
              named(TownSpot(ally, towns, from, "stormwind")) == "Stormwind",
          "a known town by its area name: its literal and name");
    Check(literal(TownSpot(ally, towns, from, "stormwind city")) == expected &&
              named(TownSpot(ally, towns, from, "stormwind city")) == "Stormwind City",
          "a known town by its zone name");
    Check(literal(TownSpot(ally, towns, from, "Stormw")) == expected, "a part of the name, from three letters");
    // LC40: a zone with two towns, from beside one of them, on a trip to the other
    BotKnowledge const grown = Bot(Side::Alliance, 30);
    auto const hubAt = [&world](char const* name)
    {
        Planner::Hub const& hub = world.index.hubs[world.hubOf[NamedTown(name)]];
        return MapPoint{hub.mapId, hub.x, hub.y, hub.z};
    };
    MapPoint const astranaar = hubAt("Astranaar");
    MapPoint const splintertree = hubAt("Splintertree Post");
    auto const ashenvale = [&](std::optional<MapPoint> const& tripEnd)
    {
        std::vector<WhereCandidate> const seen = TownCandidates(world.index, astranaar, nameOf, tripEnd);
        std::optional<TownMatch> const town = TownSpot(grown, seen, astranaar, "Ashenvale", tripEnd);
        return town ? town->at : MapPoint{};
    };
    Check(ashenvale(std::nullopt).x == astranaar.x, "a zone's name without a trip: its town nearest the bot");
    Check(ashenvale(splintertree).x == splintertree.x,
          "a zone's name on the way to its farther town: that one, not the nearer");
    Check(ashenvale(hubAt("Goldshire")).x == astranaar.x, "a trip elsewhere: the nearer");
    MapPoint const ironforge = hubAt("Ironforge");
    Check(named(TownSpot(ally, towns, from, "City")) == "Stormwind City" &&
              named(TownSpot(ally, towns, from, "City", ironforge)) == "Ironforge City",
          "a part of several names: the trip's end decides against the nearer");
    Check(TownSpot(ally, towns, from, "Orgrimmar").has_value(), "LC.54: the other side's capital: its literal");
    Check(TownSpot(Bot(Side::Alliance, 18), towns, from, "Splintertree Post").has_value() &&
              !TownSpot(Bot(Side::Alliance, 17), towns, from, "Splintertree Post"),
          "LC.54: the other side's camp by the level range alike");
    Check(!TownSpot(ally, towns, from, "Nowhere") && !TownSpot(ally, towns, from, "") &&
              !TownSpot(ally, towns, from, "St"),
          "an unmatched, empty or too short name: no literal");
    BotKnowledge stayed = Bot(Side::Alliance, 80);
    Check(!TownSpot(stayed, towns, from, "Bloodsail Camp"), "a camp of no side: unknown by level");
    stayed.stayedZones = {45};
    Check(TownSpot(stayed, towns, from, "Bloodsail Camp").has_value(), "a stay in the zone makes its town known");
    bool whole = true;
    for (WhereCandidate const& town : towns)
    {
        whole &= town.what == L::WHERE_TOWN && !town.place.empty() && town.fact.zoneId != 0;
        std::size_t const named = NamedTown(town.name);
        if (named < TOWN_COUNT && town.name == TOWNS[named].name)
            whole &= town.serves == world.index.hubs[world.hubOf[named]].side;
    }
    Check(whole, "a town candidate is whole and serves its town's side");
}

int main()
{
    RuleChecks();
    WordChecks();
    AnswerChecks();
    TownChecks();
    CounterexampleSearch();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
