/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ENCHANTRULES_H
#define _PLAYERBOT_ENCHANTRULES_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

// Which worn piece of its own an enchanter casts an enchant recipe on (profession coverage WPC34): a piece the spell
// fits whose present permanent enchant is none or worth less to the bot than the new one by gear's score
// (StatsWeightCalculator::CalculateEnchant, the score the factory picks enchants by). Pure and free of core types, so
// tests/craft-rules-selftest.cpp runs the code the server runs; the craft visit (CraftVisit.cpp) fills the pieces.
//
// Invariant (the selftest's controls): an enchant never replaces one of equal or greater worth, nor the same enchant
// (it would spend the reagents and change nothing), and no piece below the spell's level is chosen (the core refuses
// it, Spell::CheckItems: SPELL_FAILED_LOWLEVEL), so a queued enchant never loops on a refused cast.
namespace EnchantRules
{
// Scores closer than this are equal (float noise of the weight sums)
constexpr float SCORE_EPSILON = 0.001f;

// The item's enchantment slots an enchant spell writes (the core's PERM_ENCHANTMENT_SLOT, PRISMATIC_ENCHANTMENT_SLOT)
constexpr std::uint8_t PERMANENT_SLOT = 0;
constexpr std::uint8_t PRISMATIC_SLOT = 6;

// The enchant a recipe spell puts on: its enchant id, the core's tier rule and the slot it writes
struct Enchant
{
    std::uint32_t id = 0;         // SpellItemEnchantment id (the misc value of the spell's enchant effect)
    std::uint32_t baseLevel = 0;  // the spell's BaseLevel: a target below it is refused
    bool anyLevel = false;        // SPELL_ATTR2_ALLOW_LOW_LEVEL_BUFF: no level rule
    // PRISMATIC_SLOT: an added socket (the buckle, a blacksmith's bracer or glove socket; item-use WI22e)
    std::uint8_t slot = PERMANENT_SLOT;
};

// One worn piece as the rule sees it; the scores are gear's for the bot on this piece (a damage enchant's worth
// follows the weapon's speed), read only where a present enchant is compared
struct Piece
{
    std::uint8_t slot = 0;
    bool fits = false;          // Item::IsFitToSpellRequirements for the spell
    std::uint32_t level = 0;    // the piece's required level, or its item level when that is 0 (the core's rule)
    std::uint32_t present = 0;  // the enchant id in the slot the spell writes, 0 = none
    float presentScore = 0.0f;  // the present enchant's score
    float score = 0.0f;         // the new enchant's score (an added socket's: what the best gem gains in it)
};

// The spell may go on the piece: it fits, its level is the spell's, and its present enchant is none or worth less.
// An added socket goes only where there is none: the core overwrites the prismatic slot without a word
// (Spell::EffectEnchantItemPrismatic), so a socket that holds a gem would lose it
inline bool Takes(Piece const& piece, Enchant const& enchant)
{
    if (!piece.fits || !enchant.id)
        return false;
    if (!enchant.anyLevel && piece.level < enchant.baseLevel)
        return false;
    if (!piece.present)
        return true;
    if (enchant.slot == PRISMATIC_SLOT)
        return false;
    return piece.present != enchant.id && piece.presentScore + SCORE_EPSILON < piece.score;
}

// The piece the enchant goes on, by its position in worn: one without an enchant first (nothing is lost), else the
// one the enchant gains the most on; the first of equals. None: no piece takes it, the craft is not offered
inline std::optional<std::size_t> PieceFor(std::vector<Piece> const& worn, Enchant const& enchant)
{
    std::optional<std::size_t> best;
    for (std::size_t i = 0; i < worn.size(); ++i)
    {
        Piece const& piece = worn[i];
        if (!Takes(piece, enchant))
            continue;
        if (!best)
        {
            best = i;
            continue;
        }
        Piece const& chosen = worn[*best];
        if (!chosen.present)
            continue;
        if (!piece.present || piece.score - piece.presentScore > chosen.score - chosen.presentScore)
            best = i;
    }
    return best;
}
}  // namespace EnchantRules

#endif
