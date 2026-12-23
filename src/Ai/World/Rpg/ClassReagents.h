/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CLASSREAGENTS_H
#define _PLAYERBOT_CLASSREAGENTS_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

// Which reagents a bot's class spells use and which of them it buys (economy EC64a, D2). Per rank chain only the
// highest rank the bot can cast counts: the core leaves lower ranks of mana spells active, but nobody casts them.
// Pure: ItemUsageValue.cpp reads the spell map and the SpellInfo fields.
namespace ClassReagents
{
constexpr std::uint32_t RAISE_DEAD = 46584;
constexpr std::uint32_t RAISE_DEAD_COST = 48289;  // spell_dk_raise_dead casts it when no corpse is near
constexpr std::uint32_t CORPSE_DUST = 37201;

struct Cast
{
    std::uint32_t first;  // the first spell of the chain
    bool spare;           // a way of travel: the bot manages without the reagent
};

// The class spells a bot casts, so whose reagents it buys. A class module that starts to cast one adds its row. Not
// here, since no bot casts them: Portals (a bot opens none for others), Divine Intervention, Ritual of Doom, Slow Fall
// and Levitate.
constexpr std::array<Cast, 28> CASTS = {{
    // Rebirth
    {20484, false},
    // Gift of the Wild
    {21849, false},
    // Arcane Brilliance
    {23028, false},
    // Ritual of Refreshment
    {43987, false},
    // Prayers of Fortitude, Spirit, Shadow Protection
    {21562, false},
    {27681, false},
    {27683, false},
    // Greater Blessings
    {25782, false},
    {25894, false},
    {25898, false},
    {25899, false},
    // Reincarnation
    {20608, false},
    // Water Breathing, Water Walking
    {131, false},
    {546, false},
    // Raise Dead
    {RAISE_DEAD, false},
    // city teleports
    {3561, true},
    {3562, true},
    {3563, true},
    {3565, true},
    {3566, true},
    {3567, true},
    {32271, true},
    {32272, true},
    {33690, true},
    {35715, true},
    {49358, true},
    {49359, true},
    {53140, true},
}};

// The spell whose reagents a cast of spellId pays
constexpr std::uint32_t PaidBy(std::uint32_t spellId) { return spellId == RAISE_DEAD ? RAISE_DEAD_COST : spellId; }

struct Cost
{
    std::uint32_t item{0};  // 0: none
    std::uint32_t units{0};
};

// A class spell of the bot's spell map
struct Spell
{
    std::uint32_t spellId{0};
    std::uint32_t first{0};  // the first spell of its chain, itself without one
    std::uint8_t rank{0};
    bool usable{false};           // SpellIdRules::Usable
    bool free{false};             // the server charges it no reagents (Player::CanNoReagentCast)
    std::array<Cost, 8> costs{};  // of PaidBy(spellId)
};

struct Purchase
{
    std::uint32_t item{0};
    std::uint32_t units{0};  // what the dearest cast takes
    bool spare{false};       // only spare spells take it
};

// Both sorted by item
struct Lists
{
    std::vector<std::uint32_t> kept;  // every reagent of the spells that count
    std::vector<Purchase> bought;     // those of the spells a bot casts
};

inline Lists Read(std::vector<Spell> spells)
{
    // Of each chain only the highest usable rank is cast, free or not
    spells.erase(std::remove_if(spells.begin(), spells.end(), [](Spell const& spell) { return !spell.usable; }),
                 spells.end());
    std::sort(spells.begin(), spells.end(),
              [](Spell const& a, Spell const& b) { return a.first != b.first ? a.first < b.first : a.rank > b.rank; });
    spells.erase(
        std::unique(spells.begin(), spells.end(), [](Spell const& a, Spell const& b) { return a.first == b.first; }),
        spells.end());

    Lists lists;
    for (Spell const& spell : spells)
    {
        if (spell.free)
            continue;

        auto const cast = std::find_if(CASTS.begin(), CASTS.end(),
                                       [&spell](Cast const& entry) { return entry.first == spell.first; });
        for (Cost const& cost : spell.costs)
        {
            if (!cost.item || !cost.units)
                continue;

            lists.kept.push_back(cost.item);
            if (cast != CASTS.end())
                lists.bought.push_back({cost.item, cost.units, cast->spare});
        }
    }

    std::sort(lists.kept.begin(), lists.kept.end());
    lists.kept.erase(std::unique(lists.kept.begin(), lists.kept.end()), lists.kept.end());

    std::sort(lists.bought.begin(), lists.bought.end(),
              [](Purchase const& a, Purchase const& b) { return a.item < b.item; });
    std::vector<Purchase> merged;
    for (Purchase const& purchase : lists.bought)
    {
        if (merged.empty() || merged.back().item != purchase.item)
        {
            merged.push_back(purchase);
            continue;
        }
        merged.back().units = std::max(merged.back().units, purchase.units);
        merged.back().spare = merged.back().spare && purchase.spare;
    }
    lists.bought = std::move(merged);
    return lists;
}
}  // namespace ClassReagents

#endif
