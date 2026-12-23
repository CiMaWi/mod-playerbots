/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#ifndef _PLAYERBOT_FOCUSTARGETSTATE_H
#define _PLAYERBOT_FOCUSTARGETSTATE_H

#include "ArenaFocusTarget.h"
#include "Define.h"
#include "ObjectGuid.h"

// G4e: the focus target (ArenaFocusTarget.h), picked at the bot's checks (ArenaFocusTarget.cpp's FollowFocusTarget)
// while the FocusTarget tactic is active and its Dexterity reaches the threshold; none otherwise, so a reader compares
// guids. Owned by the bot's BotTactics (GetFocusTarget) and touched by the bot's own update on its map thread; tactics
// show reads it on the world thread while the map threads wait
struct FocusTargetState
{
    FocusTargetPick Pick;
    uint32 NextPickMs = 0;
    ObjectGuid SeenMoon;  // the inputs of the last pick: a change picks again at once
    ObjectGuid SeenOwn;
    ObjectGuid SeenCc;
    uint32 Kicks = 0;  // tactics show: kicks and CC on the focus, kicks on another enemy than the own target
    uint32 Ccs = 0;
    uint32 SwitchKicks = 0;

    bool Is(ObjectGuid guid) const { return Pick.Guid != 0 && guid.GetRawValue() == Pick.Guid; }
};

#endif
