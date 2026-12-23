/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_OBJECTUSE_H
#define _PLAYERBOT_OBJECTUSE_H

#include <cstdint>

#include "ItemUseTypes.h"
#include "QuestExecRules.h"

class GameObject;
class Player;

// Planner-5 PY23: an object without loot used as a client uses it. By its lock (QuestExecRules.h OpeningOf): the plain
// CMSG_GAMEOBJ_USE, the lock's opening spell cast at it, or the key used on it. The core drops a plain use of a lock
// that wants another way without a word. The bot's map thread only; a container goes to the loot path instead
namespace ObjectUse
{
enum class State : std::uint8_t
{
    Locked,   // the bot cannot open it: nothing sent
    Refused,  // the cast or the key's use did not start
    Casting,  // the opening spell runs: its end comes by the spell hooks
    Pending,  // the key's timed use runs (ItemUse::Pending)
    Done      // used
};

struct Result
{
    State state{State::Locked};
    Planner::QuestExec::ObjectWay way{Planner::QuestExec::ObjectWay::Locked};
    std::uint32_t id{0};     // the opening spell's or the key's entry
    std::uint32_t cause{0};  // Refused: the cast's SpellCastResult or the ItemUse::Cause
};

// The way the bot can open it now; sends nothing
Planner::QuestExec::ObjectWay WayOf(Player* bot, GameObject const* go);
// One use. For a cast the bot stops, stands up, dismounts and leaves a form that refuses the spell; its AI then waits
// for the cast's end
Result Use(Player* bot, GameObject* go, ItemUse::Caller caller);
}  // namespace ObjectUse

#endif
