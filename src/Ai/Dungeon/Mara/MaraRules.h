/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_MARARULES_H
#define PLAYERBOTS_MARARULES_H

#include <algorithm>
#include <vector>

namespace Maraudon
{
// The units whose pulse a bot keeps out of; `rangedTargets`: the units with a pulse that the ranged damage dealers
// attack. Melee leave the whole pack as long as one of it is shot: the pulses of a pack overlap, so beside one unit
// melee stand in its neighbours' too. With none shot they go in, so no fighter stands out of a fight nobody else
// fights. Everyone else steps away from any.
template <typename Guid>
std::vector<Guid> SludgesToLeave(bool melee, std::vector<Guid> const& attackers, std::vector<Guid> const& rangedTargets)
{
    bool const shot = std::any_of(rangedTargets.begin(), rangedTargets.end(), [&](Guid const& guid)
                                  { return std::find(attackers.begin(), attackers.end(), guid) != attackers.end(); });
    return !melee || shot ? attackers : std::vector<Guid>{};
}
}  // namespace Maraudon

#endif
