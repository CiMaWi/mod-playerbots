/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AURANAMERULES_H
#define _PLAYERBOT_AURANAMERULES_H

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

// Which spells an aura's English name stands for (PlayerbotAI::HasAura and GetAura): the names are compared once, when
// a name is first asked, and every later look-up tests spell ids. Pure: the caller brings the spell store and the
// core's string functions, so tests/aura-name-selftest.cpp runs the server's own table
namespace AuraNameRules
{
// One spell of the store with an English name; the text lives as long as the store
struct Spell
{
    std::string_view name;
    std::uint32_t id = 0;
};

// The spell name's bytes against the asked name's wide characters, then `fitsTo` (the core's Utf8FitTo: the lowercased
// spell name contains the asked one). The length keeps "renew" off "Renewed Hope", and a name with characters
// beyond ASCII never matches
template <class FitsTo>
bool Matches(std::string_view spellName, std::wstring_view asked, FitsTo&& fitsTo)
{
    return !spellName.empty() && spellName.length() == asked.length() && fitsTo(spellName, asked);
}

struct Entry
{
    bool Holds(std::uint32_t spellId) const { return std::binary_search(ids.begin(), ids.end(), spellId); }

    std::string name;                // as asked
    bool readable = false;           // false: the name is no UTF-8, which is not the same as "no spell has it"
    std::vector<std::uint32_t> ids;  // ascending
    Entry const* next = nullptr;     // the next older entry of the same head
};

// Entries are only added and never changed or removed, so a reader needs no lock and its reference stays good; a new
// one is made under the lock and published by the release store of its head. The first entry also reads the store.
// Source: static std::vector<Spell> Spells(); static bool Lower(std::string_view, std::wstring&), false for a name
// that is no UTF-8; static bool Matches(std::string_view spellName, std::wstring_view asked)
template <class Source>
class Table
{
public:
    Table() = default;
    Table(Table const&) = delete;
    Table& operator=(Table const&) = delete;

    Entry const& Of(std::string_view name)
    {
        std::atomic<Entry const*>& head = heads[std::hash<std::string_view>{}(name) % heads.size()];
        if (Entry const* const entry = Find(head.load(std::memory_order_acquire), name))
            return *entry;

        std::lock_guard<std::mutex> const lock(makeLock);
        Entry const* const newest = head.load(std::memory_order_relaxed);
        if (Entry const* const entry = Find(newest, name))
            return *entry;

        std::unique_ptr<Entry> made = Make(name);
        made->next = newest;
        Entry const& entry = *made;
        entries.push_back(std::move(made));
        head.store(&entry, std::memory_order_release);
        return entry;
    }

private:
    static Entry const* Find(Entry const* entry, std::string_view name)
    {
        while (entry && entry->name != name)
            entry = entry->next;
        return entry;
    }

    std::unique_ptr<Entry> Make(std::string_view name)
    {
        std::unique_ptr<Entry> entry = std::make_unique<Entry>();
        entry->name = name;
        std::wstring asked;
        entry->readable = Source::Lower(name, asked);
        if (!entry->readable)
            return entry;

        if (spells.empty())
            spells = Source::Spells();
        for (Spell const& spell : spells)
            if (Source::Matches(spell.name, asked))
                entry->ids.push_back(spell.id);
        std::sort(entry->ids.begin(), entry->ids.end());
        return entry;
    }

    std::array<std::atomic<Entry const*>, 1024> heads{};
    std::mutex makeLock;  // guards the two below and every store to a head
    std::vector<Spell> spells;
    std::vector<std::unique_ptr<Entry const>> entries;
};
}  // namespace AuraNameRules

#endif
