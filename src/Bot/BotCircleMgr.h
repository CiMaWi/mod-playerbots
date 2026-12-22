/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BOTCIRCLEMGR_H
#define PLAYERBOTS_BOTCIRCLEMGR_H

#include <optional>
#include <vector>

#include "BotCircleRules.h"
#include "Define.h"

class ChatHandler;

// Which bots knew each other before they set out (living-conversation LC20d, BotCircleRules.h): one row per bot in
// playerbots_bot_circle, loaded with one query at startup and kept in a BotRowStore. The rows change on the world
// thread only, with asynchronous writes. A circle's id is never 0 and is above every id and every shared statement id
// in use, so its members' shared statements carry it (BotPastMgr.h).
class BotCircleMgr
{
public:
    struct Row
    {
        uint32 CircleId = 0;
        CircleRules::Kind Of = CircleRules::Kind::Friends;
    };

    static BotCircleMgr& Instance()
    {
        static BotCircleMgr instance;
        return instance;
    }

    // Startup, world thread, after BotPastMgr::Load, whose statements it reads; registers its forget
    void Load();
    // Any thread: the bot's circle; none when it is in none
    std::optional<Row> Find(uint32 guid) const;
    // Any thread: the circle's bots, by guid
    std::vector<uint32> Members(uint32 circleId) const;

    // World thread, the draw's input: a character's facts (none when it does not exist) and every circle
    std::optional<CircleRules::Bot> Facts(uint32 guid) const;
    std::vector<CircleRules::Circle> Circles() const;
    // World thread: stores the draw's answer for the newcomer. The id of its circle; 0 when nothing was stored
    uint32 Apply(uint32 newcomer, CircleRules::Answer const& answer);

    // World thread: ties the bots to a new circle, each out of its old one first. Its id; 0 when no id is left
    uint32 Tie(CircleRules::Kind kind, std::vector<uint32> const& guids);
    // World thread: takes the bot out of its circle, from memory and the table
    void Leave(uint32 guid);

    // .playerbots circle [<bot name|guid>] | set <kind> <bot> <bot> [<bot>] | clear <bot>
    static bool HandleCircleCommand(ChatHandler* handler, char const* args);

private:
    BotCircleMgr() = default;

    // Ends the circle when CircleRules::Ends says so: a bot left alone loses its row
    void EndIfAlone(uint32 circleId);
    // An id above every one in use or used since the start; 0 when none is left
    uint32 NewId();

    uint32 _lastId = 0;  // world thread
};

#endif
