/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_EQUIPPASSRULES_H
#define _PLAYERBOT_EQUIPPASSRULES_H

#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

// Which bag items the equip pass puts on (planner-4 PW19). Pure: no engine types, so a selftest calls it.
// A bag copy at durability 0 of a maximum above 0 is never a candidate: the usage value judges an entry by its most
// durable copy (`CurrentItem`), so with a whole copy worn it called a broken bag copy a replacement, the pass wore it,
// and the next pass swapped the whole copy back (w7 bot 639, Bard's Belt, a loop every 20 to 60 s).
namespace EquipPass
{
struct BagCopy
{
    uint64_t guid;
    uint32_t entry;
    int32_t suffix;  // the random property id, 0 for none
    uint32_t durability;
    uint32_t maxDurability;
    bool equippable;  // a template exists and its inventory type is not "non equip"
};

// An item with no durability (maximum 0) is never broken
constexpr bool IsBroken(uint32_t durability, uint32_t maxDurability) { return durability == 0 && maxDurability > 0; }

// usage(entry, suffix) -> true when the usage value says EQUIP, REPLACE or BAD_EQUIP; score(entry, suffix) -> float.
// Result: the guids to equip, lowest score first (two candidates for one slot: the best ends worn).
template <class UsageFn, class ScoreFn>
std::vector<uint64_t> Select(std::vector<BagCopy> const& copies, UsageFn usage, ScoreFn score)
{
    std::vector<std::pair<float, uint64_t>> candidates;
    std::unordered_set<std::string> judged;  // one copy per item and suffix
    for (BagCopy const& copy : copies)
    {
        if (!copy.equippable)
            continue;

        // Before the dedupe: a broken copy met first must not hide the whole copy of the same item
        if (IsBroken(copy.durability, copy.maxDurability))
            continue;

        std::string key = std::to_string(copy.entry);
        if (copy.suffix != 0)
            key += "," + std::to_string(copy.suffix);
        if (!judged.insert(key).second)
            continue;

        if (usage(copy.entry, copy.suffix))
            candidates.emplace_back(score(copy.entry, copy.suffix), copy.guid);
    }

    std::stable_sort(candidates.begin(), candidates.end(),
                     [](auto const& a, auto const& b) { return a.first < b.first; });
    std::vector<uint64_t> result;
    result.reserve(candidates.size());
    for (auto const& candidate : candidates)
        result.push_back(candidate.second);
    return result;
}
}  // namespace EquipPass

#endif
