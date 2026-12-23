/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ITEMANSWERRULES_H
#define _PLAYERBOT_ITEMANSWERRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <tuple>
#include <vector>

// Consolidation 4, CN20: one answer per item (an entry with its random property): how many units the bot keeps, for
// which purposes, how many are spare, what each is worth, and which bag slots go when space runs short. Pure: the
// reader hands in what the bot holds and what claims it; no game object, no clock, the same input gives the same
// answer. tests/item-answer-selftest.cpp checks it
//
// How claims combine (CN.21). A claim is one of two sorts:
//   used up: a quest, the profession path and the crafts take the unit away, each its own, so they add up;
//   held: a stock, a piece to wear, a token. One unit serves all of these at once, so only the largest counts.
// kept = the used-up units together + the largest held claim, at most what the bot has. A held claim comes on top of
// the used-up ones, because a unit handed in or crafted away is gone from the stock.
// With too few units the quest is served first, then the held claims, then the plan and the crafts: water is a cooking
// material too, and the bot's last drink must stay a protected one (CN.20).
//
// What the reader owes the claims:
//   one claim per kind: several quests, two rings or two sockets are one claim with their units together (a second
//   held claim of a kind counts as a second use of the same units, not as more);
//   Path comes without the units Quest already holds, TownRun as its part beyond the path;
//   NoPlanStacks only for a bot without a profession plan (CN.22); with one, what the plan does not name is spare;
//   held units count wherever they are, bank and mail too.
//
// What a unit is worth, in copper (CN.20, CN.23):
//   spare: its best outlet, wherever the bot stands; nothing without one, so it goes first;
//   kept: what getting it again costs, the claim's worthEach; the largest where it serves several held claims, and
//   never less than a spare unit brings, since the bot could sell it too.
// Quality is no part of it, and there is no random factor per bot. Full bags compare whole slots by the sum of their
// units, so a stack of cloth can outlast a green piece. What never goes: the units IsProtected names, with the whole
// stack they reach into, and every stack of an untouchable item.
//
// What the reader owes the worths:
//   untouchable: tools, the hearthstone, keys, bags in use, a guild charter, quest items no quest counts (one that
//   starts a quest), what neither money nor work brings back (CN.37). No vendor price alone is no such reason: a soul
//   shard has none, and the shards beyond the six kept must go first (CN.41);
//   a Token claim over every token held (CN.37): a unit beyond the claim is spare and may go;
//   a worthEach for every claim that is not protected; without one the unit counts as its best outlet;
//   a piece for a later level its worth as an upgrade to come (CN.39);
//   conjured food and water what demand gives a unit, other work of the bot's own MADE_AGAIN_WORTH.
//
// What a seller owes: untouchable speaks of destroying only, and an untouchable item without a claim counts as spare
// (a tool). Who sells or lists by spare asks untouchable as well.
//
// Not here yet: the two claims of the guild (the reader's first step after guilds WGUL2 adds them). Units held for a
// guild order come on top of everything, units from the guild bank are a floor: the larger of them and all the rest
namespace ItemAnswer
{
// The purpose of a kept unit. The order is the order the claims are served in when the bot has too few
enum class Claim : std::uint8_t
{
    Quest,  // used up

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
    NoPlanStacks,

    // Used up
    Path,       // the profession plan's materials
    SaleCraft,  // reagents of the queued crafts for sale
    SaleInput,  // what the sale orders use beside the inputs they buy
    TownRun
};

inline constexpr std::uint32_t CLAIM_KINDS = static_cast<std::uint32_t>(Claim::TownRun) + 1;
static_assert(CLAIM_KINDS <= 32, "the claims to leave out are a 32 bit mask");

inline constexpr bool IsUsedUp(Claim claim) { return claim == Claim::Quest || claim >= Claim::Path; }

// The bit of a claim in Decide's leaveOut
inline constexpr std::uint32_t MaskOf(Claim claim) { return 1u << static_cast<std::uint32_t>(claim); }

// The kept units no full bag destroys (CN.20, CN.37): what a quest wants, food, water, ammunition, a piece about to be
// worn, tokens. All other kept units have a price and may go
inline constexpr bool IsProtected(Claim claim)
{
    return claim == Claim::Quest || claim == Claim::Provision || claim == Claim::Ammo || claim == Claim::Gear ||
           claim == Claim::Token;
}

// One kept unit that only the bot's own work brings back and no market prices: a soul shard, a healthstone, a mana gem.
// A nominal of one gold, above plain junk (a grey misc item sells for less, but for the dearest few)
inline constexpr std::uint32_t MADE_AGAIN_WORTH = 10000;

struct Claimed
{
    Claim why = Claim::Quest;
    std::uint32_t units = 0;
    std::uint32_t worthEach = 0;  // copper: what getting one again costs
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

enum class Outlet : std::uint8_t
{
    None,
    Vendor,
    Listing,
    Disenchant
};

struct Offer
{
    Outlet outlet = Outlet::None;
    std::uint32_t copperEach = 0;

    bool operator==(Offer const&) const = default;
};

struct Input
{
    Held held;
    std::uint32_t extra = 0;  // units the bot does not have yet: loot, a reward, a lot
    std::span<Claimed const> claims;
    std::array<Offer, 3> offers;  // the plain vendor price, the bot's own belief of a listing, a disenchant
    bool untouchable = false;     // no unit of it is ever destroyed
};

// Kept units with one worth
struct KeptRun
{
    std::uint32_t units = 0;
    std::uint32_t worthEach = 0;
    bool isProtected = false;

    bool operator==(KeptRun const&) const = default;
};

struct Answer
{
    std::uint32_t kept = 0;
    std::uint32_t spare = 0;  // kept + spare = held + extra

    // What each claim got, in the order they are served; units 0: the bot has none left for it. Held claims share
    // units, so their parts may add up to more than kept
    std::vector<Claimed> parts;

    Offer best;                 // what a spare unit brings; Outlet::None: nothing
    std::vector<KeptRun> runs;  // the kept units, each once, in the order the stacks hold them
    bool untouchable = false;
};

// The highest offer, the first of equal ones; an offer of nothing is none
inline Offer BestOf(std::span<Offer const> offers)
{
    Offer best;
    for (Offer const& offer : offers)
        if (offer.outlet != Outlet::None && offer.copperEach > best.copperEach)
            best = offer;
    return best;
}

// leaveOut: claims that do not count, by MaskOf ("as if nothing were kept for this"). Leaving a claim out never raises
// kept. Without Quest, the units Path came without stay missing: a caller that needs them passes the full Path.
// Whoever destroys leaves nothing out: a claim left out protects nothing
inline Answer Decide(Input const& in, std::uint32_t leaveOut = 0)
{
    std::uint32_t const total = in.held.bags + in.held.bank + in.held.mail + in.extra;

    Answer answer;
    answer.best = BestOf(in.offers);
    answer.untouchable = in.untouchable;
    for (Claimed const& claim : in.claims)
        if (claim.units && !(leaveOut & MaskOf(claim.why)))
            answer.parts.push_back(claim);

    // Every field takes part, so the order the claims came in changes nothing
    auto const served = [](Claimed const& claim)
    { return std::tuple(claim.why, ~claim.worthEach, claim.dueLevel, claim.dueSkill, claim.units); };
    std::sort(answer.parts.begin(), answer.parts.end(),
              [&served](Claimed const& a, Claimed const& b) { return served(a) < served(b); });

    // A used-up claim takes its units away
    std::uint32_t left = total;
    auto const useUp = [&answer, &left](Claimed& part)
    {
        part.units = std::min(part.units, left);
        left -= part.units;
        if (part.units)
            answer.runs.push_back(
                {part.units, std::max(part.worthEach, answer.best.copperEach), IsProtected(part.why)});
    };

    // The quest's sort first; the held ones share what is left; the other used-up ones follow below
    std::uint32_t largestHeld = 0;
    for (Claimed& part : answer.parts)
        if (part.why == Claim::Quest)
            useUp(part);
        else if (!IsUsedUp(part.why))
        {
            part.units = std::min(part.units, left);
            largestHeld = std::max(largestHeld, part.units);
        }

    // The held claims all begin at the same unit, so a unit serves every claim that reaches as far as it
    for (std::uint32_t from = 0; from < largestHeld;)
    {
        std::uint32_t until = largestHeld;
        KeptRun run{.worthEach = answer.best.copperEach};
        for (Claimed const& part : answer.parts)
        {
            if (IsUsedUp(part.why) || part.units <= from)
                continue;
            until = std::min(until, part.units);
            run.worthEach = std::max(run.worthEach, part.worthEach);
            run.isProtected |= IsProtected(part.why);
        }
        run.units = until - from;
        answer.runs.push_back(run);
        from = until;
    }

    left -= largestHeld;

    for (Claimed& part : answer.parts)
        if (IsUsedUp(part.why) && part.why != Claim::Quest)
            useUp(part);

    answer.spare = left;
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

struct SlotWorth
{
    std::uint64_t copper = 0;
    std::uint32_t kept = 0;    // of the stack's units
    bool untouchable = false;  // never destroyed

    bool operator==(SlotWorth const&) const = default;
};

// The worth of the entry's stacks, in the order KeptOfStacks takes them; loot not taken yet comes last, as a stack too
inline std::vector<SlotWorth> WorthOfSlots(Answer const& answer, std::span<std::uint32_t const> stacks)
{
    std::vector<SlotWorth> slots;
    slots.reserve(stacks.size());
    std::size_t run = 0;
    std::uint32_t runLeft = answer.runs.empty() ? 0 : answer.runs.front().units;
    for (std::uint32_t const stack : stacks)
    {
        SlotWorth slot{.untouchable = answer.untouchable};
        while (slot.kept < stack && run < answer.runs.size())
        {
            KeptRun const& from = answer.runs[run];
            std::uint32_t const units = std::min(stack - slot.kept, runLeft);
            slot.kept += units;
            slot.copper += std::uint64_t{units} * from.worthEach;
            slot.untouchable |= from.isProtected;
            runLeft -= units;
            if (!runLeft && ++run < answer.runs.size())
                runLeft = answer.runs[run].units;
        }
        slot.copper += std::uint64_t{stack - slot.kept} * answer.best.copperEach;
        slots.push_back(slot);
    }
    return slots;
}

// Which slots, of all the bags' items together, make room for so many: the least total worth first, of equal ones the
// one with fewer kept units, then the earlier. None when fewer than that may go: a part of the room helps nobody
inline std::vector<std::size_t> SlotsToGive(std::span<SlotWorth const> slots, std::uint32_t wanted)
{
    std::vector<std::size_t> give;
    for (std::size_t i = 0; i < slots.size(); ++i)
        if (!slots[i].untouchable)
            give.push_back(i);
    if (give.size() < wanted)
        return {};

    auto const cheaper = [slots](std::size_t a, std::size_t b)
    { return std::tuple(slots[a].copper, slots[a].kept, a) < std::tuple(slots[b].copper, slots[b].kept, b); };
    std::sort(give.begin(), give.end(), cheaper);
    give.resize(wanted);
    return give;
}
}  // namespace ItemAnswer

#endif
