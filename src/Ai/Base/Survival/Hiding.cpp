/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Hiding.h"

#include "BotEvents.h"
#include "PlayerbotAI.h"
#include "Steering.h"

namespace Survival
{
namespace
{
constexpr float WALK_YARDS = 24.0f;  // a walk of some 4 s; cover in an arena is often no nearer
}  // namespace

void Seek(PlayerbotAI* botAI, Hiding& hiding)
{
    Steering::HiddenWish const wish{.walk = WALK_YARDS, .healers = false};
    hiding.asks = false;
    if (hiding.found && Steering::HiddenHolds(botAI, hiding.place, wish) == FightCoverRules::Held::Holds)
        return;
    Position place;
    Steering::Asked const asked = Steering::HiddenPlace(botAI, place, wish);
    hiding.found = asked == Steering::Asked::Found;
    hiding.asks = asked == Steering::Asked::Pending;
    // The answer comes over several looks, and a question not asked on for a second is forgotten
    if (hiding.asks)
        botAI->LookAgainIn(BotEvents::ASKING_LOOK_MS);
    if (hiding.found)
        hiding.place = place;
}
}  // namespace Survival
