/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_RECIPETERMTYPES_H
#define _PLAYERBOT_RECIPETERMTYPES_H

#include <cstdint>

// What the planner's snapshot carries of a bot for the recipes' terms (RecipeTerms.h)
namespace Recipes
{
// A bot's rank (the core's ReputationRank) with a faction a recipe item names
struct Standing
{
    std::uint32_t faction{0};
    std::int32_t rank{0};
};
}  // namespace Recipes

#endif
