/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TOTEMRECALLRULES_H
#define PLAYERBOTS_TOTEMRECALLRULES_H

#include <array>

namespace shaman
{
// One of the four totem slots as Totemic Recall reads it (KC.69)
struct TotemStand
{
    bool standing = false;
    bool keeps = false;  // Mana Tide or Fire Elemental: worth more than the refund, never recalled
    float distance = 0.0f;
};

inline constexpr float TOTEM_USE_RANGE = 30.0f;  // yd: a totem farther off than this is of no use to the bot

// KC.69: out of a fight, recall only when a totem stands and every standing one is out of reach
constexpr bool RecallTotems(std::array<TotemStand, 4> const& totems)
{
    bool any = false;
    for (TotemStand const& totem : totems)
    {
        if (!totem.standing)
            continue;

        if (totem.keeps || totem.distance <= TOTEM_USE_RANGE)
            return false;

        any = true;
    }

    return any;
}
}  // namespace shaman

#endif
