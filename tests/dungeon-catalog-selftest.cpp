/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of the dungeon catalogue's rules (src/Ai/World/Rpg/DungeonCatalogRules.h, dungeons WD5b). The
// invariants of plan section 3.3 are written first, apart from the rules they check; table cases and a search over
// generated rows, facts and vendors (the seed is printed; argv[3] replays it) then look for a counterexample to each:
// 1. an accepted offered entry has run minutes above 0, so it is never without minutes for a faction that walks or
//    has the finder;
// 2. no accepted row outside the Classic five-player finder dungeons, with a trigger to another map, a reach word
//    out of range or a number that is negative or not finite;
// 3. no provisions place beyond the bound, of the other side, or whose food needs reputation, currency or a level
//    above the band's lowest; and the nearest such vendor within the bound is never missed;
// 4. the wish's facts carry the entry's map, band, offer and figures; the finder only for the finder's reach.
// Dungeons WD8a (the gathering place; "refused" = the ground is deadly for a healthy lone bot of the faction at the
// band's top level):
// 5a. a found gathering place is never refused;
// 5b. it lies on the outside point's map within the bound, and no accepted candidate lies nearer;
// 5c. the outside point is a candidate at distance 0: a not-refused entrance gathers where it did before;
// 5d. no candidate within the bound accepted: not found, and the meeting stays the outside point;
// 5e. deadliness falls with level and with the party's members, and no party turns guard ground non-deadly.
// Dungeons-2 WE7 (WE.2; argv[1] the module root, argv[2] the DBC folder, argv[3] the seed):
// 6. a dungeon is asked for from AskFrom, never outside the finder's band: the target band's lowest level where the
//    data has one, else the target level less 2, clamped to the finder's minimum and maximum; the same level for the
//    wish's check, the seats of the request and the entry; read from LFGDungeons.dbc for every catalogue id.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "DangerRules.h"
#include "DungeonCatalogRules.h"
#include "DungeonWishRules.h"

using namespace DungeonCatalog;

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

constexpr float NOT_A_NUMBER = std::numeric_limits<float>::quiet_NaN();
constexpr float ENDLESS = std::numeric_limits<float>::infinity();
constexpr std::uint64_t SEED = 0x5D0C47A1u;

// ---- The invariants, written apart from the rules they check ----

bool FiniteNonNegative(float value) { return std::isfinite(value) && value >= 0.0f; }

// Invariant 2: what an accepted row must satisfy
bool RowSound(Row const& row, FinderFacts const& finder, TriggerFacts const& trigger)
{
    return finder.found && finder.typeId == 1 && finder.difficulty == 0 && finder.expansion == 0 &&
           finder.groupId == 1 && finder.minLevel > 0 && finder.minLevel <= finder.maxLevel && finder.maxLevel <= 255 &&
           trigger.found && trigger.targetMapId == finder.mapId && row.reach[0] <= 2 && row.reach[1] <= 2 &&
           FiniteNonNegative(row.runMinutes) && FiniteNonNegative(row.wipeRate) &&
           (!row.offered || row.runMinutes > 0.0f);
}

// Invariant 1: an offered entry has minutes for a faction with a way in
bool OfferedHasMinutes(Entry const& entry, Team team, float walkMinutes)
{
    DungeonWish::Dungeon const dungeon = ToWish(entry, team, true, walkMinutes);
    bool const way = (std::isfinite(walkMinutes) && walkMinutes >= 0.0f) || entry.ReachOf(team) == Reach::Finder;
    return !entry.row.offered || !way || DungeonWish::Minutes(dungeon, DungeonWish::Tuning{}).has_value();
}

// A generated vendor for invariant 3: its food offers and its side
struct FoodOffer
{
    bool goldOnly = true;
    std::uint32_t requiredFaction = 0;
    std::uint32_t requiredLevel = 0;
};

enum class Side : std::uint8_t
{
    None,
    Neutral,
    Alliance,
    Horde
};

struct Vendor
{
    std::uint32_t entry = 0;
    Side side = Side::Neutral;
    float distance = 0.0f;
    std::vector<FoodOffer> offers;
};

bool ServesModel(Side side, Team team)
{
    return side == Side::Neutral || (team == Team::Alliance ? side == Side::Alliance : side == Side::Horde);
}

bool HasUsableFood(Vendor const& vendor, std::uint32_t bandMinLevel)
{
    for (FoodOffer const& offer : vendor.offers)
        if (offer.goldOnly && offer.requiredFaction == 0 && offer.requiredLevel <= bandMinLevel)
            return true;
    return false;
}

// The loader's choice composed of the rules, as DungeonCatalog.cpp composes it with the vendor index's nearest
std::optional<Vendor> PickByRules(std::vector<Vendor> const& vendors, Team team, std::uint32_t bandMinLevel)
{
    std::optional<Vendor> best;
    for (Vendor const& vendor : vendors)
    {
        bool sellsFood = false;
        for (FoodOffer const& offer : vendor.offers)
            sellsFood =
                sellsFood || FoodOfferCounts(offer.goldOnly, offer.requiredFaction, offer.requiredLevel, bandMinLevel);
        if (!KeepsVendor(sellsFood, ServesModel(vendor.side, team)) || !WithinBound(vendor.distance))
            continue;
        if (!best || vendor.distance < best->distance)
            best = vendor;
    }
    return best;
}

// Invariant 5: the gathering place's model, written apart from GatheringOf
float Planar(Meeting const& a, Meeting const& b) { return std::hypot(a.x - b.x, a.y - b.y); }

bool SamePoint(Meeting const& a, Meeting const& b)
{
    return a.mapId == b.mapId && a.x == b.x && a.y == b.y && a.z == b.z;
}

// The nearest accepted yards among the outside point and the candidates, none when nothing within the bound is
template <typename Refused>
std::optional<float> NearestAccepted(Meeting const& outside, std::vector<Meeting> const& candidates, Refused refused)
{
    std::vector<Meeting> all{outside};
    all.insert(all.end(), candidates.begin(), candidates.end());
    std::optional<float> best;
    for (Meeting const& point : all)
    {
        float const yards = Planar(outside, point);
        if (point.mapId != outside.mapId || !FiniteNonNegative(yards) || yards > GATHERING_BOUND || refused(point))
            continue;
        if (!best || yards < *best)
            best = yards;
    }
    return best;
}

template <typename Refused>
void CheckGathering(Meeting const& outside, std::vector<Meeting> const& candidates, Refused refused,
                    std::string const& where)
{
    Gathering const gathering = GatheringOf(outside, candidates, refused);
    std::optional<float> const best = NearestAccepted(outside, candidates, refused);
    Check(!gathering.found || !refused(gathering.place), "invariant 5a: the place is never refused" + where);
    Check(!gathering.found ||
              (gathering.place.mapId == outside.mapId && Planar(outside, gathering.place) <= GATHERING_BOUND + 0.01f &&
               std::fabs(gathering.distance - Planar(outside, gathering.place)) < 0.01f),
          "invariant 5b: the place lies within the bound" + where);
    Check(gathering.found == best.has_value() && (!best || std::fabs(gathering.distance - *best) < 0.01f),
          "invariant 5b/5d: the nearest accepted, none nearer, none missed" + where);
    Check(refused(outside) || (gathering.found && gathering.distance == 0.0f && SamePoint(gathering.place, outside)),
          "invariant 5c: a not-refused outside point is the place" + where);

    Entry entry;
    entry.outsideMapId = outside.mapId;
    entry.x = outside.x;
    entry.y = outside.y;
    entry.z = outside.z;
    entry.gathering[static_cast<std::size_t>(Team::Horde)] = gathering;
    Meeting const meeting = MeetingOf(entry, Team::Horde);
    Check(SamePoint(meeting, gathering.found ? gathering.place : outside),
          "invariant 5d: the meeting is the place, else the outside point" + where);
    Check(SamePoint(MeetingOf(entry, Team::Alliance), outside),
          "the other faction's unresolved place is its own" + where);
}

int DangerOf(DangerRules::Ground ground) { return static_cast<int>(ground); }

DangerRules::CellFacts OneRank(AwarenessRules::Rank rank, std::uint8_t level)
{
    DangerRules::CellFacts facts;
    facts.level[static_cast<std::size_t>(rank)] = level;
    facts.count[static_cast<std::size_t>(rank)] = 1;
    return facts;
}

// ---- Table cases ----

FinderFacts BaseFinder()
{
    FinderFacts finder;
    finder.found = true;
    finder.name = "test dungeon";
    finder.mapId = 389;
    finder.minLevel = 13;
    finder.maxLevel = 18;
    finder.typeId = FINDER_TYPE_DUNGEON;
    finder.difficulty = FINDER_DIFFICULTY_NORMAL;
    finder.expansion = FINDER_EXPANSION_CLASSIC;
    finder.groupId = FINDER_GROUP_CLASSIC;
    return finder;
}

TriggerFacts BaseTrigger()
{
    TriggerFacts trigger;
    trigger.found = true;
    trigger.mapId = 1;
    trigger.x = 1811.0f;
    trigger.y = -4410.0f;
    trigger.z = -18.0f;
    trigger.targetMapId = 389;
    trigger.targetX = 3.8f;
    trigger.targetY = -14.8f;
    trigger.targetZ = -17.8f;
    return trigger;
}

Row BaseRow()
{
    Row row;
    row.id = 4;
    row.trigger = 2230;
    row.runMinutes = 23.0f;
    row.wipeRate = 0.0f;
    row.offered = true;
    return row;
}

void Refusals()
{
    FinderFacts const finder = BaseFinder();
    TriggerFacts const trigger = BaseTrigger();
    Row const row = BaseRow();
    Check(CheckRow(row, finder, trigger) == RowRefusal::None, "a sound row is accepted");

    FinderFacts missing = finder;
    missing.found = false;
    Check(CheckRow(row, missing, trigger) == RowRefusal::UnknownId, "an unknown finder id is refused");

    for (int field = 0; field < 6; ++field)
    {
        FinderFacts other = finder;
        if (field == 0)
            other.typeId = 2;  // a raid
        else if (field == 1)
            other.difficulty = 1;  // heroic
        else if (field == 2)
            other.expansion = 1;  // Outland
        else if (field == 3)
            other.groupId = 2;
        else if (field == 4)
            other.minLevel = 0;
        else
            other.minLevel = other.maxLevel + 1;
        Check(CheckRow(row, other, trigger) == RowRefusal::NotClassicParty,
              "not a Classic five-player dungeon: field " + std::to_string(field));
    }

    TriggerFacts noTrigger = trigger;
    noTrigger.found = false;
    Check(CheckRow(row, finder, noTrigger) == RowRefusal::UnknownTrigger, "an unknown trigger is refused");
    TriggerFacts elsewhere = trigger;
    elsewhere.targetMapId = 43;
    Check(CheckRow(row, finder, elsewhere) == RowRefusal::TriggerElsewhere, "a trigger to another map is refused");
    TriggerFacts badPlace = trigger;
    badPlace.z = NOT_A_NUMBER;
    Check(CheckRow(row, finder, badPlace) == RowRefusal::TriggerElsewhere, "a trigger without a place is refused");

    Row badReach = row;
    badReach.reach[1] = 3;
    Check(CheckRow(badReach, finder, trigger) == RowRefusal::BadReach, "a reach word out of range is refused");

    for (float const bad : {-1.0f, NOT_A_NUMBER, ENDLESS})
    {
        Row minutes = row;
        minutes.runMinutes = bad;
        Check(CheckRow(minutes, finder, trigger) == RowRefusal::BadNumber, "bad run minutes are refused");
        Row wipes = row;
        wipes.wipeRate = bad;
        Check(CheckRow(wipes, finder, trigger) == RowRefusal::BadNumber, "a bad wipe rate is refused");
    }

    Row unmeasured = row;
    unmeasured.runMinutes = 0.0f;
    Check(CheckRow(unmeasured, finder, trigger) == RowRefusal::OfferedUnmeasured,
          "an offered row without run minutes is refused");
    unmeasured.offered = false;
    Check(CheckRow(unmeasured, finder, trigger) == RowRefusal::None, "an unoffered unmeasured row is kept");

    for (std::size_t word = 0; word < ROW_REFUSAL_WORDS.size(); ++word)
        Check(word == 0 ? ROW_REFUSAL_WORDS[word].empty() : !ROW_REFUSAL_WORDS[word].empty(),
              "every refusal has a word");
}

void FoodRules()
{
    Check(FoodOfferCounts(true, 0, 0, 13), "plain food counts");
    Check(FoodOfferCounts(true, 0, 13, 13), "food for the band's lowest level counts");
    Check(!FoodOfferCounts(true, 0, 14, 13), "food above the band's lowest level does not count");
    Check(!FoodOfferCounts(false, 0, 0, 13), "food for currency does not count");
    Check(!FoodOfferCounts(true, 72, 0, 13), "food behind a reputation does not count");
    Check(KeepsVendor(true, true) && !KeepsVendor(true, false) && !KeepsVendor(false, true), "the vendor's keep");
    Check(WithinBound(0.0f) && WithinBound(PROVISIONS_BOUND), "the bound holds its edge");
    Check(!WithinBound(PROVISIONS_BOUND + 0.5f) && !WithinBound(-1.0f) && !WithinBound(NOT_A_NUMBER) &&
              !WithinBound(ENDLESS),
          "beyond the bound or no distance");

    // The nearest vendor of the other side or with only reputation food loses to a farther one that serves
    std::vector<Vendor> vendors = {
        {1, Side::Horde, 50.0f, {{true, 0, 0}}},
        {2, Side::Alliance, 80.0f, {{true, 529, 0}}},
        {3, Side::Neutral, 300.0f, {{true, 0, 5}}},
        {4, Side::Alliance, 200.0f, {{true, 0, 0}}},
    };
    std::optional<Vendor> const alliance = PickByRules(vendors, Team::Alliance, 13);
    Check(alliance && alliance->entry == 4, "the alliance's place is its own nearest with plain food");
    std::optional<Vendor> const horde = PickByRules(vendors, Team::Horde, 13);
    Check(horde && horde->entry == 1, "the horde's place is its own vendor");
    vendors = {{5, Side::Neutral, PROVISIONS_BOUND + 1.0f, {{true, 0, 0}}}};
    Check(!PickByRules(vendors, Team::Alliance, 13), "no place just beyond the bound");
}

FinderFacts BaseRaidFinder()
{
    FinderFacts finder = BaseFinder();
    finder.mapId = 409;
    finder.minLevel = 60;
    finder.maxLevel = 83;
    finder.targetMin = 60;
    finder.typeId = FINDER_TYPE_RAID;
    finder.groupId = FINDER_GROUP_CLASSIC_RAID;
    finder.size = 40;
    return finder;
}

Row BaseRaidRow()
{
    Row row;
    row.id = 48;
    row.trigger = 3528;
    row.tier = 1;
    row.tanksMin = 3;
    row.tanksMax = 5;
    row.healersMin = 8;
    row.healersMax = 12;
    return row;
}

// PvE development WPE30: raid rows beside party rows, and the raid's candidates
void Raids()
{
    FinderFacts const finder = BaseRaidFinder();
    TriggerFacts trigger = BaseTrigger();
    trigger.targetMapId = finder.mapId;
    TriggerFacts const none;
    Row const row = BaseRaidRow();
    Check(CheckRaidRow(row, finder, trigger, none) == RowRefusal::None, "a sound raid row is accepted");
    Check(CheckRow(row, finder, trigger) == RowRefusal::NotClassicParty, "a raid row is refused as a party's");
    Check(CheckRaidRow(BaseRow(), BaseFinder(), BaseTrigger(), none) == RowRefusal::NotClassicRaid,
          "a party row is refused as a raid's");
    Row seats = row;
    seats.tanksMin = 6;
    Check(CheckRaidRow(seats, finder, trigger, none) == RowRefusal::BadSeats, "a range upside down is refused");
    seats = row;
    seats.healersMax = 35;
    Check(CheckRaidRow(seats, finder, trigger, none) == RowRefusal::BadSeats, "seats that fill the raid are refused");
    Row doored = row;
    doored.door = 1468;
    Check(CheckRaidRow(doored, finder, trigger, none) == RowRefusal::UnknownTrigger, "an unknown door is refused");
    TriggerFacts door = BaseTrigger();
    door.mapId = 0;
    door.x = 5.0f;
    Entry const outer = RaidEntryOf(doored, finder, trigger, door);
    Check(outer.outsideMapId == 0 && outer.x == 5.0f && outer.size == 40, "the raid gathers at its outer door");

    Entry const raid = RaidEntryOf(row, finder, trigger, none);
    Check(raid.outsideMapId == trigger.mapId && raid.askFrom == 60, "without a door the entrance's outside point");
    Check(LeastToGo(40) == 36 && LeastToGo(20) == 18, "the least to go is the size less a tenth");
    auto const judged = [&](bool open, std::uint32_t copy, bool mayEnter, std::uint32_t leaderCopy)
    { return CheckRaider(raid, open, 60, RaidFacts{copy, mayEnter}, leaderCopy); };
    Check(judged(true, 0, true, 0) == RaidRefusal::None, "an unsaved member with entry is a candidate");
    Check(judged(false, 0, true, 0) == RaidRefusal::Tier, "a closed tier offers nothing");
    Check(judged(true, 0, false, 0) == RaidRefusal::Entry, "without entry no candidate");
    Check(judged(true, 7, true, 0) == RaidRefusal::Lockout, "saved, the leader not: saved elsewhere");
    Check(judged(true, 7, true, 8) == RaidRefusal::Lockout, "saved to another copy than the leader's");
    Check(judged(true, 8, true, 8) == RaidRefusal::None, "the leader's save picks the copy");
    Check(judged(true, 0, true, 8) == RaidRefusal::None, "an unsaved member joins the leader's copy");
    Check(CheckRaider(raid, true, 59, RaidFacts{0, true}, 0) == RaidRefusal::Band, "below the band");
    Check(IsRaidLevel({raid}, 60) && !IsRaidLevel({raid}, 59) && !IsRaidLevel({}, 60), "a level some raid takes");
}

// The dungeon finder's records, read as the talent selftest reads its tables: header (records, fields, record size,
// string block size), then records of uint32 fields
std::vector<std::vector<std::uint32_t>> ReadDbc(std::filesystem::path const& file)
{
    std::ifstream in(file, std::ios::binary);
    char magic[4]{};
    std::uint32_t header[4]{};
    in.read(magic, 4);
    in.read(reinterpret_cast<char*>(header), sizeof(header));
    if (!in || std::string(magic, 4) != "WDBC" || header[2] != header[1] * 4)
        return {};
    std::vector<std::vector<std::uint32_t>> records(header[0], std::vector<std::uint32_t>(header[1]));
    for (auto& record : records)
        in.read(reinterpret_cast<char*>(record.data()), static_cast<std::streamsize>(header[2]));
    return in ? records : std::vector<std::vector<std::uint32_t>>{};
}

// The catalogue's ids: the rows `(<id>,` of the seeding update
std::vector<std::uint32_t> CatalogueIds(std::filesystem::path const& file)
{
    std::vector<std::uint32_t> ids;
    std::ifstream in(file);
    std::string line;
    while (std::getline(in, line))
    {
        if (line.size() < 3 || line[0] != '(' || line[1] < '0' || line[1] > '9')
            continue;
        std::size_t const comma = line.find(',');
        if (comma != std::string::npos)
            ids.push_back(static_cast<std::uint32_t>(std::strtoul(line.c_str() + 1, nullptr, 10)));
    }
    return ids;
}

// The raid rows of the seeding update are Classic raids by the finder's records
void RaidRows(std::filesystem::path const& root, std::filesystem::path const& dbc)
{
    std::vector<std::uint32_t> const ids =
        CatalogueIds(root / "data" / "sql" / "playerbots" / "updates" / "2026_12_24_03_playerbots_raid_catalogue.sql");
    Check(ids.size() == 5, "the raid update lists 5 ids, found " + std::to_string(ids.size()));
    std::vector<std::vector<std::uint32_t>> const records = ReadDbc(dbc / "LFGDungeons.dbc");
    for (std::uint32_t const id : ids)
    {
        auto const found = std::find_if(records.begin(), records.end(), [id](std::vector<std::uint32_t> const& r)
                                        { return r.size() > 31 && r[0] == id; });
        FinderFacts finder;
        if (found != records.end())
        {
            std::vector<std::uint32_t> const& r = *found;
            finder.typeId = r[26];
            finder.difficulty = r[24];
            finder.expansion = r[29];
            finder.groupId = r[31];
        }
        Check(IsClassicRaid(finder) && !IsClassicParty(finder), "id " + std::to_string(id) + " is a Classic raid");
    }
}

Entry BaseEntry() { return EntryOf(BaseRow(), BaseFinder(), BaseTrigger()); }

// Invariant 6, written apart from AskFrom: what the finder's facts say a dungeon is asked from (WE.2)
std::uint32_t ExpectedAsk(FinderFacts const& finder)
{
    std::int64_t from = finder.minLevel;
    if (finder.targetMin)
        from = finder.targetMin;
    else if (finder.targetLevel > 2)
        from = static_cast<std::int64_t>(finder.targetLevel) - 2;
    from = std::max<std::int64_t>(from, finder.minLevel);
    from = std::min<std::int64_t>(from, finder.maxLevel);
    return static_cast<std::uint32_t>(from);
}

// Invariants A (the band), B/C (the rule's source), D (the wish, the check and the seats follow) for one finder row
void CheckAsk(FinderFacts const& finder, std::string const& where)
{
    std::uint32_t const ask = AskFrom(finder);
    Check(finder.minLevel <= ask && ask <= finder.maxLevel, "A: asked from inside the finder's band" + where);
    Check(ask == ExpectedAsk(finder), "B/C: asked from the target band's lowest, else the target less 2" + where);
    if (finder.targetMin && finder.targetMin >= finder.minLevel && finder.targetMin <= finder.maxLevel)
        Check(ask == finder.targetMin, "B: the data's target minimum" + where);
    Row row = BaseRow();
    row.offered = true;
    row.runMinutes = 20.0f;
    TriggerFacts trigger = BaseTrigger();
    trigger.targetMapId = finder.mapId;
    Entry const entry = EntryOf(row, finder, trigger);
    Check(entry.askFrom == ask && entry.targetMin == finder.targetMin && entry.targetMax == finder.targetMax &&
              entry.minLevel == finder.minLevel && entry.maxLevel == finder.maxLevel,
          "the entry keeps both bands" + where);
    DungeonWish::Tuning const tuning;
    DungeonWish::Dungeon const wish = ToWish(entry, Team::Alliance, true, 10.0f);
    auto const band = [&](std::uint32_t level)
    { return DungeonWish::Check(wish, static_cast<std::uint8_t>(level), false, tuning) == DungeonWish::Refusal::Band; };
    Check(ask == 0 || band(ask - 1), "D: one level below the asked-from level is refused" + where);
    Check(!band(ask) && !band(finder.maxLevel), "D: the asked-from level and the finder's maximum pass" + where);
    Check(band(finder.maxLevel + 1), "D: above the finder's maximum is refused" + where);
    AssemblyRules::Request const request = DungeonWish::RequestOf(0, wish);
    Check(!request.slots.empty() && request.slots.front().minLevel == ask &&
              request.slots.front().maxLevel == finder.maxLevel,
          "D: the seats are asked from the asked-from level to the finder's maximum" + where);
}

void AskFromRows(std::filesystem::path const& root, std::filesystem::path const& dbc)
{
    std::vector<std::uint32_t> const ids = CatalogueIds(root / "data" / "sql" / "playerbots" / "updates" /
                                                        "2026_12_13_00_playerbots_dungeon_catalogue.sql");
    Check(ids.size() == 28, "the catalogue's seeding update lists 28 ids, found " + std::to_string(ids.size()));
    std::vector<std::vector<std::uint32_t>> const records = ReadDbc(dbc / "LFGDungeons.dbc");
    Check(!records.empty(), "LFGDungeons.dbc is read");
    std::vector<std::pair<std::uint32_t, std::uint32_t>> const pins = {{4, 15},  {6, 17},   {1, 17},  {8, 18},
                                                                       {12, 22}, {16, 24},  {2, 58},  {38, 58},
                                                                       {40, 58}, {274, 58}, {32, 57}, {36, 58}};
    std::vector<std::pair<std::uint32_t, std::uint32_t>> asks;
    for (std::uint32_t const id : ids)
    {
        auto const found = std::find_if(records.begin(), records.end(), [id](std::vector<std::uint32_t> const& r)
                                        { return r.size() > 31 && r[0] == id; });
        Check(found != records.end(), "the catalogue id " + std::to_string(id) + " has a finder record");
        if (found == records.end())
            continue;
        std::vector<std::uint32_t> const& r = *found;
        FinderFacts finder;
        finder.found = true;
        finder.name = "row";
        finder.mapId = r[23];
        finder.minLevel = r[18];
        finder.maxLevel = r[19];
        finder.targetLevel = r[20];
        finder.targetMin = r[21];
        finder.targetMax = r[22];
        finder.difficulty = r[24];
        finder.typeId = r[26];
        finder.expansion = r[29];
        finder.groupId = r[31];
        std::string const where = " (id " + std::to_string(id) + ")";
        CheckAsk(finder, where);
        asks.emplace_back(id, AskFrom(finder));
    }
    for (auto const& [id, ask] : pins)
    {
        auto const found = std::find_if(asks.begin(), asks.end(), [id](auto const& p) { return p.first == id; });
        Check(found != asks.end() && found->second == ask,
              "pin: id " + std::to_string(id) + " is asked from " + std::to_string(ask));
    }

    // Synthetic rows: no data's help
    FinderFacts finder = BaseFinder();  // 13-18
    Check(AskFrom(finder) == 13, "no target facts: the finder's minimum");
    finder.targetLevel = 2;
    Check(AskFrom(finder) == 13, "a target level of 2 or less: the finder's minimum");
    finder.targetLevel = 16;
    Check(AskFrom(finder) == 14, "no target band: the target level less 2");
    finder.targetLevel = 14;
    Check(AskFrom(finder) == 13, "the target level less 2 below the finder's minimum: the minimum");
    finder.targetLevel = 90;
    Check(AskFrom(finder) == 18, "the target level far above: the finder's maximum");
    finder.targetMin = 10;
    Check(AskFrom(finder) == 13, "a target minimum below the finder's: the finder's minimum");
    finder.targetMin = 30;
    Check(AskFrom(finder) == 18, "a target minimum above the finder's maximum: the maximum, never an empty band");
    finder.targetMin = 15;
    Check(AskFrom(finder) == 15, "a target minimum inside the band");
}

void Wish()
{
    Entry entry = BaseEntry();
    // Dungeons WD6a: the entry keeps the outside point and the teleport's arrival point, the end of a trip in
    Check(entry.outsideMapId == 1 && entry.x == 1811.0f && entry.z == -18.0f && entry.mapId == 389 &&
              entry.insideX == 3.8f && entry.insideY == -14.8f && entry.insideZ == -17.8f,
          "the entry keeps the trigger's outside point and its arrival point inside");
    entry.row.reach = {static_cast<std::uint8_t>(Reach::Walk), static_cast<std::uint8_t>(Reach::Finder)};
    DungeonWish::Dungeon const alliance = ToWish(entry, Team::Alliance, true, 12.0f);
    Check(alliance.map == 389 && alliance.minLevel == 13 && alliance.maxLevel == 18 && alliance.offered &&
              alliance.tierOpen && alliance.walkMinutes == 12.0f && !alliance.finder && alliance.runMinutes == 23.0f &&
              alliance.wipeRate == 0.0f,
          "the wish carries the entry's facts");
    DungeonWish::Dungeon const horde = ToWish(entry, Team::Horde, false, -1.0f);
    Check(horde.finder && !horde.tierOpen && horde.walkMinutes < 0.0f, "the horde has the finder, no walk");
    // Dungeons-2 WE7: the wish asks from the target band's lowest level, the entry keeps the finder's
    FinderFacts targeted = BaseFinder();
    targeted.targetLevel = 16;
    targeted.targetMin = 15;
    targeted.targetMax = 16;
    Entry const aimed = EntryOf(BaseRow(), targeted, BaseTrigger());
    Check(aimed.minLevel == 13 && aimed.askFrom == 15 && ToWish(aimed, Team::Alliance, true, 12.0f).minLevel == 15,
          "a target minimum of 15: the wish asks from 15, the entry keeps 13");
    Check(DungeonWish::Minutes(horde, DungeonWish::Tuning{}).has_value(), "the finder gives minutes");

    // Dungeons-2 WE11: the nights' figures (Ragefire Chasm: 31 minutes, 0.08 wipes per run) are a sound row, the wish
    // carries them, and its minutes are the walk, the wait for a party, the run and its wipes
    Row nights = BaseRow();
    nights.runMinutes = 31.0f;
    nights.wipeRate = 0.08f;
    Check(CheckRow(nights, BaseFinder(), BaseTrigger()) == RowRefusal::None, "the nights' figures make a sound row");
    Entry nightsEntry = EntryOf(nights, BaseFinder(), BaseTrigger());
    nightsEntry.row.reach = {static_cast<std::uint8_t>(Reach::Walk), static_cast<std::uint8_t>(Reach::Finder)};
    DungeonWish::Dungeon const measured = ToWish(nightsEntry, Team::Alliance, true, 12.0f);
    DungeonWish::Tuning const tuning;
    std::optional<float> const nightsMinutes = DungeonWish::Minutes(measured, tuning);
    Check(measured.runMinutes == 31.0f && measured.wipeRate == 0.08f && nightsMinutes.has_value() &&
              std::fabs(*nightsMinutes - (12.0f + tuning.partyWaitMinutes + 31.0f + 0.08f * tuning.wipeMinutes)) <
                  0.001f &&
              std::fabs(*nightsMinutes - 44.48f) < 0.001f,
          "the wish's minutes are the walk, the party wait, the nights' run and its wipes: 44.48");

    // Dungeons WD6c: a finder row's party meets in the capital nearest to the asker, a walk row's as before
    entry.provisions[static_cast<std::size_t>(Team::Horde)] = Provisions{};
    entry.provisions[static_cast<std::size_t>(Team::Horde)].found = true;
    entry.provisions[static_cast<std::size_t>(Team::Horde)].mapId = 1;
    entry.provisions[static_cast<std::size_t>(Team::Horde)].x = 1700.0f;
    std::vector<Meeting> const capitals = {
        {0, 1500.0f, 200.0f, 10.0f}, {1, 1600.0f, -4400.0f, 10.0f}, {1, 9900.0f, 2300.0f, 1300.0f}};
    Meeting const near = MeetingOf(entry, Team::Horde, capitals, {1, 1800.0f, -4000.0f, 0.0f});
    Check(near.mapId == 1 && near.x == 1600.0f, "a finder row meets in the asker's nearest capital on its map");
    Meeting const away = MeetingOf(entry, Team::Horde, capitals, {530, 0.0f, 0.0f, 0.0f});
    Check(away.mapId == 0 && away.x == 1500.0f, "an asker on a map without a capital meets in the first capital");
    Meeting const none = MeetingOf(entry, Team::Horde, {}, {1, 1800.0f, -4000.0f, 0.0f});
    Check(none.mapId == 1 && none.x == 1700.0f, "no capitals: the finder row meets as before");
    Meeting const walk = MeetingOf(entry, Team::Alliance, capitals, {1, 1800.0f, -4000.0f, 0.0f});
    Check(walk.mapId == 1 && walk.x == 1811.0f, "a walk row meets at its provisions or entrance, not a capital");
    entry.row.reach = {9, 0};
    Check(entry.ReachOf(Team::Alliance) == Reach::Unknown, "a reach out of range reads as unknown");
    Check(entry.outsideMapId == 1 && entry.x == 1811.0f, "the entry keeps the outside position");
}

// Dungeons WD8a: the gathering place and the party condition
void GatheringTable()
{
    Meeting const outside{1, 100.0f, 100.0f, 0.0f};
    // A candidate's z names it; z 0 is the outside point
    auto const refusing = [](std::vector<float> zs)
    {
        return [zs](Meeting const& point)
        {
            for (float const z : zs)
                if (point.z == z)
                    return true;
            return false;
        };
    };
    std::vector<Meeting> const candidates = {{1, 150.0f, 100.0f, 1.0f},
                                             {1, 180.0f, 100.0f, 2.0f},
                                             {1, 100.0f, 300.0f, 3.0f},
                                             {0, 101.0f, 100.0f, 4.0f},
                                             {1, 350.0f, 100.0f, 5.0f}};

    Gathering const clear = GatheringOf(outside, candidates, refusing({}));
    Check(clear.found && clear.distance == 0.0f && SamePoint(clear.place, outside), "a clear entrance gathers there");
    CheckGathering(outside, candidates, refusing({}), " (clear)");

    Gathering const near = GatheringOf(outside, candidates, refusing({0.0f, 1.0f}));
    Check(near.found && near.place.z == 2.0f && std::fabs(near.distance - 80.0f) < 0.01f,
          "a refused entrance gathers at the nearest clear candidate, not one on another map");
    Check(near.read == 4 && near.refused == 2, "the counts read the candidates within the bound on the map");
    CheckGathering(outside, candidates, refusing({0.0f, 1.0f}), " (refused entrance)");

    Gathering const beyond = GatheringOf(outside, candidates, refusing({0.0f, 1.0f, 2.0f}));
    Check(beyond.found && beyond.place.z == 3.0f, "a candidate at the bound is within it");
    Gathering const none = GatheringOf(outside, candidates, refusing({0.0f, 1.0f, 2.0f, 3.0f}));
    Check(!none.found && none.read == 4 && none.refused == 4,
          "all within the bound refused: not found (the far clear one and the other map's do not count)");
    CheckGathering(outside, candidates, refusing({0.0f, 1.0f, 2.0f, 3.0f}), " (all refused)");
    Gathering const empty = GatheringOf(outside, {}, refusing({0.0f}));
    Check(!empty.found && empty.read == 1 && empty.refused == 1, "a refused entrance without candidates: not found");

    // The provisions place still wins over a found gathering place
    Entry entry;
    entry.outsideMapId = 1;
    entry.x = 100.0f;
    entry.y = 100.0f;
    std::size_t const horde = static_cast<std::size_t>(Team::Horde);
    entry.gathering[horde] = near;
    Check(SamePoint(MeetingOf(entry, Team::Horde), near.place), "without provisions the party meets at the place");
    entry.provisions[horde].found = true;
    entry.provisions[horde].mapId = 1;
    entry.provisions[horde].x = 400.0f;
    Check(MeetingOf(entry, Team::Horde).x == 400.0f, "a provisions place still wins");
    entry.row.reach = {static_cast<std::uint8_t>(Reach::Walk), static_cast<std::uint8_t>(Reach::Walk)};
    Check(MeetingOf(entry, Team::Horde, {{1, 0.0f, 0.0f, 0.0f}}, outside).x == 400.0f,
          "a walk row's capitals do not change it");

    // The party condition (5e)
    using DangerRules::Condition;
    using DangerRules::Ground;
    using DangerRules::JudgeGround;
    DangerRules::CellFacts const elite = OneRank(AwarenessRules::Rank::Elite, 33);
    Check(JudgeGround(elite, 30, DangerRules::HEALTHY) == Ground::Deadly, "an elite 3 above refuses a lone bot");
    Check(JudgeGround(elite, 30, Condition{100, false, PARTY_MEMBERS}) == Ground::Passable,
          "five members accept the cell a lone bot is refused");
    Check(JudgeGround(elite, 30, Condition{100, false, 0}) == Ground::Deadly &&
              JudgeGround(elite, 30, Condition{100, false, 1}) == Ground::Deadly,
          "no members or one is a lone bot");
    Check(JudgeGround(elite, 30, Condition{100, true, PARTY_MEMBERS}) == Ground::Deadly, "a sick party stays refused");
    DangerRules::CellFacts guards;
    guards.guards = true;
    Check(JudgeGround(guards, 80, Condition{100, false, 255}) == Ground::Deadly, "guards refuse any party");
    Check(JudgeGround(OneRank(AwarenessRules::Rank::Boss, 30), 30, Condition{100, false, PARTY_MEMBERS}) ==
              Ground::Deadly,
          "a boss of the party's level outweighs five");
}

// ---- The search ----

struct Rng
{
    std::uint64_t state;
    std::uint64_t Next()
    {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    }
    std::uint32_t Below(std::uint32_t n) { return static_cast<std::uint32_t>(Next() % n); }
    float Uniform(float low, float high) { return low + (high - low) * static_cast<float>(Next() % 10001) / 10000.0f; }
    bool Chance(std::uint32_t percent) { return Below(100) < percent; }
};

float NumberOf(Rng& rng)
{
    switch (rng.Below(8))
    {
        case 0:
            return 0.0f;
        case 1:
            return -rng.Uniform(0.1f, 10.0f);
        case 2:
            return NOT_A_NUMBER;
        case 3:
            return ENDLESS;
        default:
            return rng.Uniform(0.0f, 90.0f);
    }
}

void Search(std::uint64_t seed)
{
    std::cout << "dungeon-catalog: seed " << seed << "\n";
    Rng rng{seed ? seed : 1};
    std::uint32_t accepted = 0;
    std::uint32_t withPlace = 0;
    for (int round = 0; round < 20000; ++round)
    {
        FinderFacts finder = BaseFinder();
        finder.found = rng.Chance(95);
        finder.typeId = rng.Chance(85) ? 1 : rng.Below(7);
        finder.difficulty = rng.Chance(85) ? 0 : rng.Below(3);
        finder.expansion = rng.Chance(85) ? 0 : rng.Below(3);
        finder.groupId = rng.Chance(85) ? 1 : rng.Below(5);
        finder.minLevel = rng.Below(70);
        finder.maxLevel = finder.minLevel + rng.Below(15) - (rng.Chance(10) ? 20 : 0);
        finder.targetLevel = rng.Chance(30) ? 0 : rng.Below(80);
        finder.targetMin = rng.Chance(40) ? 0 : rng.Below(80);
        finder.targetMax = finder.targetMin + rng.Below(5);
        TriggerFacts trigger = BaseTrigger();
        trigger.found = rng.Chance(95);
        trigger.targetMapId = rng.Chance(90) ? finder.mapId : rng.Below(600);
        Row row = BaseRow();
        row.runMinutes = NumberOf(rng);
        row.wipeRate = NumberOf(rng);
        row.reach = {static_cast<std::uint8_t>(rng.Below(4)), static_cast<std::uint8_t>(rng.Below(4))};
        row.offered = rng.Chance(50);

        bool const accept = CheckRow(row, finder, trigger) == RowRefusal::None;
        Check(!accept || RowSound(row, finder, trigger),
              "invariant 2: an accepted row is sound (round " + std::to_string(round) + ")");
        Check(accept || !RowSound(row, finder, trigger),
              "a sound row is never refused (round " + std::to_string(round) + ")");
        if (!accept)
            continue;
        ++accepted;

        Entry const entry = EntryOf(row, finder, trigger);
        Check(
            entry.askFrom == ExpectedAsk(finder) && entry.askFrom >= entry.minLevel && entry.askFrom <= entry.maxLevel,
            "invariant 6: asked from inside the finder's band (round " + std::to_string(round) + ")");
        float const walk = rng.Chance(50) ? rng.Uniform(0.0f, 40.0f) : (rng.Chance(50) ? -1.0f : NOT_A_NUMBER);
        for (Team const team : {Team::Alliance, Team::Horde})
        {
            Check(OfferedHasMinutes(entry, team, walk),
                  "invariant 1: an offered entry has minutes (round " + std::to_string(round) + ")");
            DungeonWish::Dungeon const wish = ToWish(entry, team, true, walk);
            Check(wish.map == entry.mapId && wish.minLevel == entry.askFrom && wish.maxLevel == entry.maxLevel &&
                      wish.offered == row.offered && wish.finder == (entry.ReachOf(team) == Reach::Finder),
                  "invariant 4: the wish carries the entry (round " + std::to_string(round) + ")");
        }

        std::vector<Vendor> vendors(rng.Below(8));
        for (std::size_t i = 0; i < vendors.size(); ++i)
        {
            Vendor& vendor = vendors[i];
            vendor.entry = static_cast<std::uint32_t>(i + 1);
            vendor.side = static_cast<Side>(rng.Below(4));
            vendor.distance = rng.Chance(5) ? NOT_A_NUMBER : rng.Uniform(0.0f, 2.0f * PROVISIONS_BOUND);
            vendor.offers.resize(rng.Below(3));
            for (FoodOffer& offer : vendor.offers)
            {
                offer.goldOnly = rng.Chance(85);
                offer.requiredFaction = rng.Chance(85) ? 0 : 529;
                offer.requiredLevel = rng.Chance(60) ? 0 : rng.Below(70);
            }
        }
        for (Team const team : {Team::Alliance, Team::Horde})
        {
            std::optional<Vendor> const pick = PickByRules(vendors, team, finder.minLevel);
            if (pick)
            {
                ++withPlace;
                Check(pick->distance >= 0.0f && pick->distance <= PROVISIONS_BOUND,
                      "invariant 3: the place is within the bound (round " + std::to_string(round) + ")");
                Check(ServesModel(pick->side, team),
                      "invariant 3: the place serves the faction (round " + std::to_string(round) + ")");
                Check(HasUsableFood(*pick, finder.minLevel),
                      "invariant 3: the place sells usable food (round " + std::to_string(round) + ")");
            }
            for (Vendor const& vendor : vendors)
            {
                bool const qualifies = ServesModel(vendor.side, team) && HasUsableFood(vendor, finder.minLevel) &&
                                       FiniteNonNegative(vendor.distance) && vendor.distance <= PROVISIONS_BOUND;
                Check(
                    !qualifies || (pick && pick->distance <= vendor.distance),
                    "invariant 3: the nearest qualifying vendor is never missed (round " + std::to_string(round) + ")");
            }
        }
    }
    Check(accepted > 1000 && withPlace > 1000, "the search reached accepted rows and places");
}

// Invariant 5 over generated entrances, candidates and ground (the seed is Search's)
void GatheringSearch(std::uint64_t seed)
{
    Rng rng{(seed ? seed : 1) ^ 0x9E3779B97F4A7C15u};
    std::uint32_t found = 0;
    std::uint32_t moved = 0;
    for (int round = 0; round < 20000; ++round)
    {
        std::string const where = " (round " + std::to_string(round) + ")";
        Meeting const outside{rng.Below(2), rng.Uniform(-5000.0f, 5000.0f), rng.Uniform(-5000.0f, 5000.0f), -1.0f};
        std::vector<Meeting> candidates(rng.Below(40));
        for (std::size_t i = 0; i < candidates.size(); ++i)
        {
            float const angle = rng.Uniform(0.0f, 6.2832f);
            float const yards = rng.Chance(5) ? GATHERING_BOUND : rng.Uniform(0.0f, 2.0f * GATHERING_BOUND);
            candidates[i] = {rng.Chance(90) ? outside.mapId : 530u, outside.x + yards * std::cos(angle),
                             outside.y + yards * std::sin(angle), static_cast<float>(i)};
            if (rng.Chance(2))
                candidates[i].x = NOT_A_NUMBER;
        }
        std::uint32_t const share = rng.Below(101);
        std::vector<bool> refusedAt(candidates.size());
        for (std::size_t i = 0; i < refusedAt.size(); ++i)
            refusedAt[i] = rng.Below(100) < share;
        bool const outsideRefused = rng.Below(100) < share;
        auto const refused = [&](Meeting const& point)
        {
            if (point.z < 0.0f)
                return outsideRefused;
            return static_cast<bool>(refusedAt[static_cast<std::size_t>(point.z)]);
        };
        CheckGathering(outside, candidates, refused, where);
        Gathering const gathering = GatheringOf(outside, candidates, refused);
        found += gathering.found ? 1 : 0;
        moved += gathering.found && gathering.distance > 0.0f ? 1 : 0;

        // 5e: deadliness falls with level and with members; guards stay deadly for any party
        DangerRules::CellFacts facts;
        for (std::size_t r = 0; r < DangerRules::RANK_COUNT; ++r)
            if (rng.Chance(40))
            {
                facts.level[r] = static_cast<std::uint8_t>(rng.Below(84));
                facts.count[r] = static_cast<std::uint8_t>(1 + rng.Below(20));
            }
        facts.guards = rng.Chance(5);
        std::uint8_t const level = static_cast<std::uint8_t>(1 + rng.Below(80));
        std::uint8_t const members = static_cast<std::uint8_t>(1 + rng.Below(5));
        DangerRules::Condition const party{static_cast<std::uint8_t>(rng.Below(101)), rng.Chance(10), members};
        DangerRules::Condition const more{party.healthPct, party.sick, static_cast<std::uint8_t>(members + 1)};
        int const here = DangerOf(DangerRules::JudgeGround(facts, level, party));
        Check(DangerOf(DangerRules::JudgeGround(facts, level + 1, party)) <= here,
              "invariant 5e: deadliness falls with level" + where);
        Check(DangerOf(DangerRules::JudgeGround(facts, level, more)) <= here,
              "invariant 5e: deadliness falls with members" + where);
        Check(!facts.guards || here == DangerOf(DangerRules::Ground::Deadly),
              "invariant 5e: no party turns guard ground non-deadly" + where);
        DangerRules::Condition const lone{party.healthPct, party.sick};
        Check(DangerRules::JudgeGround(facts, level, lone) ==
                  DangerRules::JudgeGround(facts, level, DangerRules::Condition{party.healthPct, party.sick, 1}),
              "a condition without members judges a lone bot" + where);
    }
    Check(found > 5000 && moved > 2000 && found < 20000, "the search reached found, moved and missing places");
}
}  // namespace

int main(int argc, char** argv)
{
    std::uint64_t seed = SEED;
    if (argc < 3)
    {
        std::cout << "dungeon-catalog: usage <module root> <dbc folder> [seed]\n";
        return 2;
    }
    if (argc > 3)
        seed = std::strtoull(argv[3], nullptr, 0);

    Refusals();
    FoodRules();
    Raids();
    RaidRows(argv[1], argv[2]);
    Wish();
    AskFromRows(argv[1], argv[2]);
    GatheringTable();
    Search(seed);
    GatheringSearch(seed);

    std::cout << "dungeon-catalog: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
