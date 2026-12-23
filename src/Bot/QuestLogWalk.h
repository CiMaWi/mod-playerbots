/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTLOGWALK_H
#define _PLAYERBOT_QUESTLOGWALK_H

#include "Player.h"

// The whole quest log: its size is the player's own, more than the client's 25 slots for a bot

inline bool InLog(Player const* player, uint32 quest)
{
    return player->FindQuestSlot(quest) < player->GetQuestLogSize();
}

// fn(slot, quest) for each slot that holds a quest
template <typename Fn>
void ForEachLogQuest(Player const* player, Fn&& fn)
{
    for (uint16 slot = 0; slot < player->GetQuestLogSize(); ++slot)
        if (uint32 const quest = player->GetQuestSlotQuestId(slot))
            fn(slot, quest);
}

#endif
