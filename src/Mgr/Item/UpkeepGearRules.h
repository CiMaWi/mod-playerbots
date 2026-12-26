/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_UPKEEPGEARRULES_H
#define _PLAYERBOT_UPKEEPGEARRULES_H

#include <array>
#include <cstddef>
#include <cstdint>

// Which of a bot's gear its enchants and gems are for (PvP arena ladder VL22): what it wears, then the PvP set that
// lies in the loadout store. The two readers (EnchantPieces::Read, GemReader::WornOf) list one body at a time in this
// order. Pure and std only: tests/upkeep-gear-selftest.cpp runs this code; UpkeepGear.h reads the bot
namespace UpkeepGear
{
enum class Body : std::uint8_t
{
    Worn,
    PvpSet,  // the store's set 1, while the bot wears its PvE gear
};

// The bodies to list, in order
struct Bodies
{
    std::array<Body, 2> list{Body::Worn, Body::PvpSet};
    std::size_t count = 1;
    Body const* begin() const { return list.data(); }
    Body const* end() const { return list.data() + count; }
};

// The worn pieces always, and before the stored set. A worn PvP set is the worn body: no second one then
constexpr Bodies InOrder(bool setStored, bool setWorn)
{
    Bodies bodies;
    bodies.count = setStored && !setWorn ? 2 : 1;
    return bodies;
}

// The weights a body's pieces are scored with: a PvP set's own, stored or worn
constexpr bool PvpWeights(Body body, bool setWorn) { return body == Body::PvpSet || setWorn; }

// The piece of a slot in the body, by whichever pointer the caller holds. Listed: the pieces to enchant and gem.
// Beside: what the bot has on in that slot when it wears the body, which a gem's condition and limits count: a slot
// the set has no piece for keeps the worn one
template <typename Item>
Item* Listed(Body body, Item* worn, Item* stored)
{
    return body == Body::Worn ? worn : stored;
}

template <typename Item>
Item* Beside(Body body, Item* worn, Item* stored)
{
    return body == Body::PvpSet && stored ? stored : worn;
}
}  // namespace UpkeepGear

#endif
