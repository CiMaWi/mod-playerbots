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

#include "AuctionPricing.h"
#include "AuctionRules.h"
#include "ProfessionRules.h"
#include "RecipeIndex.h"

// The use items a recipe makes (economy EC59a, EC.26): read once per recipe index and reference table, for what a
// crafter makes itself (ItemDemand.cpp AddMade) and for what a bot may want from a market (ItemMarketRules.h). The bags
// and gear a recipe makes are a list of their own (Pieces), for the asks of a visit (CraftedAsks.h), and so are the
// glyphs (Glyphs), for a bot's talent groups (GlyphRules.h). The server's tier needs no test of its own here: the index
// is built without the recipes the tier locks (RecipeIndex.h LeaveOutLocked). Pure and std only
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
// the vendors' offers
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

constexpr std::uint32_t CLASS_CONTAINER = 1;  // the core's ItemClass
constexpr std::uint32_t CLASS_WEAPON = 2;
constexpr std::uint32_t CLASS_ARMOR = 4;
constexpr std::uint32_t SUBCLASS_BAG = 0;  // a bag for anything (ItemSubclassContainer)

// The equipment slots a piece of an inventory type may take, a bit each (EQUIPMENT_SLOT_*, INVTYPE_*); 0: none that
// counts (shirt, tabard, ammunition). Which of two the bot would change is the caller's read of the piece
constexpr std::uint32_t SlotsOf(std::uint32_t inventoryType)
{
    constexpr std::array<std::uint32_t, 29> SLOTS = {
        0,                    // not equipped
        1u << 0,              // head
        1u << 1,              // neck
        1u << 2,              // shoulders
        0,                    // shirt
        1u << 4,              // chest
        1u << 5,              // waist
        1u << 6,              // legs
        1u << 7,              // feet
        1u << 8,              // wrists
        1u << 9,              // hands
        1u << 10 | 1u << 11,  // finger
        1u << 12 | 1u << 13,  // trinket
        1u << 15 | 1u << 16,  // one-hand weapon
        1u << 16,             // shield
        1u << 17,             // ranged
        1u << 14,             // cloak
        1u << 15 | 1u << 16,  // two-hand weapon (the off hand with titan grip)
        0,                    // bag
        0,                    // tabard
        1u << 4,              // robe
        1u << 15,             // main hand
        1u << 16,             // off hand
        1u << 16,             // held in the off hand
        0,                    // ammunition
        1u << 17,             // thrown
        1u << 17,             // ranged, right hand
        0,                    // quiver
        1u << 17,             // relic
    };
    return inventoryType < SLOTS.size() ? SLOTS[inventoryType] : 0;
}

// A bag or a piece of gear a player can make and trade
struct Piece
{
    std::uint32_t item{0};
    std::uint32_t spell{0};
    std::uint16_t skill{0};
    bool bag{false};
    std::uint32_t slots{0};  // gear: SlotsOf
    std::uint32_t requiredLevel{0};
    std::uint32_t copper{0};  // the reference value
};

// Every bag and wearable piece of gear a recipe makes, each once (by its lowest recipe spell), the bags first, then by
// item. Left out: what no player can trade (bound on pickup: it has no reference value), what a vendor always stocks,
// which a bot buys there, and what no bot ever lists (AuctionRules::NeverListed: white gear), which an ask would wait
// for in vain. None without the reference table
inline std::vector<Piece> Pieces(Recipes::RecipeIndex const& index, AuctionRules::Table const* reference)
{
    std::vector<Piece> pieces;
    if (!reference)
        return pieces;
    for (Recipes::Recipe const& recipe : index.Recipes())
    {
        if (!recipe.product || Recipes::IsScrollKey(recipe.spell) || recipe.effect != Recipes::Effect::Make)
            continue;
        AuctionRules::ItemInput const* item = reference->Input(recipe.product);
        AuctionRules::ItemReference const* value = reference->Find(recipe.product);
        if (!item || !value || !value->copper || item->vendorStocked ||
            AuctionRules::NeverListed(item->classId, item->quality, item->inventoryType, item->sellPrice, item->bonding,
                                      true))
            continue;
        bool const bag = item->classId == CLASS_CONTAINER && item->subClass == SUBCLASS_BAG;
        bool const gear = item->classId == CLASS_WEAPON || item->classId == CLASS_ARMOR;
        std::uint32_t const slots = gear ? SlotsOf(item->inventoryType) : 0;
        if (!bag && !slots)
            continue;
        pieces.push_back({recipe.product, recipe.spell, recipe.skill, bag, slots, item->requiredLevel,
                          static_cast<std::uint32_t>(
                              std::min<std::uint64_t>(value->copper, std::numeric_limits<std::uint32_t>::max()))});
    }
    std::sort(pieces.begin(), pieces.end(), [](Piece const& a, Piece const& b)
              { return std::tie(b.bag, a.item, a.spell) < std::tie(a.bag, b.item, b.spell); });
    pieces.erase(
        std::unique(pieces.begin(), pieces.end(), [](Piece const& a, Piece const& b) { return a.item == b.item; }),
        pieces.end());
    return pieces;
}

constexpr std::uint32_t CLASS_GLYPH = 16;  // ITEM_CLASS_GLYPH

// A glyph a player can make and trade
struct GlyphMade
{
    std::uint32_t item{0};
    std::uint32_t spell{0};
    std::uint32_t requiredLevel{0};
    std::uint32_t copper{0};  // the reference value
};

// Every glyph a recipe makes, each once (by its lowest recipe spell), by item. No use item: Goods has none of them.
// None without the reference table
inline std::vector<GlyphMade> Glyphs(Recipes::RecipeIndex const& index, AuctionRules::Table const* reference)
{
    std::vector<GlyphMade> glyphs;
    if (!reference)
        return glyphs;
    for (Recipes::Recipe const& recipe : index.Recipes())
    {
        AuctionRules::ItemInput const* item = recipe.product ? reference->Input(recipe.product) : nullptr;
        if (!item || item->classId != CLASS_GLYPH || recipe.effect != Recipes::Effect::Make)
            continue;
        AuctionRules::ItemReference const* value = reference->Find(recipe.product);
        if (value && value->copper)
            glyphs.push_back({recipe.product, recipe.spell, item->requiredLevel,
                              static_cast<std::uint32_t>(
                                  std::min<std::uint64_t>(value->copper, std::numeric_limits<std::uint32_t>::max()))});
    }
    std::sort(glyphs.begin(), glyphs.end(), [](GlyphMade const& a, GlyphMade const& b)
              { return std::tie(a.item, a.spell) < std::tie(b.item, b.spell); });
    glyphs.erase(std::unique(glyphs.begin(), glyphs.end(),
                             [](GlyphMade const& a, GlyphMade const& b) { return a.item == b.item; }),
                 glyphs.end());
    return glyphs;
}

constexpr std::uint32_t CLASS_GEM = 3;  // ITEM_CLASS_GEM

// A scroll or gem a player can make and trade: what goes on a worn piece (profession coverage WPC48)
struct Upgrade
{
    std::uint32_t item{0};
    std::uint32_t spell{0};  // the recipe's key (a scroll's: its derived row, Recipes::ScrollKey)
    std::uint16_t skill{0};
    std::uint32_t copper{0};  // the reference value
};

// Every scroll and gem a recipe makes, each once (by its lowest recipe spell), by item; by Pieces' rules for what is
// left out. An uncut gem a recipe makes is among them: the caller's read gives it no worth. None without the table
inline std::vector<Upgrade> Upgrades(Recipes::RecipeIndex const& index, AuctionRules::Table const* reference)
{
    std::vector<Upgrade> upgrades;
    if (!reference)
        return upgrades;
    for (Recipes::Recipe const& recipe : index.Recipes())
    {
        if (!recipe.product || recipe.effect != Recipes::Effect::Make)
            continue;
        AuctionRules::ItemInput const* item = reference->Input(recipe.product);
        AuctionRules::ItemReference const* value = reference->Find(recipe.product);
        if (!item || !value || !value->copper || item->vendorStocked ||
            (!Recipes::IsScrollKey(recipe.spell) && item->classId != CLASS_GEM))
            continue;
        upgrades.push_back({recipe.product, recipe.spell, recipe.skill,
                            static_cast<std::uint32_t>(
                                std::min<std::uint64_t>(value->copper, std::numeric_limits<std::uint32_t>::max()))});
    }
    std::sort(upgrades.begin(), upgrades.end(),
              [](Upgrade const& a, Upgrade const& b) { return std::tie(a.item, a.spell) < std::tie(b.item, b.spell); });
    upgrades.erase(std::unique(upgrades.begin(), upgrades.end(),
                               [](Upgrade const& a, Upgrade const& b) { return a.item == b.item; }),
                   upgrades.end());
    return upgrades;
}
}  // namespace CraftedUses

#endif
