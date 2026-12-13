/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTGROUPBOARD_H
#define _PLAYERBOT_QUESTGROUPBOARD_H

#include <string>
#include <vector>

#include "Define.h"

class ChatHandler;
class Player;

// Questing groups (groups and guilds WS13a, plan section 3.9): bots that quest together as one group with the purpose
// Questing (GroupPurposeRules), with no leader that decides (WS.23). World thread: forming a group and the console.
class QuestGroupBoard
{
public:
    // A questing group's size: two to four members (WS.28)
    static constexpr uint32 MIN_MEMBERS = 2;
    static constexpr uint32 MAX_MEMBERS = 4;

    static QuestGroupBoard& Instance()
    {
        static QuestGroupBoard instance;
        return instance;
    }

    // World thread: makes one group of the bots (the first holds the game's leader flag, which decides nothing), loot
    // free for all (WS.27), and sets its purpose Questing, at Ready at once; every member writes `QuestGroup formed`
    // (id the group, amount the members). Empty on success, else why it was refused; nothing is left behind then
    std::string Form(std::vector<Player*> const& bots);

    // playerbots qgroup form <bot> <bot> [<bot> <bot>] | list
    static bool HandleFormCommand(ChatHandler* handler, char const* args);
    static bool HandleListCommand(ChatHandler* handler, char const* args);

private:
    QuestGroupBoard() = default;
};

#endif
