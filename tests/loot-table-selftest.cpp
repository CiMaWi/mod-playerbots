/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Logic cost LH20 (LootTableRules.h): a loot table's flag is "some possible item is no quest item", worked out once
// per loot id. Following reference tables is the core's CollectItemIds (the core's LootMgrTest)

#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <string>

#include "LootTableRules.h"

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
        std::cout << "FAIL " << what << "\n";
    }
}

constexpr std::uint32_t QUEST = 12;

std::optional<std::uint32_t> ClassOf(std::uint32_t id)
{
    static std::map<std::uint32_t, std::uint32_t> const classes = {{1, QUEST}, {2, QUEST}, {3, 7}, {4, 0}};
    auto const found = classes.find(id);
    if (found == classes.end())
        return std::nullopt;
    return found->second;
}

bool Flag(std::set<std::uint32_t> const& ids) { return LootTableRules::HasOrdinaryItem(ids, ClassOf, QUEST); }
}  // namespace

int main()
{
    Check(!Flag({1, 2}), "quest items only");
    Check(Flag({1, 2, 3}), "one ordinary item among quest items");
    Check(Flag({4}), "class 0 is ordinary");
    Check(!Flag({}), "empty table");
    Check(!Flag({1, 99}), "an unknown id is no item");
    Check(Flag({99, 3}), "an unknown id hides nothing after it");

    LootTableRules::OrdinaryFlags flags;
    int computed = 0;
    auto const yes = [&computed]
    {
        ++computed;
        return true;
    };
    auto const no = [&computed]
    {
        ++computed;
        return false;
    };
    Check(flags.Get(10, yes), "first answer");
    Check(!flags.Get(11, no), "a second id has its own answer");
    Check(flags.Get(10, no), "the first id keeps its answer");
    Check(!flags.Get(11, yes), "the second id keeps its answer");
    Check(computed == 2, "worked out once per id");

    std::cout << "loot-table: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
