/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ITEMANSWERRULES_H
#define _PLAYERBOT_ITEMANSWERRULES_H

#include <algorithm>
#include <cstdint>
#include <span>
#include <tuple>
#include <vector>

// Consolidation 4, CN20: one answer per item (an entry with its random property): how many units the bot keeps, for
// which purposes, and how many are spare. Pure: the reader hands in what the bot holds and what claims it; no game
// object, no clock, the same input gives the same answer. tests/item-answer-selftest.cpp checks it
//
// How claims combine (CN.21). A claim is one of two sorts:
//   used up: a quest, the profession path and the crafts take the unit away, each its own, so they add up;
//   held: a stock, a piece to wear, a token. One unit serves all of these at once, so only the largest counts.
// kept = the used-up units together + the largest held claim, at most what the bot has. A held claim comes on top of
// the used-up ones, because a unit handed in or crafted away is gone from the stock.
//
// What the reader owes the claims:
//   one claim per kind: several quests, two rings or two sockets are one claim with their units together (a second
//   held claim of a kind counts as a second use of the same units, not as more);
//   Path comes without the units Quest already holds, TownRun as its part beyond the path;
//   NoPlanStacks only for a bot without a profession plan (CN.22); with one, what the plan does not name is spare;
//   held units count wherever they are, bank and mail too.
//
// Not here yet: the two claims of the guild (the reader's first step after guilds WGUL2 adds them). Units held for a
// guild order come on top of everything, units from the guild bank are a floor: the larger of them and all the rest
namespace ItemAnswer
{
// The purpose of a kept unit. The order is the order the claims are served in when the bot has too few
enum class Claim : std::uint8_t
{
    // Used up
    Quest,
    Path,       // the profession plan's materials
    SaleCraft,  // reagents of the queued crafts for sale
    SaleInput,  // what the sale orders use beside the inputs they buy
    TownRun,

    // Held
    Provision,  // food and water only
    Ammo,
    Reagent,  // class reagents, soul shards (CN.41)
    PetFood,
    Potion,  // potions, scrolls and coatings
    Gear,    // about to be worn
    GearLater,
    RecipeLater,
    WeaponToLearn,
    Socket,
    Glyph,
    Token,  // battleground and quest tokens, the tokens saved up for a piece
    NoPlanStacks
};

inline constexpr std::uint32_t CLAIM_KINDS = static_cast<std::uint32_t>(Claim::NoPlanStacks) + 1;
static_assert(CLAIM_KINDS <= 32, "the claims to leave out are a 32 bit mask");

inline constexpr bool IsUsedUp(Claim claim) { return claim <= Claim::TownRun; }

// The bit of a claim in Decide's leaveOut
inline constexpr std::uint32_t MaskOf(Claim claim) { return 1u << static_cast<std::uint32_t>(claim); }

struct Claimed
{
    Claim why = Claim::Quest;
    std::uint32_t units = 0;
    std::uint32_t worthEach = 0;  // copper
    std::uint8_t dueLevel = 0;    // 0: due now
    std::uint16_t dueSkill = 0;   // 0: due now

    bool operator==(Claimed const&) const = default;
};

struct Held
{
    std::uint32_t bags = 0;
    std::uint32_t bank = 0;
    std::uint32_t mail = 0;
};

struct Input
{
    Held held;
    std::uint32_t extra = 0;  // units the bot does not have yet: loot, a reward, a lot
    std::span<Claimed const> claims;
};

struct Answer
{
    std::uint32_t kept = 0;
    std::uint32_t spare = 0;  // kept + spare = held + extra

    // What each claim got, in the order they are served; units 0: the bot has none left for it. Held claims share
    // units, so their parts may add up to more than kept
    std::vector<Claimed> parts;
};

// leaveOut: claims that do not count, by MaskOf ("as if nothing were kept for this"). Leaving a claim out never raises
// kept. Without Quest, the units Path came without stay missing: a caller that needs them passes the full Path
inline Answer Decide(Input const& in, std::uint32_t leaveOut = 0)
{
    std::uint32_t const total = in.held.bags + in.held.bank + in.held.mail + in.extra;

    Answer answer;
    for (Claimed const& claim : in.claims)
        if (claim.units && !(leaveOut & MaskOf(claim.why)))
            answer.parts.push_back(claim);

    // Every field takes part, so the order the claims came in changes nothing
    auto const served = [](Claimed const& claim)
    { return std::tuple(claim.why, ~claim.worthEach, claim.dueLevel, claim.dueSkill, claim.units); };
    std::sort(answer.parts.begin(), answer.parts.end(),
              [&served](Claimed const& a, Claimed const& b) { return served(a) < served(b); });

    // The used-up kinds sort first: each takes its units away, the held ones share what is left
    std::uint32_t left = total;
    std::uint32_t largestHeld = 0;
    for (Claimed& part : answer.parts)
    {
        part.units = std::min(part.units, left);
        if (IsUsedUp(part.why))
            left -= part.units;
        else
            largestHeld = std::max(largestHeld, part.units);
    }

    answer.spare = left - largestHeld;
    answer.kept = total - answer.spare;
    return answer;
}

// The kept units over the entry's stacks, in the order they are carried in (bags before bank): the first stacks hold
// them. For destroying, a stack with one kept unit is a kept slot; for selling and listing only its kept units stay
inline std::vector<std::uint32_t> KeptOfStacks(Answer const& answer, std::span<std::uint32_t const> stacks)
{
    std::vector<std::uint32_t> kept;
    kept.reserve(stacks.size());
    std::uint32_t left = answer.kept;
    for (std::uint32_t const stack : stacks)
    {
        kept.push_back(std::min(stack, left));
        left -= kept.back();
    }
    return kept;
}
}  // namespace ItemAnswer

#endif
