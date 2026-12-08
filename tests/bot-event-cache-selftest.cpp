/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the random bot event cache's rule (src/Bot/BotEventCacheRules.h): a write to a cache that was
// never loaded does not make it loaded, and the load merges the DB's rows under the writes made before it. Exit code
// 1 on a failed check.
#include <cstdint>
#include <iostream>
#include <string>
#include <unordered_map>

#include "BotEventCacheRules.h"

namespace
{
// The shape of RandomPlayerbotMgr.h's CachedEvent and BotEventCache
struct Event
{
    uint32_t value = 0;
    uint32_t lastChangeTime = 0;
    uint32_t validIn = 0;
    std::string data;

    bool IsEmpty() const { return !lastChangeTime; }
};

struct Cache
{
    bool loaded = false;
    std::unordered_map<std::string, Event> events;
};

using Rows = std::unordered_map<std::string, Event>;

int failed = 0;
int checks = 0;

void Check(bool ok, std::string const& what)
{
    ++checks;
    if (ok)
        return;
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

Event Set(uint32_t value, uint32_t time) { return Event{value, time, 0, ""}; }

uint32_t Value(Cache const& cache, std::string const& name)
{
    auto it = cache.events.find(name);
    return it == cache.events.end() ? 0 : it->second.value;
}

// What the DB holds for a bot stamped at the old cap (talent_cap 70) with a spec and a creation mark
Rows Db()
{
    return Rows{
        {"talent_cap", Set(70, 100)}, {"specNo", Set(3, 100)}, {"created", Set(1, 100)}, {"teleport", Set(1, 100)}};
}
}  // namespace

int main()
{
    using namespace BotEventCacheRules;

    // GP47: the login mark is written before the bot's cache was ever loaded
    {
        Cache cache;
        Write(cache, "add", Set(1, 200));
        Check(!cache.loaded, "a write to a cache never loaded leaves it not loaded (the load still runs)");
        MergeLoad(cache, Db());
        Check(cache.loaded, "the load completes the cache");
        Check(Value(cache, "talent_cap") == 70, "a lasting event the write did not touch comes from the DB");
        Check(Value(cache, "specNo") == 3 && Value(cache, "created") == 1, "every other DB row is read");
        Check(Value(cache, "add") == 1, "the pending write stays");
    }

    // A pending write wins over the DB's row (its commit may not have reached the DB when the load reads)
    {
        Cache cache;
        Write(cache, "talent_cap", Set(80, 200));
        MergeLoad(cache, Db());
        Check(Value(cache, "talent_cap") == 80, "a pending value wins over the DB's older row");
        Check(cache.events.at("talent_cap").lastChangeTime == 200, "the pending write's change time stays");
    }

    // A pending erase removes the DB's row and leaves no empty entry
    {
        Cache cache;
        Write(cache, "teleport", Event{});
        Write(cache, "add", Event{});
        Check(!cache.loaded, "an erase on a cache never loaded leaves it not loaded");
        MergeLoad(cache, Db());
        Check(!cache.events.count("teleport"), "a pending erase drops the DB's row");
        Check(!cache.events.count("add"), "an erase of an event the DB lacks leaves nothing");
        Check(cache.events.size() == 3, "the other three rows are read");
    }

    // A write after an erase, both before the load: the last one counts
    {
        Cache cache;
        Write(cache, "add", Event{});
        Write(cache, "add", Set(1, 300));
        MergeLoad(cache, Rows{});
        Check(Value(cache, "add") == 1, "the later write replaces the pending erase");
    }

    // A loaded cache: writes and erases apply directly; a second load changes nothing
    {
        Cache cache;
        MergeLoad(cache, Db());
        Write(cache, "talent_cap", Set(80, 300));
        Write(cache, "specNo", Event{});
        Check(Value(cache, "talent_cap") == 80, "a write to a loaded cache applies");
        Check(!cache.events.count("specNo"), "an erase from a loaded cache removes the entry");
        MergeLoad(cache, Db());
        Check(Value(cache, "talent_cap") == 80 && !cache.events.count("specNo"),
              "a load that finds the cache loaded (another load won) keeps its events");
    }

    // A bot without DB rows: the load still completes the cache
    {
        Cache cache;
        MergeLoad(cache, Rows{});
        Check(cache.loaded && cache.events.empty(), "an empty load completes an empty cache");
    }

    std::cout << "bot-event-cache selftest: " << (checks - failed) << "/" << checks << " checks passed\n";
    return failed ? 1 : 0;
}
