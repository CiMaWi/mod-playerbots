/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WALKSTATE_H
#define _PLAYERBOT_WALKSTATE_H

#include <string>

class BotTravel;
class LastMovement;
class Player;

// The walkstate query's line (`playerbots inspect <bot> walkstate [x,y,z[,map]]`; pathing PA17d, moved out of
// PlayerbotAI.cpp in PA129): its fields are listed at the definition. World thread
std::string WalkStateText(Player* bot, BotTravel const& travel, LastMovement const& last, std::string const& action,
                          std::string const& args);

#endif
