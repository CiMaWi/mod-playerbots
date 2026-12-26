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
#include "MotionCompare.h"

class Player;
class PlayerbotAI;
class Unit;

// The one door for a bot's movement (rules: BotMotionRules.h). It stands at every launch of the movement wrappers, and
// at every launch and stop of the steering layer, and records them. It decides nothing yet: the wrappers and the layer
// ask their own questions first, and only the comparison (MotionCompare.h) reads the record.
namespace BotMotion
{
// Made at the bot's first launch (PlayerbotAI::motion). Only the bot's map thread touches it; not saved
struct Store
{
    BotMotionRules::MoveRecord record;
    // The guid of the unit that got the order: the bot, or the vehicle that it steers. Each unit counts its own orders
    std::uint64_t mover = 0;
    // Where the order was given: a place of another map is never reached here
    std::uint32_t mapId = 0;
    std::uint32_t instanceId = 0;
    MotionCompare::Store compare;
};

// Records an order of an action right after its launch. `mover` is the unit that got the order. `wrapper` names the
// order when no action runs. An order that the engine did not take leaves no record
void NoteLaunch(PlayerbotAI* botAI, Unit const& mover, BotMotionRules::Order const& order, std::string_view wrapper);

// Records a bare spline of the steering layer (or of a scenario's order) right after its launch
void NoteGlide(PlayerbotAI* botAI, Player const& bot, BotMotionRules::Order const& order);

// Records a stop of the bot; called before the stop, so the end it causes finds its owner
void NoteStop(PlayerbotAI* botAI, Player const& bot, BotMotionRules::Owner owner, std::uint8_t source);

// The engine as it stands for the recorded order
BotMotionRules::Look LookAt(Store const& store, Player const& bot);

// Writes how the last order stands into the record, at each update of the bot
void Update(Store& store, Player const& bot);
}  // namespace BotMotion

#endif
