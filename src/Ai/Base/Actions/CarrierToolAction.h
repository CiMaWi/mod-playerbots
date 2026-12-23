/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CARRIERTOOLACTION_H
#define PLAYERBOTS_CARRIERTOOLACTION_H

#include "Action.h"

// Who carries the enemy's flag in Warsong uses on the run what makes it faster or harder to kill. Only what takes no
// cast time and does not drop the flag; its way goes on under it.
class CarrierToolAction : public Action
{
public:
    CarrierToolAction(PlayerbotAI* botAI) : Action(botAI, "carrier tool") {}

    bool isUseful() override;
    bool Execute(Event event) override;

private:
    char const* FindTool(bool isFar);

    char const* _tool = nullptr;  // what isUseful found
};

#endif
