/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ENCOUNTERBOOKRULES_H
#define PLAYERBOTS_ENCOUNTERBOOKRULES_H

#include <algorithm>
#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// The rules of the encounter book (living-world pve-development WPE21, EncounterBook.cpp): which clear counts, and
// which client encounter ids it opens. Game-free, so an offline selftest can feed it
namespace EncounterBookRules
{
// One encounter at every size and difficulty. The client has one DungeonEncounter id per difficulty; the rows of one
// encounter share the map and the credit (instance_encounters). The client's encounterIndex is no key: where the
// heroic mode adds an encounter, the same index names another one.
struct Key
{
    uint32_t Map = 0;
    uint32_t CreditType = 0;
    uint32_t CreditEntry = 0;

    auto operator<=>(Key const&) const = default;
};

struct Clear
{
    uint32_t Encounter = 0;  // the id as credited: that of the first clear's difficulty
    uint32_t Map = 0;
    uint32_t Time = 0;  // Unix seconds
};

// A player in the instance at the credit
struct Present
{
    bool Person = false;
    uint32_t Group = 0;  // 0: in no group
};

// The instance's party is the group with the most players inside. A person of it makes the credit a clear by a person;
// a person of another group or of none does not, except one who is alone inside.
inline bool ClearedByPerson(std::vector<Present> const& present)
{
    if (present.size() == 1)
        return present.front().Person;

    std::map<uint32_t, uint32_t> sizes;
    uint32_t largest = 0;
    for (Present const& player : present)
        if (player.Group)
            largest = std::max(largest, ++sizes[player.Group]);

    return std::any_of(present.begin(), present.end(), [&](Present const& player)
                       { return player.Person && player.Group && sizes.at(player.Group) == largest; });
}

enum class Knowledge : uint8_t
{
    Cleared,  // bots know the opened encounters
    All       // bots know every encounter
};

inline std::optional<Knowledge> KnowledgeOf(std::string_view word)
{
    if (word == "cleared")
        return Knowledge::Cleared;
    if (word == "all")
        return Knowledge::All;
    return std::nullopt;
}

using Instance = std::pair<uint32_t, uint32_t>;  // map and difficulty

// What bots know at one moment. A holder keeps its copy however often the book changes meanwhile
struct View
{
    bool All = false;                       // Playerbots.EncounterKnowledge = all
    std::unordered_set<uint32_t> Opened{};  // DungeonEncounter ids, those of every difficulty
    std::set<Instance> OpenedInstances{};   // those with every encounter of that difficulty opened

    bool Knows(uint32_t encounter) const { return All || Opened.contains(encounter); }
    bool KnowsInstance(Instance const& instance) const { return All || OpenedInstances.contains(instance); }
};

class Book
{
public:
    // The catalogue: every encounter id with its difficulty and its key
    void Add(uint32_t encounter, uint32_t difficulty, Key const& key)
    {
        _keys[encounter] = key;
        _encounters[key].push_back(encounter);
        _instances[{key.Map, difficulty}].push_back(key);
    }

    bool Exists(uint32_t encounter) const { return _keys.contains(encounter); }

    // The clear that opened the encounter, asked by the id of any difficulty
    std::optional<Clear> Find(uint32_t encounter) const
    {
        auto const key = _keys.find(encounter);
        if (key == _keys.end())
            return std::nullopt;

        auto const clear = _clears.find(key->second);
        return clear == _clears.end() ? std::nullopt : std::optional<Clear>(clear->second);
    }

    // The new clear; none when the id is unknown or its encounter is open already
    std::optional<Clear> Learn(uint32_t encounter, uint32_t time)
    {
        auto const key = _keys.find(encounter);
        if (key == _keys.end())
            return std::nullopt;

        auto const [clear, added] = _clears.try_emplace(key->second, Clear{encounter, key->second.Map, time});
        return added ? std::optional<Clear>(clear->second) : std::nullopt;
    }

    // The clear it took out
    std::optional<Clear> Forget(uint32_t encounter)
    {
        std::optional<Clear> const clear = Find(encounter);
        if (clear)
            _clears.erase(_keys.at(encounter));
        return clear;
    }

    std::vector<Clear> Clears() const
    {
        std::vector<Clear> clears;
        for (auto const& [key, clear] : _clears)
            clears.push_back(clear);
        return clears;
    }

    // Every id, of all difficulties, of the opened encounters
    std::unordered_set<uint32_t> Opened() const
    {
        std::unordered_set<uint32_t> opened;
        for (auto const& [key, clear] : _clears)
            opened.insert(_encounters.at(key).begin(), _encounters.at(key).end());
        return opened;
    }

    std::set<Instance> OpenedInstances() const
    {
        std::set<Instance> opened;
        for (auto const& [instance, keys] : _instances)
            if (std::all_of(keys.begin(), keys.end(), [&](Key const& key) { return _clears.contains(key); }))
                opened.insert(instance);
        return opened;
    }

private:
    std::unordered_map<uint32_t, Key> _keys;
    std::map<Key, std::vector<uint32_t>> _encounters;
    std::map<Instance, std::vector<Key>> _instances;
    std::map<Key, Clear> _clears;
};
}  // namespace EncounterBookRules

#endif
