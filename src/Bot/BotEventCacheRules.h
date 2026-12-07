/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BOTEVENTCACHERULES_H
#define _PLAYERBOT_BOTEVENTCACHERULES_H

#include <string>
#include <utility>

// The in-memory copy of a random bot's events (RandomPlayerbotMgr's event cache), as pure rules: the server and
// tests/bot-event-cache-selftest.cpp run the same code. A cache is loaded once it holds the bot's DB rows. A write to a
// cache that is not loaded yet stays pending and wins over the DB's row when the load merges, so a write never makes a
// partial cache look complete (GP47: a login mark written first hid a bot's lasting events from its login). An entry
// with no change time (IsEmpty) stands for an erase until the load. The caller holds the cache's lock.
namespace BotEventCacheRules
{
// A write; an empty event erases
template <class Cache, class Event>
void Write(Cache& cache, std::string const& name, Event const& e)
{
    if (e.IsEmpty() && cache.loaded)
    {
        cache.events.erase(name);
        return;
    }

    cache.events[name] = e;
}

// The load: the DB's rows under the writes made before it; a cache another load completed first keeps its events
template <class Cache, class Rows>
void MergeLoad(Cache& cache, Rows&& rows)
{
    if (cache.loaded)
        return;

    for (auto& row : rows)
        cache.events.emplace(row.first, std::move(row.second));

    for (auto it = cache.events.begin(); it != cache.events.end();)
    {
        if (it->second.IsEmpty())
            it = cache.events.erase(it);
        else
            ++it;
    }

    cache.loaded = true;
}
}  // namespace BotEventCacheRules

#endif
