/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BOTMOTION_H
#define _PLAYERBOT_BOTMOTION_H

#include <cstdint>
#include <string_view>

#include "BotMotionRules.h"
#include "NearMoveRules.h"

class Player;
class PlayerbotAI;
class Unit;

// The one door for a bot's movement (rules: BotMotionRules.h). It stands at every launch of the movement wrappers and
// records it. It decides nothing yet: the wrappers ask their own questions first, and nothing reads the record.
namespace BotMotion
{
// Made at the bot's first launch (PlayerbotAI::motion). Only the bot's map thread touches it; not saved
struct Store
{
    BotMotionRules::MoveRecord record;
    // The guid of the unit that got the order: the bot, or the vehicle that it steers. Each unit counts its own orders
    std::uint64_t mover = 0;
    // The last question for a near move
    NearMoveRules::Asked nearAsked;
};

// The bot's store, made when it has none
Store& StoreOf(PlayerbotAI& botAI);

// Records an order of an action right after its launch. `mover` is the unit that got the order. `wrapper` names the
// order when no action runs. An order that the engine did not take leaves no record
void NoteLaunch(PlayerbotAI* botAI, Unit const& mover, BotMotionRules::Order const& order, std::string_view wrapper);

// Writes how the last order stands into the record, at each update of the bot
void Update(Store& store, Player const& bot);
}  // namespace BotMotion

#endif
