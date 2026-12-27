/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GIVERSHUTRULES_H
#define _PLAYERBOT_GIVERSHUTRULES_H

#include <cstdint>

namespace StatusEnd
{
// The walk to a giver gave up at a creature (awareness-6 AY5). The giver is skipped as one that cannot be walked to;
// the ender the order was given for ends the order `danger` with it: its place is shut, no ender is missing. Not under
// a trip, which goes on
enum class GiverShut : std::uint8_t
{
    No,
    Skip,
    EndsOrder
};

constexpr GiverShut GiverShutOf(bool gaveUp, bool ordersEnder, bool tripHeld)
{
    if (!gaveUp)
        return GiverShut::No;
    return ordersEnder && !tripHeld ? GiverShut::EndsOrder : GiverShut::Skip;
}
}  // namespace StatusEnd

#endif
