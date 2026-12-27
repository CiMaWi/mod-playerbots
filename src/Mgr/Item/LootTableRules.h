/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LOOTTABLERULES_H
#define _PLAYERBOT_LOOTTABLERULES_H

#include <cstdint>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <unordered_map>

// What a loot table can give, read and not rolled (mod-playerbots PR #3158, head 9711994978c8): an unlucky roll must
// not make a gameobject look like it holds only quest items. Engine-free (tests/loot-table-selftest.cpp)
namespace LootTableRules
{
// Some id is an existing item that is no quest item. classOf(id) is the item's class, empty for an unknown id
template <typename Ids, typename ClassOf>
bool HasOrdinaryItem(Ids const& ids, ClassOf classOf, std::uint32_t questClass)
{
    for (auto const id : ids)
    {
        std::optional<std::uint32_t> const itemClass = classOf(id);
        if (itemClass && *itemClass != questClass)
            return true;
    }
    return false;
}

// The answer depends on the loot table alone, so it is worked out once per loot id and kept (upstream collects the
// whole table at every refresh). Shared by the map threads. Kept for the server's life: a GM's .reload of the loot
// tables is not seen
class OrdinaryFlags
{
public:
    // compute() runs once per loot id
    template <typename Compute>
    bool Get(std::uint32_t lootId, Compute compute)
    {
        {
            std::shared_lock<std::shared_mutex> const guard(_lock);
            auto const found = _flags.find(lootId);
            if (found != _flags.end())
                return found->second;
        }
        std::unique_lock<std::shared_mutex> const guard(_lock);
        auto const found = _flags.find(lootId);
        if (found != _flags.end())
            return found->second;
        return _flags.emplace(lootId, compute()).first->second;
    }

private:
    std::shared_mutex _lock;
    std::unordered_map<std::uint32_t, bool> _flags;
};
}  // namespace LootTableRules

#endif
