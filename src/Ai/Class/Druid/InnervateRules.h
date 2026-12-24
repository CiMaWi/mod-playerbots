/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_INNERVATERULES_H
#define _PLAYERBOT_INNERVATERULES_H

#include <vector>

// Class combat KE5a (KE.10): who gets the druid's Innervate, without the core (tests/innervate-rules-selftest.cpp)
namespace InnervateRules
{
struct Healer
{
    float manaPct;
    bool alive;
    bool inReach;
    bool hasAura;
};

constexpr int SELF = -1;
constexpr int NOBODY = -2;

// The living healer in reach with the least mana, below `line` % and lower than the druid's own, without an Innervate:
// its index. Else the druid itself (SELF) while it is below `selfLine` % without one, else NOBODY. The two lines differ
// in a feral form, which the druid leaves for itself only very low on mana (KE.13)
inline int Receiver(std::vector<Healer> const& healers, float ownPct, bool ownHasAura, float line, float selfLine)
{
    int pick = NOBODY;
    float least = line < ownPct ? line : ownPct;
    for (size_t i = 0; i < healers.size(); ++i)
    {
        Healer const& healer = healers[i];
        if (!healer.alive || !healer.inReach || healer.hasAura || healer.manaPct >= least)
            continue;
        least = healer.manaPct;
        pick = static_cast<int>(i);
    }
    if (pick != NOBODY)
        return pick;
    return !ownHasAura && ownPct < selfLine ? SELF : NOBODY;
}

// Before a drink the druid keeps its Innervate while a healer of the group is lower than itself and below `line` %
inline bool HealerLower(std::vector<Healer> const& healers, float ownPct, float line)
{
    for (Healer const& healer : healers)
        if (healer.alive && healer.inReach && healer.manaPct < ownPct && healer.manaPct < line)
            return true;
    return false;
}
}  // namespace InnervateRules

#endif
