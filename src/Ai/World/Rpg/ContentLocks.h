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
// one, the planner its services and zones, the quest index its quest places. Another module (mod-global-progression)
// fills the process's set once, on the world thread in its OnBeforeWorldInitialized, before playerbots' own starts the
// travel graph and the indexes; from their first read on nobody writes it. Without that module the set stays empty and
// every place is open: the behaviour without tiers. A tier change is a restart, so there is no swap and no rebuild.
namespace ContentLocks
{
struct LockSet
{
    std::uint32_t tier = 0;                        // the server's tier; 0 = none (no module)
    std::unordered_set<std::uint32_t> maps;        // closed maps
    std::unordered_set<std::uint64_t> zones;       // closed zones of an open map, by ZoneKey
    std::unordered_set<std::uint32_t> zoneMaps;    // the maps that hold a closed zone
    std::unordered_set<std::uint32_t> transports;  // closed ships and zeppelins, by gameobject entry
    std::unordered_set<std::uint32_t> triggers;    // closed area triggers

    static constexpr std::uint64_t ZoneKey(std::uint32_t map, std::uint32_t zone)
    {
        return (static_cast<std::uint64_t>(map) << 32) | zone;
    }

    void CloseZone(std::uint32_t map, std::uint32_t zone)
    {
        zones.insert(ZoneKey(map, zone));
        zoneMaps.insert(map);
    }

    bool Empty() const { return maps.empty() && zones.empty() && transports.empty() && triggers.empty(); }

    // Only on a map with a closed zone does a place's zone need resolving
    bool HasClosedZones(std::uint32_t map) const { return zoneMaps.count(map) != 0; }

    // A zone of 0 (unknown, or the sea) is open unless its whole map is closed
    bool Open(std::uint32_t map, std::uint32_t zone) const
    {
        return !maps.count(map) && (!zone || !zones.count(ZoneKey(map, zone)));
    }

    bool TransportOpen(std::uint32_t entry) const { return !transports.count(entry); }
    bool TriggerOpen(std::uint32_t trigger) const { return !triggers.count(trigger); }
};

// Leaves out the records (each with a mapId) in a closed place and returns how many went. zoneOf answers a record's
// zone and is asked only on a map with a closed zone (0 = unknown, open). The others keep their order; a set without
// closed maps or zones changes nothing
template <class Record, class ZoneOf>
std::size_t LeaveOutClosed(std::vector<Record>& records, LockSet const& locks, ZoneOf const& zoneOf)
{
    if (locks.maps.empty() && locks.zones.empty())
        return 0;
    auto const kept = std::remove_if(records.begin(), records.end(),
                                     [&locks, &zoneOf](Record const& record)
                                     {
                                         std::uint32_t const zone =
                                             locks.HasClosedZones(record.mapId) ? zoneOf(record) : 0;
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
