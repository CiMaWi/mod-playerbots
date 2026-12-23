/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SKILL_PATH_UPGRADES_H
#define PLAYERBOTS_SKILL_PATH_UPGRADES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <vector>

#include "RecipeIndex.h"
#include "SkillPathRules.h"

// Which products of a bot's professions are asked whether it would wear them (professions WR12, SkillPathLive.cpp
// UpgradeUsesOf): the check builds an item each, so only the most demanding ones its level allows, within the skill the
// path's nearness reaches. A piece only a specialist learns to make stands outside that number (profession coverage
// WPC7c): behind the pieces of the higher levels no specialisation would ever be worth anything
namespace SkillPath
{
constexpr std::size_t UPGRADE_CANDIDATES = 24;
constexpr std::uint32_t UPGRADE_SKILL_REACH = 75;
constexpr std::uint32_t GEAR_WEAPON = 2;  // ITEM_CLASS_WEAPON
constexpr std::uint32_t GEAR_ARMOR = 4;   // ITEM_CLASS_ARMOR

struct UpgradeCandidate
{
    std::uint32_t level{0};
    std::uint32_t item{0};
    std::uint32_t specialisation{0};  // the open one the bot has to take first to learn its recipe; 0: none
};

// What the choice reads of the bot
struct UpgradeBot
{
    std::uint32_t level{0};
    std::function<std::uint32_t(std::uint16_t)> skill;      // its value, 0 where not held
    std::function<bool(std::uint32_t)> knows;               // a spell
    std::function<std::uint32_t(std::uint16_t)> reference;  // the profession's (WPC.21), asked once a profession
};

// The specialisation without which the bot learns the recipe nowhere, of those still open to it; 0: it learns it
// without one, or no single one is enough
inline std::uint32_t SpecialisationFor(Recipes::Recipe const& recipe,
                                       std::vector<Recipes::Specialisation const*> const& open,
                                       std::function<bool(std::uint32_t)> const& knows)
{
    if (recipe.acquire || knows(recipe.spell))
        return 0;
    auto const learns = [&recipe, &knows](std::uint32_t also)
    {
        auto const has = [&knows, also](std::uint32_t spell) { return (also && spell == also) || knows(spell); };
        return (recipe.trainers && Recipes::TrainerTeaches(recipe, has)) ||
               std::any_of(recipe.items.begin(), recipe.items.end(), [&has](Recipes::RecipeSource const& source)
                           { return !source.ability || has(source.ability); });
    };
    if (learns(0))
        return 0;
    for (Recipes::Specialisation const* const specialisation : open)
        if (specialisation->skill == recipe.skill && learns(specialisation->spell))
            return specialisation->spell;
    return 0;
}

// The candidates, the most demanding first and then those behind a specialisation; each item once
inline std::vector<UpgradeCandidate> UpgradeCandidates(Recipes::RecipeIndex const& index, UpgradeBot const& bot)
{
    std::vector<Recipes::Specialisation const*> open;
    std::map<std::uint16_t, std::uint32_t> references;
    for (Recipes::Specialisation const& specialisation : index.Specialisations())
        if (bot.skill(specialisation.skill) && Recipes::OpenTo(specialisation, bot.knows))
        {
            open.push_back(&specialisation);
            if (auto const [at, added] = references.try_emplace(specialisation.skill, 0); added)
                at->second = bot.reference(specialisation.skill);
        }
    std::vector<UpgradeCandidate> plain;
    std::vector<UpgradeCandidate> special;
    for (Recipes::Recipe const& recipe : index.Recipes())
    {
        if (recipe.effect != Recipes::Effect::Make || !recipe.product)
            continue;
        std::uint32_t const skill = bot.skill(recipe.skill);
        if (!skill || recipe.minRank > skill + UPGRADE_SKILL_REACH)
            continue;
        Recipes::ItemFact const* fact = index.Item(recipe.product);
        if (!fact || (fact->itemClass != GEAR_ARMOR && fact->itemClass != GEAR_WEAPON) ||
            fact->requiredLevel > bot.level)
            continue;
        std::uint32_t const specialisation = open.empty() ? 0 : SpecialisationFor(recipe, open, bot.knows);
        if (!specialisation)
        {
            plain.push_back({fact->requiredLevel, recipe.product});
            continue;
        }
        // worth nothing to the path one rank above the reference (SpecialisationBrings), so it is not asked; without
        // one the skill stands in, as in the path (ReferenceOf)
        std::uint32_t const reference = references[recipe.skill];
        if (Nearness(FirstSkill(recipe).value_or(0), reference ? reference : skill) > 0.0)
            special.push_back({fact->requiredLevel, recipe.product, specialisation});
    }
    auto const order = [](std::vector<UpgradeCandidate>& candidates)
    {
        std::sort(candidates.begin(), candidates.end(), [](UpgradeCandidate const& a, UpgradeCandidate const& b)
                  { return a.level != b.level ? a.level > b.level : a.item < b.item; });
        candidates.erase(
            std::unique(candidates.begin(), candidates.end(),
                        [](UpgradeCandidate const& a, UpgradeCandidate const& b) { return a.item == b.item; }),
            candidates.end());
    };
    order(plain);
    order(special);
    std::set<std::uint32_t> withoutOne;
    for (UpgradeCandidate const& candidate : plain)
        withoutOne.insert(candidate.item);
    if (plain.size() > UPGRADE_CANDIDATES)
        plain.resize(UPGRADE_CANDIDATES);
    for (UpgradeCandidate const& candidate : special)
        if (!withoutOne.count(candidate.item))
            plain.push_back(candidate);
    return plain;
}
}  // namespace SkillPath

#endif
