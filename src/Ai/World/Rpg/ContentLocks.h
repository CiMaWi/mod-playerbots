/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CONTENTLOCKS_H
#define _PLAYERBOT_CONTENTLOCKS_H

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <unordered_set>
#include <utility>
#include <vector>

// The places a server's tier keeps closed (global progression, GP.1, GP.28), free of game types so the offline
// selftests run the server's own rules. Bots never consider a closed place: the travel graph leaves out every link into
// one, the planner its services and zones, the quest index its quest places, the gather node, fishing and drop sources
// and the hunters' tame targets their spawns (GP43). Another module (mod-global-progression)
// fills the process's set once, on the world thread in its OnBeforeWorldInitialized, before playerbots' own starts the
// travel graph and the indexes; from their first read on nobody writes it. Without that module the set stays empty and
// every place is open: the behaviour without tiers. A tier change is a restart, so there is no swap and no rebuild.
// The set also holds the profession spells the tier locks (GP41): no plan and no bot's creation chooses one, and the
// items of the open PvP gear steps (GP17): a class forms rated arena teams only while one of them is its own set.
namespace ContentLocks
{
// An item of an open PvP gear step: step = the tier that opens its list; classes = the classes that can use it
// (item_template.AllowableClass, bit class - 1)
struct PvpStepItem
{
    std::uint32_t item = 0;
    std::uint8_t step = 0;
    std::uint16_t classes = 0;
};

constexpr std::uint16_t ClassBit(std::uint8_t cls)
{
    return cls >= 1 && cls <= 16 ? static_cast<std::uint16_t>(1u << (cls - 1)) : 0;
}

// The classes with a set of their own among the items: an item that class alone can use. Items for all classes or for
// several (weapons, shared pieces) make no set
inline std::uint16_t PvpSetClasses(std::vector<PvpStepItem> const& items)
{
    std::uint16_t classes = 0;
    for (PvpStepItem const& item : items)
        if (item.classes && !(item.classes & (item.classes - 1)))
            classes |= item.classes;

    return classes;
}

// A closed box of a map, where no zone border runs (the land behind a gate the navmesh does not know): x in
// [minX, maxX), y in [minY, maxY)
struct Area
{
    std::uint32_t map = 0;
    float minX = 0.0f;
    float maxX = 0.0f;
    float minY = 0.0f;
    float maxY = 0.0f;
};

struct LockSet
{
    std::uint32_t tier = 0;                        // the server's tier; 0 = none (no module)
    std::unordered_set<std::uint32_t> maps;        // closed maps
    std::unordered_set<std::uint64_t> zones;       // closed zones of an open map, by ZoneKey
    std::unordered_set<std::uint32_t> zoneMaps;    // the maps that hold a closed zone
    std::unordered_set<std::uint32_t> transports;  // closed ships and zeppelins, by gameobject entry
    std::unordered_set<std::uint32_t> triggers;    // closed area triggers
    std::vector<Area> areas;                       // closed boxes of open zones
    std::unordered_set<std::uint32_t> spells;      // locked profession ranks, recipes and the spells that teach them
    std::vector<PvpStepItem> pvpItems;             // the open PvP gear steps' items; empty = no step rule (tier 12)
    std::uint16_t pvpSetClasses = 0;               // PvpSetClasses(pvpItems), kept by SetPvpItems

    static constexpr std::uint64_t ZoneKey(std::uint32_t map, std::uint32_t zone)
    {
        return (static_cast<std::uint64_t>(map) << 32) | zone;
    }

    void CloseZone(std::uint32_t map, std::uint32_t zone)
    {
        zones.insert(ZoneKey(map, zone));
        zoneMaps.insert(map);
    }

    // No closed place (the locked spells are no place)
    bool Empty() const
    {
        return maps.empty() && zones.empty() && transports.empty() && triggers.empty() && areas.empty();
    }

    // Only on a map with a closed zone does a place's zone need resolving
    bool HasClosedZones(std::uint32_t map) const { return zoneMaps.count(map) != 0; }

    // A zone of 0 (unknown, or the sea) is open unless its whole map is closed
    bool Open(std::uint32_t map, std::uint32_t zone) const
    {
        return !maps.count(map) && (!zone || !zones.count(ZoneKey(map, zone)));
    }

    bool TransportOpen(std::uint32_t entry) const { return !transports.count(entry); }
    bool TriggerOpen(std::uint32_t trigger) const { return !triggers.count(trigger); }
    bool SpellOpen(std::uint32_t spell) const { return !spells.count(spell); }

    void SetPvpItems(std::vector<PvpStepItem> items)
    {
        pvpItems = std::move(items);
        pvpSetClasses = PvpSetClasses(pvpItems);
    }

    // GP.22: a class plays rated arena only while an open PvP gear step has its set; without a step list every class
    bool ClassHasPvpSet(std::uint8_t cls) const { return pvpItems.empty() || (pvpSetClasses & ClassBit(cls)); }

    bool InClosedArea(std::uint32_t map, float x, float y) const
    {
        for (Area const& area : areas)
            if (area.map == map && x >= area.minX && x < area.maxX && y >= area.minY && y < area.maxY)
                return true;

        return false;
    }

    // The one rule of every place a bot may choose (graph node, service, quest place, gather node, fishing spot, drop
    // spawn, tame target): its map and zone are open and it stands in no closed area
    bool PlaceOpen(std::uint32_t map, std::uint32_t zone, float x, float y) const
    {
        return Open(map, zone) && !InClosedArea(map, x, y);
    }
};

// The one rule of a bot's rated arena team (GP17): the bot stands at the level cap (above it only on a lab whose tier
// was lowered) and its class has a set in an open PvP gear step
inline bool ArenaTeamAllowed(LockSet const& locks, std::uint8_t level, std::uint8_t cls, std::uint32_t cap)
{
    return level >= cap && locks.ClassHasPvpSet(cls);
}

template <class Record>
concept HasPosition = requires(Record const& record) {
    record.x;
    record.y;
};

// Leaves out the records (each with a mapId) in a closed place and returns how many went: a closed map or zone, and
// for a record with a position (x, y) a closed area. zoneOf answers a record's zone and is asked only on a map with a
// closed zone (0 = unknown, open). The others keep their order; a set without closed maps, zones or (for records with
// a position) areas changes nothing
template <class Record, class ZoneOf>
std::size_t LeaveOutClosed(std::vector<Record>& records, LockSet const& locks, ZoneOf const& zoneOf)
{
    if (locks.maps.empty() && locks.zones.empty() && (!HasPosition<Record> || locks.areas.empty()))
        return 0;
    auto const kept = std::remove_if(records.begin(), records.end(),
                                     [&locks, &zoneOf](Record const& record)
                                     {
                                         if constexpr (HasPosition<Record>)
                                             if (locks.InClosedArea(record.mapId, record.x, record.y))
                                                 return true;
                                         std::uint32_t const zone =
                                             locks.HasClosedZones(record.mapId) ? zoneOf(record) : 0;
                                         if constexpr (HasPosition<Record>)
                                             return !locks.PlaceOpen(record.mapId, zone, record.x, record.y);
                                         else
                                             return !locks.Open(record.mapId, zone);
                                     });
    std::size_t const left = static_cast<std::size_t>(records.end() - kept);
    records.erase(kept, records.end());
    return left;
}

namespace Detail
{
inline LockSet& Process()
{
    static LockSet set;
    return set;
}

inline std::atomic<bool>& Read()
{
    static std::atomic<bool> read{false};
    return read;
}
}  // namespace Detail

// World thread, before anything reads the set: replaces the process's set. False, changing nothing, once a reader
// came first (the filling module refuses to start then: its locks would not reach the bots' data)
inline bool Fill(LockSet set)
{
    if (Detail::Read().load(std::memory_order_acquire))
        return false;
    Detail::Process() = std::move(set);
    return true;
}

// Whether a reader took the set already
inline bool WasRead() { return Detail::Read().load(std::memory_order_acquire); }

// The process's set, read-only from the first call on. The readers start on the world thread after the fill; the
// threads they start see the set through their start
inline LockSet const& Current()
{
    Detail::Read().store(true, std::memory_order_release);
    return Detail::Process();
}

inline bool Open(std::uint32_t map, std::uint32_t zone) { return Current().Open(map, zone); }
}  // namespace ContentLocks

#endif
