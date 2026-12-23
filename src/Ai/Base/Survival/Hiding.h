/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_HIDING_H
#define PLAYERBOTS_HIDING_H

#include "Position.h"

class PlayerbotAI;

// PvP survival (VR10, VR14): the place out of the enemies' sight that a drink or a shelter walks to
namespace Survival
{
struct Hiding
{
    Position place;      // of the last answer
    bool found = false;  // `place` is one and still serves
    bool asks = false;   // the question for one is under way
};

// One look: a known place is kept while it serves, else a new one is asked for (Steering::HiddenPlace, over several
// looks). An enemy healer's sight does not count: he does the bot no harm
void Seek(PlayerbotAI* botAI, Hiding& hiding);

// The bot is on its way out of the enemies' fire or stays there; for other movers (positioning)
bool Sheltering(PlayerbotAI* botAI);
}  // namespace Survival

#endif
