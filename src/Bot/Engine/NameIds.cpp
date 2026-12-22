/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NameIds.h"

#include <mutex>
#include <unordered_map>

namespace
{
std::mutex& TableMutex()
{
    static std::mutex mutex;
    return mutex;
}

std::unordered_map<std::string, std::uint32_t>& Table()
{
    static std::unordered_map<std::string, std::uint32_t> table;
    return table;
}
}  // namespace

std::uint32_t NameIds::Of(std::string const& name)
{
    thread_local std::unordered_map<std::string, std::uint32_t> seen;
    auto const known = seen.find(name);
    if (known != seen.end())
        return known->second;

    std::uint32_t id = 0;
    {
        std::lock_guard<std::mutex> const lock(TableMutex());
        std::unordered_map<std::string, std::uint32_t>& table = Table();
        auto const found = table.find(name);
        if (found != table.end())
            id = found->second;
        else
        {
            id = static_cast<std::uint32_t>(table.size()) + 1;
            table.emplace(name, id);
        }
    }

    seen.emplace(name, id);
    return id;
}
