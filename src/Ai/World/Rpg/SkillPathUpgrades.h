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
#include <optional>
#include <set>
#include <vector>

#include "RecipeIndex.h"
#include "SkillPathRules.h"

// Which products of a bot's professions are asked whether it would wear them (professions WR12, SkillPathLive.cpp
// UpgradeUsesOf): the check builds an item each, so only the most demanding ones its level allows, half of them of
// recipes it knows and half of ones it could learn within the skill the path's nearness reaches (WPC51; a half's unused
// places go to the other). A piece only a specialist learns to make stands outside that number (profession coverage
// WPC7c): behind the pieces of the higher levels no specialisation would ever be worth anything, and one taken would
// lose the use it was taken for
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
    std::uint32_t specialisation{0};  // the open one the bot has to take first to learn its recipe; 0: none, or its own
};

// What the choice reads of the bot
struct UpgradeBot
{
    std::uint32_t level{0};
    std::function<std::uint32_t(std::uint16_t)> skill;      // its value, 0 where not held
    std::function<bool(std::uint32_t)> knows;               // a spell
    std::function<std::uint32_t(std::uint16_t)> reference;  // the profession's (WPC.21), asked once a profession
    std::uint8_t side{Materials::BOTH_SIDES};               // its side's bit (Materials::SideBit); both: not known
    bool split{true};                                       // the selftest's mutant arm: one list for all (WPC51)
};

// Whether a crafter that knows these spells is taught the recipe by a trainer of its side, or may use an item that
// teaches it
inline bool TaughtTo(Recipes::Recipe const& recipe, std::uint8_t side, std::function<bool(std::uint32_t)> const& knows)
{
    return (recipe.trainers && (recipe.trainerSides & side) && Recipes::TrainerTeaches(recipe, knows)) ||
           std::any_of(recipe.items.begin(), recipe.items.end(), [&knows](Recipes::RecipeSource const& source)
                       { return !source.ability || knows(source.ability); });
}

// Whether the bot learns the recipe, or learned it, by a specialisation it has and not without one
inline bool ByOwnSpecialisation(Recipes::Recipe const& recipe, std::uint8_t side,
                                std::function<bool(std::uint32_t)> const& knows)
{
    return !recipe.acquire && TaughtTo(recipe, side, knows) &&
           !TaughtTo(recipe, side,
                     [&knows](std::uint32_t spell) { return !Recipes::SpecialisationRuleOf(spell) && knows(spell); });
}

// The specialisation without which the bot learns the recipe nowhere, of those still open to it; 0: it learns it
// without one, or no single one is enough
inline std::uint32_t SpecialisationFor(Recipes::Recipe const& recipe,
                                       std::vector<Recipes::Specialisation const*> const& open, std::uint8_t side,
                                       std::function<bool(std::uint32_t)> const& knows)
{
    if (recipe.acquire || knows(recipe.spell))
        return 0;
    auto const learns = [&recipe, side, &knows](std::uint32_t also)
    {
        return TaughtTo(recipe, side,
                        [&knows, also](std::uint32_t spell) { return (also && spell == also) || knows(spell); });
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
    for (Recipes::Specialisation const& specialisation : index.Specialisations())
        if (bot.skill(specialisation.skill) && Recipes::OpenTo(specialisation, bot.knows))
            open.push_back(&specialisation);
    std::map<std::uint16_t, std::uint32_t> references;
    auto const referenceOf = [&bot, &references](std::uint16_t skill)
    {
        auto const [at, added] = references.try_emplace(skill, 0);
        if (added)
            at->second = bot.reference(skill);
        return at->second;
    };
    std::vector<UpgradeCandidate> known;
    std::vector<UpgradeCandidate> learnable;
    std::vector<UpgradeCandidate> special;
    for (Recipes::Recipe const& recipe : index.Recipes())
    {
        if (recipe.effect != Recipes::Effect::Make || !recipe.product)
            continue;
        std::uint32_t const skill = bot.skill(recipe.skill);
        if (!skill)
            continue;
        // a recipe it knows always passes; another by the skill it is first learned at, one only a quest teaches by
        // the recipe item's guess (the index's minRank is 1 for nearly every recipe)
        bool const knows = bot.knows(recipe.spell);
        if (!knows)
        {
            std::optional<std::uint32_t> first = FirstSkill(recipe, bot.side);
            if (!first && !index.QuestsTeaching(recipe.spell).empty())
                first = ItemRecipeSkill(recipe);
            if (!first || *first > skill + UPGRADE_SKILL_REACH)
                continue;
        }
        Recipes::ItemFact const* fact = index.Item(recipe.product);
        if (!fact || (fact->itemClass != GEAR_ARMOR && fact->itemClass != GEAR_WEAPON) ||
            fact->requiredLevel > bot.level)
            continue;
        bool const own = ByOwnSpecialisation(recipe, bot.side, bot.knows);
        std::uint32_t const specialisation =
            own || open.empty() ? 0 : SpecialisationFor(recipe, open, bot.side, bot.knows);
        if (!own && !specialisation)
        {
            (knows ? known : learnable).push_back({fact->requiredLevel, recipe.product});
            continue;
        }
        // a recipe to learn is worth nothing to the path one rank above the reference (SpecialisationBrings), so its
        // piece is not asked; without one the skill stands in, as in the path (ReferenceOf)
        std::uint32_t const reference = referenceOf(recipe.skill);
        if (knows || Nearness(FirstSkill(recipe, bot.side).value_or(0), reference ? reference : skill) > 0.0)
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
    order(known);
    order(learnable);
    order(special);
    std::set<std::uint32_t> withoutOne;
    for (UpgradeCandidate const& candidate : known)
        withoutOne.insert(candidate.item);
    // an item a known recipe makes is a known one, whatever else makes it
    std::erase_if(learnable,
                  [&withoutOne](UpgradeCandidate const& candidate) { return withoutOne.count(candidate.item) > 0; });
    for (UpgradeCandidate const& candidate : learnable)
        withoutOne.insert(candidate.item);
    std::size_t const half = UPGRADE_CANDIDATES / 2;
    std::size_t const spare = learnable.size() < half ? half - learnable.size() : 0;
    std::size_t const ofKnown = bot.split ? std::min(known.size(), half + spare) : known.size();
    std::size_t const ofLearnable =
        bot.split ? std::min(learnable.size(), UPGRADE_CANDIDATES - ofKnown) : learnable.size();
    std::vector<UpgradeCandidate> plain(known.begin(), known.begin() + static_cast<std::ptrdiff_t>(ofKnown));
    plain.insert(plain.end(), learnable.begin(), learnable.begin() + static_cast<std::ptrdiff_t>(ofLearnable));
    order(plain);
    if (plain.size() > UPGRADE_CANDIDATES)
        plain.resize(UPGRADE_CANDIDATES);
    for (UpgradeCandidate const& candidate : special)
        if (!withoutOne.count(candidate.item))
            plain.push_back(candidate);
    return plain;
}
}  // namespace SkillPath

#endif
