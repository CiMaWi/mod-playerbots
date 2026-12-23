/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PICTURECOMMAND_H
#define PLAYERBOTS_PICTURECOMMAND_H

class ChatHandler;

// playerbots picture <bot> <enemy player>: what the bot knows about the enemy (EnemyPicture, class matchups VM4). It
// only reads, on the world thread, and shows nothing the bot was not shown. One line:
//   PICTURE <bot> of <enemy>: style <s> hurts <p|m|pm|-> locked <school mask> may <kinds> ready <kinds> spent <kinds>
//   back <kind>=<earliest>..<latest> ms, one for each kind seen used
namespace PictureCommand
{
bool HandleCommand(ChatHandler* handler, char const* args);
}

#endif
