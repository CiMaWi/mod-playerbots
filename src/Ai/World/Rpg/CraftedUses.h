/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CRAFTEDUSES_H
#define _PLAYERBOT_CRAFTEDUSES_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <tuple>
#include <vector>

#include "AuctionRules.h"
#include "ProfessionRules.h"
#include "RecipeIndex.h"

// The use items a recipe makes (economy EC59a, EC.26): read once per recipe index and reference table, for what a
// crafter makes itself (ItemDemand.cpp AddMade) and for what a bot may want from a market (ItemMarketRules.h). The
// server's tier needs no test of its own here: the index is built without the recipes the tier locks (RecipeIndex.h
// LeaveOutLocked). Pure and std only
namespace CraftedUses
{
// The professions that make use items; the rows come in this order
constexpr std::array<std::uint16_t, 9> SKILLS = {static_cast<std::uint16_t>(ProfessionRules::Skill::FirstAid),
                                                 static_cast<std::uint16_t>(ProfessionRules::Skill::Blacksmithing),
                                                 static_cast<std::uint16_t>(ProfessionRules::Skill::Leatherworking),
                                                 static_cast<std::uint16_t>(ProfessionRules::Skill::Alchemy),
                                                 static_cast<std::uint16_t>(ProfessionRules::Skill::Cooking),
                                                 static_cast<std::uint16_t>(ProfessionRules::Skill::Tailoring),
                                                 static_cast<std::uint16_t>(ProfessionRules::Skill::Engineering),
                                                 static_cast<std::uint16_t>(ProfessionRules::Skill::Enchanting),
                                                 static_cast<std::uint16_t>(ProfessionRules::Skill::Inscription)};

// Cooking and first aid feed the crafter itself (professions WR15): made up to its stock whatever they cost
constexpr bool IsSupply(std::uint16_t skill)
{
    return skill == static_cast<std::uint16_t>(ProfessionRules::Skill::Cooking) ||
           skill == static_cast<std::uint16_t>(ProfessionRules::Skill::FirstAid);
}

struct Row
{
    std::uint16_t skill{0};
    std::uint32_t spell{0};
    std::uint32_t product{0};
    std::uint32_t requiredLevel{0};
    std::uint32_t copper{0};  // the reference value of one unit; 0: no player can trade it, or no table yet
    bool supply{false};
};

// Every recipe with a use item as its product, by skill, then spell. Without the reference table only the supply
// professions' recipes are known to make one: they come with no price
inline std::vector<Row> Rows(Recipes::RecipeIndex const& index, AuctionRules::Table const* reference)
{
    std::vector<Row> rows;
    for (Recipes::Recipe const& recipe : index.Recipes())
    {
        // A scroll of enchanting (a derived row) is an upgrade, the gear lines' business
        if (!recipe.product || Recipes::IsScrollKey(recipe.spell) || recipe.effect != Recipes::Effect::Make ||
            std::find(SKILLS.begin(), SKILLS.end(), recipe.skill) == SKILLS.end())
            continue;
        Row row{recipe.skill, recipe.spell, recipe.product, 0, 0, IsSupply(recipe.skill)};
        AuctionRules::ItemInput const* item = reference ? reference->Input(recipe.product) : nullptr;
        if (item && item->classId != AuctionRules::CLASS_CONSUMABLE)
            continue;
        if (!item && !row.supply)
            continue;
        if (item)
        {
            row.requiredLevel = item->requiredLevel;
            if (AuctionRules::ItemReference const* value = reference->Find(recipe.product))
                row.copper = static_cast<std::uint32_t>(
                    std::min<std::uint64_t>(value->copper, std::numeric_limits<std::uint32_t>::max()));
        }
        rows.push_back(row);
    }
    std::sort(rows.begin(), rows.end(),
              [](Row const& a, Row const& b) { return std::tie(a.skill, a.spell) < std::tie(b.skill, b.spell); });
    return rows;
}

// The use items a player can make and trade, each once, by required level, then item: a bot's market candidates beside
// the vendors' offers. EC55a adds bags and gear here
struct Good
{
    std::uint32_t item{0};
    std::uint32_t requiredLevel{0};
    std::uint32_t copper{0};
};

inline std::vector<Good> Goods(std::vector<Row> const& rows)
{
    std::vector<Good> goods;
    for (Row const& row : rows)
        if (row.copper)
            goods.push_back({row.product, row.requiredLevel, row.copper});
    std::sort(goods.begin(), goods.end(), [](Good const& a, Good const& b)
              { return std::tie(a.requiredLevel, a.item) < std::tie(b.requiredLevel, b.item); });
    goods.erase(std::unique(goods.begin(), goods.end(), [](Good const& a, Good const& b) { return a.item == b.item; }),
                goods.end());
    return goods;
}
}  // namespace CraftedUses

#endif
