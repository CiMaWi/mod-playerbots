/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_SKILLPATHTABLES_H
#define _PLAYERBOT_SKILLPATHTABLES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <tuple>
#include <utility>
#include <vector>

#include "RecipeIndex.h"

// The tables the skill path's weigher and the references read of the recipe index alone (logic cost LG21): built once
// per published index, held by shared_ptr beside it, and read by every planner worker, so a Tables is immutable after
// its build. What depends on a job (the vendors' sell prices, the market, the bot) is not in it: the weigher works
// that out per job over these rows, in the same order
namespace SkillPath
{
struct Tables
{
    // The node rows of one (skill, zone, entry): the weigher sums what one node's items fetch over them, in this order
    struct NodeGroup
    {
        std::uint32_t zone{0};
        std::uint32_t entry{0};
        std::uint32_t reqSkill{0};  // the last row's, as the weigher always took it
        float spacing{0.0f};
        std::vector<std::size_t> rows;  // positions in the index's node rows, in the index's order
    };

    // A crafting recipe with a product of a known level (SkillPathBridge::FillReferences): its skill's reference reads
    // the level and the orange, the held-recipe gap the rest. In the index's order
    struct Product
    {
        std::uint16_t skill{0};
        std::uint32_t minRank{0};
        std::uint32_t spell{0};
        std::uint32_t level{0};
        std::uint32_t orange{0};
        bool unrequired{false};  // the product has no required level
    };

    std::map<std::uint16_t, std::vector<std::size_t>> recipesOf;  // positions in the index's recipes, by spell
    std::map<std::uint16_t, std::vector<NodeGroup>> nodesOf;      // by zone and entry
    bool hasProducts{false};  // products were built (with an item level function), else the references work them out
    std::vector<Product> products;
};

// The recipes of each skill, by spell (the weigher's order)
inline std::map<std::uint16_t, std::vector<std::size_t>> RecipesBySkill(Recipes::RecipeIndex const& index)
{
    std::vector<Recipes::Recipe> const& recipes = index.Recipes();
    std::map<std::uint16_t, std::vector<std::size_t>> recipesOf;
    for (std::size_t at = 0; at < recipes.size(); ++at)
        recipesOf[recipes[at].skill].push_back(at);
    for (auto& [skill, positions] : recipesOf)
        std::sort(positions.begin(), positions.end(),
                  [&recipes](std::size_t a, std::size_t b) { return recipes[a].spell < recipes[b].spell; });
    return recipesOf;
}

// The index's node rows grouped by (skill, zone, entry)
inline std::map<std::uint16_t, std::vector<Tables::NodeGroup>> NodeGroupsOf(Recipes::RecipeIndex const& index)
{
    std::map<std::tuple<std::uint16_t, std::uint32_t, std::uint32_t>, Tables::NodeGroup> groups;
    std::vector<Recipes::NodeRow> const& rows = index.Nodes();
    for (std::size_t at = 0; at < rows.size(); ++at)
    {
        Recipes::NodeRow const& row = rows[at];
        Tables::NodeGroup& group = groups[{row.skill, row.zone, row.entry}];
        group.zone = row.zone;
        group.entry = row.entry;
        group.reqSkill = row.reqSkill;
        group.spacing = row.spacing;
        group.rows.push_back(at);
    }
    std::map<std::uint16_t, std::vector<Tables::NodeGroup>> nodesOf;
    for (auto& [key, group] : groups)
        nodesOf[std::get<0>(key)].push_back(std::move(group));
    return nodesOf;
}

// What the index alone gives (the products' rows are added by SkillPathBridge::BuildTables, which knows the item
// levels)
inline Tables IndexTables(Recipes::RecipeIndex const& index)
{
    Tables tables;
    tables.recipesOf = RecipesBySkill(index);
    tables.nodesOf = NodeGroupsOf(index);
    return tables;
}
}  // namespace SkillPath

#endif
