/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LOADOUTUPKEEP_H
#define _PLAYERBOT_LOADOUTUPKEEP_H

#include <array>

#include "Define.h"
#include "ObjectGuid.h"

class Player;

// A held scroll or held gems onto a piece of the PvP set in the loadout store (VL22). No cast or packet reaches a
// stored item, so the world thread does what the core's enchant and socket handlers do: it asks their conditions
// again, changes the item, takes the scroll or the gems from the bags and saves the item through the store. One
// ItemUse row each, as a use on a worn piece. Any map thread queues
namespace Loadout
{
struct SetUpgrade
{
    uint8 key = 0;                   // the piece's slot key in the set
    uint32 pieceGuid = 0;            // the item seen there when the use was picked
    ObjectGuid scroll;               // an enchanting item, or
    std::array<ObjectGuid, 3> gems;  // a gem per socket, empty: the socket stays as it is
};
void QueueSetUpgrade(Player* bot, SetUpgrade const& upgrade);
}  // namespace Loadout

#endif
