/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_FISHGEARSTATE_H
#define PLAYERBOTS_FISHGEARSTATE_H

#include "Define.h"
#include "ObjectGuid.h"

// What a fishing trip's pole replaced (economy-2 ED9b). It outlives the trip's status, because the core can refuse the
// swap back at the trip's end (a stun, a disarm); the bot then tries again (NewRpgDoFishAction::RetryGear). A reset
// keeps it; not saved
namespace FishGear
{
struct Held
{
    ObjectGuid weapon;   // the main-hand item; empty: none
    ObjectGuid offhand;  // the off-hand item the two-handed pole sent to the bags; empty: none
    bool pending{false};
    uint32 triedMs{0};  // the last try to give them back
};
}  // namespace FishGear

#endif
