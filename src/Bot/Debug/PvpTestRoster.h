/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPTESTROSTER_H
#define _PLAYERBOT_PVPTESTROSTER_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <random>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "PvpTestText.h"

// One slot of a comp: a class and a spec as AiFactory::GetPlayerSpecName names it ("afflic", "shadow")
struct PvpTestCompSlot
{
    uint8_t ClassId = 0;
    std::string Spec;
};

// Who plays: the comp parser and the roster draws of the PvP harness. Game-free, so that the draws of a seed can be
// checked offline (tests/pvp-test-roster-selftest.cpp); the harness gives the bots that are busy or not usable
namespace PvpTestRoster
{
using PvpTestUtil::Split;
using PvpTestUtil::ToLower;

// The core's class ids
enum ClassIds : uint8_t
{
    Warrior = 1,
    Paladin = 2,
    Hunter = 3,
    Rogue = 4,
    Priest = 5,
    DeathKnight = 6,
    Shaman = 7,
    Mage = 8,
    Warlock = 9,
    Druid = 11
};

// The class as the records name it; empty when there is no such class
inline std::string ClassName(uint8_t classId)
{
    static std::array<char const*, Druid + 1> const names = {
        "", "warrior", "paladin", "hunter", "rogue", "priest", "deathknight", "shaman", "mage", "warlock", "", "druid"};
    return classId <= Druid ? names[classId] : "";
}

// G0a: the spec names AiFactory::GetPlayerSpecName gives by class and talent tab (the tab order of the enums in
// PlayerbotAI.h), with the long name a command may use as well. Keep in step with AiFactory.cpp; a copy so that this
// harness-only step does not touch AiFactory.h (included nearly everywhere).
struct SpecName
{
    uint8_t ClassId;
    uint8_t Tab;
    char const* Engine;
    char const* Alias;  // the long name; nullptr when the engine name is the long name already
};

inline std::array<SpecName, 30> const SpecNames = {{
    {Warrior, 0, "arms", nullptr},
    {Warrior, 1, "fury", nullptr},
    {Warrior, 2, "prot", "protection"},
    {Paladin, 0, "holy", nullptr},
    {Paladin, 1, "prot", "protection"},
    {Paladin, 2, "retrib", "retribution"},
    {Hunter, 0, "beast", "beastmastery"},
    {Hunter, 1, "marks", "marksmanship"},
    {Hunter, 2, "surv", "survival"},
    {Rogue, 0, "assas", "assassination"},
    {Rogue, 1, "combat", nullptr},
    {Rogue, 2, "subtle", "subtlety"},
    {Priest, 0, "disc", "discipline"},
    {Priest, 1, "holy", nullptr},
    {Priest, 2, "shadow", nullptr},
    {DeathKnight, 0, "blooddps", "blood"},
    {DeathKnight, 1, "frostdps", "frost"},
    {DeathKnight, 2, "unholydps", "unholy"},
    {Shaman, 0, "elem", "elemental"},
    {Shaman, 1, "enhance", "enhancement"},
    {Shaman, 2, "resto", "restoration"},
    {Mage, 0, "arcane", nullptr},
    {Mage, 1, "fire", nullptr},
    {Mage, 2, "frost", nullptr},
    {Warlock, 0, "afflic", "affliction"},
    {Warlock, 1, "demo", "demonology"},
    {Warlock, 2, "destro", "destruction"},
    {Druid, 0, "balance", nullptr},
    {Druid, 1, "feraldps", "feral"},
    {Druid, 2, "resto", "restoration"},
}};

constexpr uint8_t TalentTabCount = 3;
constexpr uint8_t FirstClassId = Warrior;
constexpr uint8_t LastClassId = Druid;

inline SpecName const* FindSpecByTab(uint8_t classId, uint8_t tab)
{
    auto const itr = std::find_if(SpecNames.begin(), SpecNames.end(), [classId, tab](SpecName const& spec)
                                  { return spec.ClassId == classId && spec.Tab == tab; });
    return itr == SpecNames.end() ? nullptr : &*itr;
}

// The engine name or the long name, lower case
inline SpecName const* FindSpecByName(uint8_t classId, std::string const& name)
{
    auto const itr = std::find_if(
        SpecNames.begin(), SpecNames.end(), [classId, &name](SpecName const& spec)
        { return spec.ClassId == classId && (name == spec.Engine || (spec.Alias && name == spec.Alias)); });
    return itr == SpecNames.end() ? nullptr : &*itr;
}

// The class named as the records name it (warlock, deathknight), lower case; 0 when unknown
inline uint8_t ParseClassName(std::string const& name)
{
    if (name == "dk" || name == "death_knight" || name == "death-knight")
        return DeathKnight;

    for (uint8_t classId = FirstClassId; classId <= LastClassId; ++classId)
    {
        if (name == ClassName(classId))
            return classId;
    }

    return 0;
}

inline std::string SlotText(PvpTestCompSlot const& slot) { return ClassName(slot.ClassId) + "/" + slot.Spec; }

// A slot "class/any" takes the class in any spec (low levels, where a pool has few bots of a spec)
constexpr char const* AnySpec = "any";

// "warlock/afflic+priest/shadow;mage/fire+mage/frost": comps of arenaType slots each
inline bool ParseComps(std::string const& list, uint8_t arenaType, std::vector<std::vector<PvpTestCompSlot>>& comps,
                       std::string& error)
{
    for (std::string const& compText : Split(list, ';'))
    {
        std::vector<PvpTestCompSlot> comp;
        for (std::string const& slotText : Split(compText, '+'))
        {
            std::vector<std::string> const parts = Split(slotText, '/');
            uint8_t const classId = parts.size() == 2 ? ParseClassName(ToLower(parts[0])) : 0;
            std::string const specName = classId ? ToLower(parts[1]) : std::string();
            SpecName const* spec = classId ? FindSpecByName(classId, specName) : nullptr;
            if (!spec && specName != AnySpec)
            {
                error = "Bad comp slot '" + slotText + "' (class/spec, e.g. warlock/afflic)";
                return false;
            }

            comp.push_back({classId, spec ? spec->Engine : AnySpec});
        }

        if (comp.size() != arenaType)
        {
            std::string const size = std::to_string(static_cast<uint32_t>(arenaType));
            error = "Comp '" + compText + "' has " + std::to_string(comp.size()) + " slots, a " + size + "v" + size +
                    " match needs " + size;
            return false;
        }

        comps.push_back(std::move(comp));
    }

    if (comps.empty())
    {
        error = "A comps pool lists at least one comp";
        return false;
    }

    return true;
}

// Fisher-Yates with the seeded generator, so a seed draws the same order on every platform
template <typename T>
void Shuffle(std::vector<T>& items, uint32_t seed)
{
    std::mt19937 generator(seed);
    for (size_t index = items.size(); index > 1; --index)
        std::swap(items[index - 1], items[generator() % index]);
}

// Whether two sides share a bot
template <typename Id>
bool SidesOverlap(std::vector<Id> const& first, std::vector<Id> const& second)
{
    return std::any_of(first.begin(), first.end(),
                       [&second](Id const& id) { return std::find(second.begin(), second.end(), id) != second.end(); });
}

// The comps draw: per slot side A takes a free bot of the class and spec (seeded; a candidate without a spec, and any
// spec for "class/any", go by class), side B the free one nearest to it: the same spec, then the nearest level, then
// the nearest item level; no bot twice. picks gets side A's and side B's bot of each filled slot. Returns the text of
// the slots with fewer than two free bots, empty when the roster is full.
template <typename Candidate, typename Id, typename Usable>
std::string DrawComp(std::vector<PvpTestCompSlot> const& comp, std::vector<Candidate> const& candidates,
                     std::set<Id> const& inUse, uint32_t seed, Usable usable,
                     std::vector<std::pair<Candidate const*, Candidate const*>>& picks)
{
    std::set<Id> taken(inUse);
    std::string shortage;
    for (size_t slot = 0; slot < comp.size(); ++slot)
    {
        PvpTestCompSlot const& wanted = comp[slot];
        std::vector<Candidate const*> free;
        uint32_t inPool = 0;
        for (Candidate const& candidate : candidates)
        {
            bool const specFits = wanted.Spec == AnySpec || candidate.Spec.empty() || candidate.Spec == wanted.Spec;
            if (candidate.ClassId != wanted.ClassId || !specFits)
                continue;

            ++inPool;
            if (taken.count(candidate.Guid))
                continue;

            if (!usable(candidate.Guid))
                continue;

            free.push_back(&candidate);
        }

        if (free.size() < 2)
        {
            shortage += (shortage.empty() ? "" : ", ") + SlotText(wanted) + " free " + std::to_string(free.size()) +
                        "/2 (" + std::to_string(inPool) + " in the pool)";
            continue;
        }

        std::mt19937 generator(seed + static_cast<uint32_t>(slot));
        Candidate const* first = free[generator() % free.size()];
        auto const distance = [first](Candidate const* other)
        {
            return std::make_tuple(
                other->Spec != first->Spec, std::abs(int(first->Level) - int(other->Level)),
                std::abs(static_cast<long long>(first->ItemLevel) - static_cast<long long>(other->ItemLevel)));
        };
        Candidate const* second = nullptr;
        for (Candidate const* candidate : free)
        {
            if (candidate != first && (!second || distance(candidate) < distance(second)))
                second = candidate;
        }

        taken.insert(first->Guid);
        taken.insert(second->Guid);
        picks.emplace_back(first, second);
    }

    return shortage;
}

// The teams draw: the first two free teams without a shared member, in a seeded order; false when there are none
template <typename Team, typename Id>
bool DrawTeams(std::vector<Team> const& teams, std::set<Id> const& inUse, uint32_t seed, size_t& sideA, size_t& sideB)
{
    std::vector<size_t> order;
    for (size_t index = 0; index < teams.size(); ++index)
    {
        Team const& team = teams[index];
        if (std::none_of(team.Members.begin(), team.Members.end(),
                         [&inUse](Id const& id) { return inUse.count(id) > 0; }))
            order.push_back(index);
    }

    Shuffle(order, seed);
    for (size_t first = 0; first < order.size(); ++first)
    {
        for (size_t second = first + 1; second < order.size(); ++second)
        {
            if (SidesOverlap(teams[order[first]].Members, teams[order[second]].Members))
                continue;

            sideA = order[first];
            sideB = order[second];
            return true;
        }
    }

    return false;
}

// The bots draw: perSide bots for side A, then perSide for side B, seeded from the free ones; empty when short
template <typename Id, typename Usable>
std::vector<Id> DrawBots(std::vector<Id> const& candidates, std::set<Id> const& inUse, size_t perSide, uint32_t seed,
                         Usable usable)
{
    std::vector<Id> available;
    for (Id const& id : candidates)
    {
        if (inUse.count(id))
            continue;

        if (!usable(id))
            continue;

        available.push_back(id);
    }

    if (available.size() < perSide * 2)
        return {};

    Shuffle(available, seed);
    available.resize(perSide * 2);
    return available;
}
}  // namespace PvpTestRoster

#endif
