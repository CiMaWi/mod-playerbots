/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_RECIPETERMS_H
#define _PLAYERBOT_RECIPETERMS_H

#include <algorithm>
#include <cstdint>
#include <vector>

// What this bot can buy (profession coverage WPC41, WPC.41): the one rule the skill path, the shop and the auction buy
// list read. A recipe item's standing belongs to the item, whoever sells it: the core refuses its purchase at a vendor
// and its use. Engine-free
namespace Recipes
{
// A bot's rank (the core's ReputationRank) with a faction a recipe item names
struct Standing
{
    std::uint32_t faction{0};
    std::int32_t rank{0};
};

constexpr std::int32_t NO_STANDING = -1;  // below every rank: the faction is not in the bot's list

// The rank in a list sorted by faction
inline std::int32_t RankIn(std::vector<Standing> const& standings, std::uint32_t faction)
{
    auto const found =
        std::lower_bound(standings.begin(), standings.end(), faction,
                         [](Standing const& standing, std::uint32_t id) { return standing.faction < id; });
    return found != standings.end() && found->faction == faction ? found->rank : NO_STANDING;
}

// rankOf(faction): the bot's rank with it, NO_STANDING when not known. An item that names no faction asks nothing
template <class RankOf>
bool HoldsStanding(std::uint32_t faction, std::uint32_t rank, RankOf const& rankOf)
{
    return !faction || rankOf(faction) >= static_cast<std::int32_t>(rank);
}

// The same of an index's source (RecipeSource)
template <class Source, class RankOf>
bool HoldsStanding(Source const& source, RankOf const& rankOf)
{
    return HoldsStanding(source.standingFaction, source.standingRank, rankOf);
}

// Some vendor takes gold alone for the item, and the bot has the standing it asks
template <class Source, class RankOf>
bool CanBuyRecipe(Source const& source, RankOf const& rankOf)
{
    return source.goldVendors && HoldsStanding(source, rankOf);
}
}  // namespace Recipes

#endif
