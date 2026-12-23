/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_COMBOFINISHTRIGGER_H
#define PLAYERBOTS_COMBOFINISHTRIGGER_H

#include <initializer_list>
#include <vector>

#include "Trigger.h"

class PlayerbotAI;

// `target dies before next point`: the points held are spent once the target would die before the next point can be
// built (KC.201, KC.216; the rule in ComboFinishRules.h). Each class's creator passes its builders, the first known one
// counting (rogue: Mutilate, Hemorrhage, Sinister Strike; cat: Mangle (Cat), Claw), so the base names no class spell
class ComboFinishTrigger : public Trigger
{
public:
    ComboFinishTrigger(PlayerbotAI* botAI, std::initializer_list<char const*> builders)
        : Trigger(botAI, "target dies before next point"), builders(builders)
    {
    }

    bool IsActive() override;

private:
    std::vector<char const*> builders;
};

#endif
