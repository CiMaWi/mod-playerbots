/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_DUNGEONCATALOGRULES_H
#define _PLAYERBOT_DUNGEONCATALOGRULES_H

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "DungeonWishRules.h"

// The dungeon catalogue's rules (dungeons WD5b, plan section 3.3, WD.14, WD.19, WD.26). Pure and std only: the loader
// (DungeonCatalog.cpp) feeds the table row, the dungeon finder's facts and the entrance trigger's facts as plain data.
// tests/dungeon-catalog-selftest.cpp checks it.
//
// - A row names a Classic five-player dungeon (or wing) or a Classic raid by its finder id; a row the facts refuse is
//   left out. Party and raid rows are kept apart: nothing that reads the party rows ever sees a raid.
// - A raid row (PvE development WPE30) adds its tier and the seats by role; its size is the map's. A bot saved to
//   another copy than the leader's, or one the entrance refuses, is no candidate.
// - Offered (WD.14) only with measured run minutes, so an offered entry is never without minutes for a faction that
//   walks or has the finder.
// - The provisions place per faction (WD.26): the vendor of food payable in gold, open to every reputation, for the
//   band's lowest level, of the faction's side or neutral, nearest the outside position and within the bound.
// - The gathering place per faction (WD8a, WD.22): the candidate nearest the outside position, within its bound, whose
//   ground does not refuse a lone bot of the band's top level; the outside position itself is a candidate.
namespace DungeonCatalog
{
// WD.26's bound: straight yards from the entrance's outside position to the vendor
constexpr float PROVISIONS_BOUND = 600.0f;
// WD8a's bound: planar yards from the entrance's outside position to the gathering place
constexpr float GATHERING_BOUND = 200.0f;
// The party a gathering place is read for: a five-player dungeon's
constexpr std::uint8_t PARTY_MEMBERS = 5;

// The dungeon finder's ids of a Classic five-player dungeon (LFGDungeons.dbc)
constexpr std::uint32_t FINDER_TYPE_DUNGEON = 1;
constexpr std::uint32_t FINDER_DIFFICULTY_NORMAL = 0;
constexpr std::uint32_t FINDER_EXPANSION_CLASSIC = 0;
constexpr std::uint32_t FINDER_GROUP_CLASSIC = 1;
// A Classic raid's
constexpr std::uint32_t FINDER_TYPE_RAID = 2;
constexpr std::uint32_t FINDER_GROUP_CLASSIC_RAID = 6;

enum class Team : std::uint8_t
{
    Alliance,
    Horde
};
constexpr std::size_t TEAMS = 2;
constexpr std::array<std::string_view, TEAMS> TEAM_WORDS = {"a", "h"};

// How a faction reaches the dungeon (the travel case's verdict, WD6a)
enum class Reach : std::uint8_t
{
    Unknown,
    Walk,
    Finder
};
constexpr std::size_t REACHES = 3;
constexpr std::array<std::string_view, REACHES> REACH_WORDS = {"unknown", "walk", "finder"};

// One row of playerbots_dungeon_catalogue
struct Row
{
    std::uint32_t id = 0;  // LFGDungeons.dbc ID
    std::string wing;      // the driver's wing token, empty where it needs none
    std::uint32_t trigger = 0;
    float runMinutes = 0.0f;  // 0: unmeasured
    float wipeRate = 0.0f;    // wipes per run
    std::array<std::uint8_t, TEAMS> reach{};
    bool offered = false;
    // Raid rows only (0 in a party row): the progression tier, the seats by role as ranges (the rest deal damage), and
    // the trigger of the outer door the raid gathers at where the entrance lies inside another instance (0: none)
    std::uint8_t tier = 0;
    std::uint8_t tanksMin = 0;
    std::uint8_t tanksMax = 0;
    std::uint8_t healersMin = 0;
    std::uint8_t healersMax = 0;
    std::uint32_t door = 0;
};

// The finder's row for the id, as the loader reads it
struct FinderFacts
{
    bool found = false;
    std::string name;
    std::uint32_t mapId = 0;
    std::uint32_t minLevel = 0;
    std::uint32_t maxLevel = 0;
    std::uint32_t targetLevel = 0;  // the game's own level of the dungeon's creatures; 0: none (dungeons-2 WE7)
    std::uint32_t targetMin = 0;    // its target band; 0-0: none
    std::uint32_t targetMax = 0;
    std::uint32_t typeId = 0;
    std::uint32_t difficulty = 0;
    std::uint32_t expansion = 0;
    std::uint32_t groupId = 0;
    std::uint32_t size = 0;  // the map's most players (MapDifficulty.dbc); read for raids only
};

// The entrance trigger's outside position and where it leads: the teleport's map and arrival point
struct TriggerFacts
{
    bool found = false;  // both the trigger and its teleport exist
    std::uint32_t mapId = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    std::uint32_t targetMapId = 0;
    float targetX = 0.0f;
    float targetY = 0.0f;
    float targetZ = 0.0f;
};

enum class RowRefusal : std::uint8_t
{
    None,
    UnknownId,
    NotClassicParty,
    UnknownTrigger,
    TriggerElsewhere,
    BadReach,
    BadNumber,
    OfferedUnmeasured,
    NotClassicRaid,
    BadSeats
};
constexpr std::array<std::string_view, 10> ROW_REFUSAL_WORDS = {
    "",          "unknown_id", "not_classic_party",  "unknown_trigger",  "trigger_elsewhere",
    "bad_reach", "bad_number", "offered_unmeasured", "not_classic_raid", "bad_seats"};

inline bool IsClassicParty(FinderFacts const& finder)
{
    return finder.typeId == FINDER_TYPE_DUNGEON && finder.difficulty == FINDER_DIFFICULTY_NORMAL &&
           finder.expansion == FINDER_EXPANSION_CLASSIC && finder.groupId == FINDER_GROUP_CLASSIC;
}

// Dungeons-2 WE7 (WE.2): the level a dungeon is asked for and joined from, up to the finder's maximum: the target
// band's lowest level where the data has one, else the target level less 2, else the finder's minimum; never outside
// the finder's band (a target minimum above its maximum asks from the maximum, so the band is never empty). The
// finder's own band stays what the finder checks (CheckRow, the gathering place's top level, the food's level).
inline std::uint32_t AskFrom(FinderFacts const& finder)
{
    std::uint32_t from = finder.minLevel;
    if (finder.targetMin)
        from = finder.targetMin;
    else if (finder.targetLevel > 2)
        from = finder.targetLevel - 2;
    if (from < finder.minLevel)
        from = finder.minLevel;
    if (from > finder.maxLevel)
        from = finder.maxLevel;
    return from;
}

inline bool IsClassicRaid(FinderFacts const& finder)
{
    return finder.typeId == FINDER_TYPE_RAID && finder.difficulty == FINDER_DIFFICULTY_NORMAL &&
           finder.expansion == FINDER_EXPANSION_CLASSIC && finder.groupId == FINDER_GROUP_CLASSIC_RAID;
}

inline bool SoundBand(FinderFacts const& finder)
{
    return finder.minLevel && finder.minLevel <= finder.maxLevel && finder.maxLevel <= 255;
}

// What party and raid rows share: the entrance and the row's own figures
inline RowRefusal CheckFigures(Row const& row, FinderFacts const& finder, TriggerFacts const& trigger)
{
    if (!trigger.found)
        return RowRefusal::UnknownTrigger;
    if (trigger.targetMapId != finder.mapId || !std::isfinite(trigger.x) || !std::isfinite(trigger.y) ||
        !std::isfinite(trigger.z))
        return RowRefusal::TriggerElsewhere;
    for (std::uint8_t const reach : row.reach)
        if (reach >= REACHES)
            return RowRefusal::BadReach;
    if (!std::isfinite(row.runMinutes) || row.runMinutes < 0.0f || !std::isfinite(row.wipeRate) || row.wipeRate < 0.0f)
        return RowRefusal::BadNumber;
    if (row.offered && row.runMinutes <= 0.0f)
        return RowRefusal::OfferedUnmeasured;
    return RowRefusal::None;
}

inline RowRefusal CheckRow(Row const& row, FinderFacts const& finder, TriggerFacts const& trigger)
{
    if (!finder.found)
        return RowRefusal::UnknownId;
    if (!IsClassicParty(finder) || !SoundBand(finder))
        return RowRefusal::NotClassicParty;
    return CheckFigures(row, finder, trigger);
}

// A raid row; `door` is read only where the row names one
inline RowRefusal CheckRaidRow(Row const& row, FinderFacts const& finder, TriggerFacts const& trigger,
                               TriggerFacts const& door)
{
    if (!finder.found)
        return RowRefusal::UnknownId;
    if (!IsClassicRaid(finder) || !SoundBand(finder) || !finder.size || finder.size > 255)
        return RowRefusal::NotClassicRaid;
    RowRefusal const figures = CheckFigures(row, finder, trigger);
    if (figures != RowRefusal::None)
        return figures;
    if (row.door && !door.found)
        return RowRefusal::UnknownTrigger;
    if (!row.tier || !row.tanksMin || row.tanksMin > row.tanksMax || !row.healersMin ||
        row.healersMin > row.healersMax || std::uint32_t(row.tanksMax) + row.healersMax >= finder.size)
        return RowRefusal::BadSeats;
    return RowRefusal::None;
}

// The least number a raid of this size goes with: the size less a tenth
inline std::uint8_t LeastToGo(std::uint8_t size) { return static_cast<std::uint8_t>(size - size / 10); }

// Whether a vendor's food offer makes it a provisions place for the band: gold alone, no reputation, the lowest level
inline bool FoodOfferCounts(bool goldOnly, std::uint32_t requiredFaction, std::uint32_t requiredLevel,
                            std::uint32_t bandMinLevel)
{
    return goldOnly && !requiredFaction && requiredLevel <= bandMinLevel;
}

// Whether a vendor spawn may be the faction's provisions place: it sells such food and serves the faction
inline bool KeepsVendor(bool sellsFood, bool servesTeam) { return sellsFood && servesTeam; }

inline bool WithinBound(float distance)
{
    return std::isfinite(distance) && distance >= 0.0f && distance <= PROVISIONS_BOUND;
}

// A place on a map: a request's meeting place, a gathering place's candidate
struct Meeting
{
    std::uint32_t mapId = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// One faction's gathering place (WD8a): none when every candidate within the bound is refused
struct Gathering
{
    bool found = false;
    Meeting place;
    float distance = 0.0f;      // planar yards from the outside position
    std::uint32_t read = 0;     // the candidates within the bound on its map, the outside position among them
    std::uint32_t refused = 0;  // of those, the ones the predicate refused
};

// The gathering place among the outside position (distance 0, so a clear one stays the place) and the candidates:
// the nearest within the bound that `refused` (bool(Meeting const&)) does not refuse; a tie keeps the earlier
template <typename Refused>
Gathering GatheringOf(Meeting const& outside, std::vector<Meeting> const& candidates, Refused refused)
{
    Gathering gathering;
    auto const consider = [&](Meeting const& point)
    {
        float const distance = std::hypot(point.x - outside.x, point.y - outside.y);
        if (point.mapId != outside.mapId || !std::isfinite(distance) || distance > GATHERING_BOUND)
            return;
        ++gathering.read;
        if (refused(point))
        {
            ++gathering.refused;
            return;
        }
        if (gathering.found && distance >= gathering.distance)
            return;
        gathering.found = true;
        gathering.place = point;
        gathering.distance = distance;
    };
    consider(outside);
    for (Meeting const& candidate : candidates)
        consider(candidate);
    return gathering;
}

// One faction's provisions place: none when no vendor qualifies within the bound
struct Provisions
{
    bool found = false;
    std::uint32_t vendorEntry = 0;
    std::string vendorName;
    float distance = 0.0f;
    // The vendor's spawn: the meeting place of a request (dungeons WD5e, WD.26)
    std::uint32_t mapId = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// One dungeon (or wing) of the catalogue
struct Entry
{
    Row row;
    std::string name;
    std::uint32_t mapId = 0;
    std::uint8_t minLevel = 0;  // the finder's band: what the finder checks
    std::uint8_t maxLevel = 0;
    std::uint8_t askFrom = 0;    // the level asked and joined from, up to maxLevel (WE.2, AskFrom)
    std::uint8_t targetMin = 0;  // the game's target band, for the console line; 0: none
    std::uint8_t targetMax = 0;
    std::uint8_t size = 0;  // a raid's; 0 in a party entry
    std::uint32_t outsideMapId = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    // The entrance teleport's arrival point on mapId (dungeons WD6a: the end of a member's trip in)
    float insideX = 0.0f;
    float insideY = 0.0f;
    float insideZ = 0.0f;
    std::array<Provisions, TEAMS> provisions{};
    std::array<Gathering, TEAMS> gathering{};
    // Dungeons WD27 (WD.33): its quests (DungeonWish::InsideQuest of mapId), ascending ids, from the planner's quest
    // index once it is built
    std::vector<std::uint32_t> quests;

    Reach ReachOf(Team team) const
    {
        std::uint8_t const reach = row.reach[static_cast<std::size_t>(team)];
        return reach < REACHES ? static_cast<Reach>(reach) : Reach::Unknown;
    }
};

// An accepted row and its facts as the catalogue keeps them (CheckRow passed)
inline Entry EntryOf(Row const& row, FinderFacts const& finder, TriggerFacts const& trigger)
{
    Entry entry;
    entry.row = row;
    entry.name = finder.name;
    entry.mapId = finder.mapId;
    entry.minLevel = static_cast<std::uint8_t>(finder.minLevel);
    entry.maxLevel = static_cast<std::uint8_t>(finder.maxLevel);
    entry.askFrom = static_cast<std::uint8_t>(AskFrom(finder));
    entry.targetMin = static_cast<std::uint8_t>(finder.targetMin);
    entry.targetMax = static_cast<std::uint8_t>(finder.targetMax);
    entry.outsideMapId = trigger.mapId;
    entry.x = trigger.x;
    entry.y = trigger.y;
    entry.z = trigger.z;
    entry.insideX = trigger.targetX;
    entry.insideY = trigger.targetY;
    entry.insideZ = trigger.targetZ;
    return entry;
}

// An accepted raid row (CheckRaidRow passed): its outside position is the outer door's where the row names one
inline Entry RaidEntryOf(Row const& row, FinderFacts const& finder, TriggerFacts const& trigger,
                         TriggerFacts const& door)
{
    Entry entry = EntryOf(row, finder, trigger);
    entry.size = static_cast<std::uint8_t>(finder.size);
    if (row.door)
    {
        entry.outsideMapId = door.mapId;
        entry.x = door.x;
        entry.y = door.y;
        entry.z = door.z;
    }
    return entry;
}

// One member's facts of a raid, read on the world thread at the ask (DungeonCatalog::RaidFactsOf)
struct RaidFacts
{
    std::uint32_t copy = 0;  // the raid copy the member is saved to; 0: none
    bool mayEnter = false;   // meets the entry requirements
};

// Saved to another copy than the one the group goes to: the leader's save, or a new copy where the leader has none
inline bool LockedOut(std::uint32_t copy, std::uint32_t leaderCopy) { return copy && copy != leaderCopy; }

enum class RaidRefusal : std::uint8_t
{
    None,
    Tier,
    Band,
    Lockout,
    Entry
};
constexpr std::array<std::string_view, 5> RAID_REFUSAL_WORDS = {"", "tier", "band", "lockout", "entry"};

// Why a member is no candidate of a raid whose leader is saved to `leaderCopy` (0: not saved)
inline RaidRefusal CheckRaider(Entry const& raid, bool tierOpen, std::uint8_t level, RaidFacts const& member,
                               std::uint32_t leaderCopy)
{
    if (!tierOpen)
        return RaidRefusal::Tier;
    if (level < raid.askFrom || level > raid.maxLevel)
        return RaidRefusal::Band;
    if (LockedOut(member.copy, leaderCopy))
        return RaidRefusal::Lockout;
    if (!member.mayEnter)
        return RaidRefusal::Entry;
    return RaidRefusal::None;
}

// Whether some raid takes this level (PvE development WPE32): who comes to a guild's raid and buys for it. Which raid
// it will be is not known before the ask
inline bool IsRaidLevel(std::vector<Entry> const& raids, std::uint8_t level)
{
    return std::any_of(raids.begin(), raids.end(),
                       [level](Entry const& raid) { return level >= raid.askFrom && level <= raid.maxLevel; });
}

// A raid's seats as assembly asks for them (RaidWaves.h, PvE development WPE31)
inline AssemblyRules::RaidSeats RaidSeatsOf(Entry const& raid)
{
    AssemblyRules::RaidSeats seats;
    seats.size = raid.size;
    seats.least = LeastToGo(raid.size);
    seats.tanksMin = raid.row.tanksMin;
    seats.tanksMax = raid.row.tanksMax;
    seats.healersMin = raid.row.healersMin;
    seats.healersMax = raid.row.healersMax;
    seats.minLevel = raid.askFrom;
    seats.maxLevel = raid.maxLevel;
    return seats;
}

// The wish's facts of the dungeon for one faction; the caller supplies the tier and the walk (negative: none)
inline DungeonWish::Dungeon ToWish(Entry const& entry, Team team, bool tierOpen, float walkMinutes)
{
    DungeonWish::Dungeon dungeon;
    dungeon.map = entry.mapId;
    dungeon.minLevel = entry.askFrom;  // the level asked from, WE.2; the finder's minimum stays the entry's
    dungeon.maxLevel = entry.maxLevel;
    dungeon.tierOpen = tierOpen;
    dungeon.offered = entry.row.offered;
    dungeon.walkMinutes = walkMinutes;
    dungeon.finder = entry.ReachOf(team) == Reach::Finder;
    dungeon.runMinutes = entry.row.runMinutes;
    dungeon.wipeRate = entry.row.wipeRate;
    return dungeon;
}

inline Meeting OutsideOf(Entry const& entry) { return {entry.outsideMapId, entry.x, entry.y, entry.z}; }

// A request's meeting place (dungeons WD5e, WD.26, WD8a): the faction's provisions place, else its gathering place,
// else the entrance's outside point
inline Meeting MeetingOf(Entry const& entry, Team team)
{
    Provisions const& provisions = entry.provisions[static_cast<std::size_t>(team)];
    if (provisions.found)
        return {provisions.mapId, provisions.x, provisions.y, provisions.z};
    Gathering const& gathering = entry.gathering[static_cast<std::size_t>(team)];
    if (gathering.found)
        return gathering.place;
    return OutsideOf(entry);
}

// Dungeons WD6c (WD.15): a row the faction reaches by the finder meets in its capital nearest to the asker (`from`):
// the nearest by straight line on the asker's map, else the first capital on another map; the other rows, and a
// finder row without capitals, as above
inline Meeting MeetingOf(Entry const& entry, Team team, std::vector<Meeting> const& capitals, Meeting const& from)
{
    if (entry.ReachOf(team) != Reach::Finder || capitals.empty())
        return MeetingOf(entry, team);

    Meeting const* nearest = nullptr;
    float nearestSquare = 0.0f;
    for (Meeting const& capital : capitals)
    {
        if (capital.mapId != from.mapId)
            continue;
        float const dx = capital.x - from.x;
        float const dy = capital.y - from.y;
        float const square = dx * dx + dy * dy;
        if (!nearest || square < nearestSquare)
        {
            nearest = &capital;
            nearestSquare = square;
        }
    }
    return nearest ? *nearest : capitals.front();
}
}  // namespace DungeonCatalog

#endif
