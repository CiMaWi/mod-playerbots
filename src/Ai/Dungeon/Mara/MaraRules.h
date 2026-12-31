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
// The units whose pulse a bot keeps out of. Melee leave only those a ranged damage dealer attacks, so no
// fighter stands out of a fight nobody else fights; everyone else steps away from any.
template <typename Guid>
std::vector<Guid> SludgesToLeave(bool melee, std::vector<Guid> const& attackers, std::vector<Guid> const& rangedTargets)
{
    if (!melee)
        return attackers;

    std::vector<Guid> leave;
    for (Guid const& guid : attackers)
    {
        if (std::find(rangedTargets.begin(), rangedTargets.end(), guid) != rangedTargets.end())
            leave.push_back(guid);
    }

    return leave;
}
}  // namespace Maraudon

#endif
