/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LOADOUTBUYPICK_H
#define _PLAYERBOT_LOADOUTBUYPICK_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "LoadoutSwapPlan.h"

// Which PvP items a bot should buy next (loadouts WLO6a, R4, game-free): per slot the offer that beats the PvP set's
// item by the margin, paid from the bot's own honor, arena points, marks and gold, largest gain first. The caller reads
// the game (scores by the PvP weights of the bot's PvP spec, the vendor's prices and requirements as the core checks
// them, BuyAction::CanAfford and BuyPriceRules::GoldCharged); the rule compares numbers only. src/Bot/LoadoutBuy.cpp
// and tests/loadout-buy-selftest.cpp run the same code.
namespace LoadoutRules
{
// The offer must score at least the set's item score divided by the margin (0.85 = 17.6 % better): the swap's margin
// read the other way round, the same tuning value. A set slot that scores 0 or less (or is empty) takes any offer that
// scores above 0.
inline bool BuyBeats(float offerScore, float setScore, float margin)
{
    if (setScore <= 0.0f)
        return offerScore > 0.0f;

    return offerScore >= setScore / margin;
}

// Who buys a PvP set at the vendors (arena ladder VL23): a bot that has a piece of one, is in an arena team, or plays
// battlegrounds, at any level
struct SetWish
{
    bool hasPiece = false;
    bool arenaTeam = false;
    bool battlegrounds = false;
};
constexpr bool WantsSet(SetWish const& wish) { return wish.hasPiece || wish.arenaTeam || wish.battlegrounds; }

// The lowest required level of the PvP gear a level still buys: the gear of an earlier level cap is left behind
constexpr uint8_t LevelFloor(uint32_t level) { return level > 70 ? 71 : level > 60 ? 61 : 0; }

// The levels a bought piece must last before the vendors sell a better one for its slot. Their steps lie ten levels
// apart, so a bot buys in the first half of a step and saves in the second half; a bot plays hours for each level
constexpr uint8_t BUY_KEEP_LEVELS = 5;

enum class BuySkip : uint8_t
{
    None,            // picked
    Unusable,        // the bot cannot wear it
    Level,           // below the item's required level
    Outgrown,        // gear of an earlier level cap (LevelFloor)
    Soon,            // a better piece for the slot is sold within BUY_KEEP_LEVELS levels
    Tier,            // the item's step is not open
    Reputation,      // the vendor's reputation rank is not reached
    Rating,          // the personal arena rating asked is not reached
    BelowThreshold,  // does not beat the set's item by the margin
    BeyondCurrency,  // honor, arena points, marks or gold: the wallet (after the earlier picks) cannot pay
    SlotTaken,       // an earlier pick takes the slot (it has the larger gain)
    SamePair,        // the slot holds it already, a unique item the pair's other slot holds, or the
                     // trinket that frees from control is in the way
    Group,           // an off hand next to a two-hander, or a two-hander over a taken off hand
};

struct BuyItem  // the set's item of a slot (entry 0: empty)
{
    uint32_t entry = 0;
    uint8_t invType = 0;
    float score = 0.0f;    // by the PvP weights of the bot's PvP spec, resilience counted
    bool ccBreak = false;  // the trinket that frees from control
};

struct BuyCost
{
    uint32_t honor = 0;
    uint32_t arenaPoints = 0;
    uint32_t gold = 0;                                 // copper charged (BuyPriceRules::GoldCharged)
    std::vector<std::pair<uint32_t, uint32_t>> marks;  // item, count
};

struct BuyOffer
{
    uint32_t entry = 0;
    uint8_t invType = 0;
    float score = 0.0f;
    BuyCost cost;
    uint32_t arenaRating = 0;  // personal rating asked (GetMaxPersonalArenaRatingRequirement)
    uint8_t reqLevel = 0;
    uint8_t nextLevel = 0;    // the level of the next better piece the vendors sell for the slot; 0: none
    uint32_t repFaction = 0;  // 0: none
    int repRank = 0;
    bool usable = true;
    bool unique = false;  // the bot can have one of it only
    bool ccBreak = false;
    bool offHandGrip = false;  // a two-hander Titan's Grip holds in the off hand
    uint8_t tier = 0;
    uint32_t vendor = 0;  // npc entry, 0 unknown
};

struct BuyBot
{
    std::array<BuyItem, SWAP_SLOTS> set;  // the PvP set: the store's set-1 items and the worn set-3 items
    BuyCost wallet;                       // what the bot holds (honor, arena points, gold, marks by item)
    uint32_t rating = 0;
    uint8_t level = 0;
    std::vector<std::pair<uint32_t, int>> reputation;  // faction, rank (a missing faction: no standing)
    uint8_t openTier = 0;                              // the highest open step's tier index
    bool canDualWield = false;
    bool titanGrip = false;
};

struct BuyVerdict  // one per offer, in offer order
{
    uint32_t entry = 0;
    BuySkip skip = BuySkip::None;
    uint8_t slot = SWAP_NONE;  // the slot taken (None) or the slot the offer was weighed against
    float gain = 0.0f;
};

struct BuyChoice
{
    uint32_t entry = 0;
    uint8_t slot = 0;
    float gain = 0.0f;
    BuyCost cost;
    uint32_t vendor = 0;
};

struct BuyPick
{
    std::vector<BuyChoice> picks;  // in the order taken: largest gain first
    std::vector<BuyVerdict> verdicts;
};

// WLO6b: a spawn of a vendor that sells PvP gear (the planner's service index), usable: it trades with the bot
struct VendorSpawn
{
    uint32_t entry = 0;
    uint32_t mapId = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    bool usable = false;
};
constexpr std::size_t NO_VENDOR = SIZE_MAX;

// WLO6b: the spawn a pick names among the usable spawns of the entries that sell the item at its price: the nearest on
// the bot's map, else the first on another map (in the spawns' order); NO_VENDOR when none
inline std::size_t ChooseVendor(std::vector<VendorSpawn> const& spawns, std::vector<uint32_t> const& sellers,
                                uint32_t mapId, float x, float y, float z)
{
    std::size_t best = NO_VENDOR;
    float bestDistance = 0.0f;
    bool bestHere = false;
    for (std::size_t i = 0; i < spawns.size(); ++i)
    {
        VendorSpawn const& spawn = spawns[i];
        if (!spawn.usable || std::find(sellers.begin(), sellers.end(), spawn.entry) == sellers.end())
            continue;

        bool const here = spawn.mapId == mapId;
        float const dx = spawn.x - x;
        float const dy = spawn.y - y;
        float const dz = spawn.z - z;
        float const distance = dx * dx + dy * dy + dz * dz;
        if (best == NO_VENDOR || (here && (!bestHere || distance < bestDistance)))
        {
            best = i;
            bestDistance = distance;
            bestHere = here;
        }
    }
    return best;
}

namespace BuyDetail
{
// The slots an item of that InventoryType can take (the second SWAP_NONE: only one)
inline std::array<uint8_t, 2> SlotsOf(uint8_t invType, bool canDualWield, bool offHandGrip)
{
    switch (invType)
    {
        case 1:
            return {0, SWAP_NONE};
        case 2:
            return {1, SWAP_NONE};
        case 3:
            return {2, SWAP_NONE};
        case 5:
        case 20:
            return {4, SWAP_NONE};
        case 6:
            return {5, SWAP_NONE};
        case 7:
            return {6, SWAP_NONE};
        case 8:
            return {7, SWAP_NONE};
        case 9:
            return {8, SWAP_NONE};
        case 10:
            return {9, SWAP_NONE};
        case 11:
            return {SWAP_FINGER1, SWAP_FINGER2};
        case 12:
            return {SWAP_TRINKET1, SWAP_TRINKET2};
        case SWAP_INVTYPE_ONE_HAND:
            return {SWAP_MAIN_HAND, canDualWield ? SWAP_OFF_HAND : SWAP_NONE};
        case SWAP_INVTYPE_TWO_HAND:
            return {SWAP_MAIN_HAND, offHandGrip ? SWAP_OFF_HAND : SWAP_NONE};
        case SWAP_INVTYPE_MAIN_HAND:
            return {SWAP_MAIN_HAND, SWAP_NONE};
        case SWAP_INVTYPE_SHIELD:
        case SWAP_INVTYPE_OFF_HAND:
        case SWAP_INVTYPE_HOLDABLE:
            return {SWAP_OFF_HAND, SWAP_NONE};
        case 15:
        case 25:
        case 26:
        case 28:
            return {17, SWAP_NONE};
        case 16:
            return {14, SWAP_NONE};
        default:
            return {SWAP_NONE, SWAP_NONE};
    }
}

inline bool Holds(std::vector<std::pair<uint32_t, uint32_t>> const& marks, uint32_t item)
{
    for (auto const& mark : marks)
        if (mark.first == item)
            return true;

    return false;
}

inline uint32_t MarksHeld(BuyCost const& wallet, uint32_t item)
{
    for (auto const& mark : wallet.marks)
        if (mark.first == item)
            return mark.second;

    return 0;
}

inline bool Affordable(BuyCost const& wallet, BuyCost const& cost)
{
    if (wallet.honor < cost.honor || wallet.arenaPoints < cost.arenaPoints || wallet.gold < cost.gold)
        return false;

    for (auto const& mark : cost.marks)
        if (MarksHeld(wallet, mark.first) < mark.second)
            return false;

    return true;
}

inline void Pay(BuyCost& wallet, BuyCost const& cost)
{
    wallet.honor -= cost.honor;
    wallet.arenaPoints -= cost.arenaPoints;
    wallet.gold -= cost.gold;
    for (auto const& mark : cost.marks)
        for (auto& held : wallet.marks)
            if (held.first == mark.first)
                held.second -= mark.second;
}

inline bool RankReached(BuyBot const& bot, BuyOffer const& offer)
{
    if (!offer.repFaction)
        return true;

    for (auto const& standing : bot.reputation)
        if (standing.first == offer.repFaction)
            return standing.second >= offer.repRank;

    return false;
}

// What the offer replaces in a slot: its set item (a two-hander also the off hand's)
inline float ReplacedScore(BuyBot const& bot, BuyOffer const& offer, uint8_t slot)
{
    float score = std::max(bot.set[slot].score, 0.0f);
    if (offer.invType == SWAP_INVTYPE_TWO_HAND && slot == SWAP_MAIN_HAND && !bot.titanGrip)
        score += std::max(bot.set[SWAP_OFF_HAND].score, 0.0f);

    return score;
}

// The trinket that frees from control keeps its slot, whatever another one's stats: a set never loses its last one, and
// one that has one takes no second
inline bool TrinketFits(std::array<bool, SWAP_SLOTS> const& ccBreakAt, bool ccBreak, uint8_t slot)
{
    if (slot != SWAP_TRINKET1 && slot != SWAP_TRINKET2)
        return true;

    bool const other = ccBreakAt[slot == SWAP_TRINKET1 ? SWAP_TRINKET2 : SWAP_TRINKET1];
    return ccBreak ? ccBreakAt[slot] || !other : !ccBreakAt[slot] || other;
}

// No trinket slot of the set holds the trinket that frees from control: an offer of it is bought whatever its stats
inline bool FirstBreaker(std::array<bool, SWAP_SLOTS> const& ccBreakAt, BuyOffer const& offer)
{
    return offer.ccBreak && !ccBreakAt[SWAP_TRINKET1] && !ccBreakAt[SWAP_TRINKET2];
}

inline bool TwoHander(uint8_t invType) { return invType == SWAP_INVTYPE_TWO_HAND; }
}  // namespace BuyDetail

// Below the cap (VL23): why an offer is not worth its honor at the bot's level. The first trinket that frees from
// control is always worth it: no level makes it useless
inline BuySkip SkipByLevel(uint8_t level, BuyOffer const& offer, bool firstBreaker)
{
    if (level < offer.reqLevel)
        return BuySkip::Level;

    if (firstBreaker)
        return BuySkip::None;

    if (offer.reqLevel < LevelFloor(level))
        return BuySkip::Outgrown;

    return offer.nextLevel && offer.nextLevel < level + BUY_KEEP_LEVELS ? BuySkip::Soon : BuySkip::None;
}

// The picks of one bot over the offers, `margin` the swap's margin. Pure: the same inputs give the same picks.
// Static checks first (usable, level, step, reputation, rating, the margin against the best slot), then the offers by
// gain (the trinket that frees from control first while the set has none, whatever its stats; then the largest, ties:
// the lower gold, then honor + arena points, then the entry), each paid from what the
// earlier picks left, one pick per slot, a ring or trinket on the weaker of its two slots
inline BuyPick PickBuys(BuyBot const& bot, std::vector<BuyOffer> const& offers, float margin = SWAP_MARGIN)
{
    BuyPick result;
    result.verdicts.resize(offers.size());
    struct Candidate
    {
        std::size_t offer = 0;
        float gain = 0.0f;
    };
    std::array<bool, SWAP_SLOTS> ccBreakAt{};
    for (uint8_t slot = 0; slot < SWAP_SLOTS; ++slot)
        ccBreakAt[slot] = bot.set[slot].ccBreak;

    std::vector<Candidate> candidates;
    for (std::size_t i = 0; i < offers.size(); ++i)
    {
        BuyOffer const& offer = offers[i];
        BuyVerdict& verdict = result.verdicts[i];
        verdict.entry = offer.entry;
        std::array<uint8_t, 2> const slots =
            BuyDetail::SlotsOf(offer.invType, bot.canDualWield, bot.titanGrip && offer.offHandGrip);
        if (slots[0] == SWAP_NONE || !offer.usable)
            verdict.skip = BuySkip::Unusable;
        else if (BuySkip const level = SkipByLevel(bot.level, offer, BuyDetail::FirstBreaker(ccBreakAt, offer));
                 level != BuySkip::None)
            verdict.skip = level;
        else if (offer.tier > bot.openTier)
            verdict.skip = BuySkip::Tier;
        else if (!BuyDetail::RankReached(bot, offer))
            verdict.skip = BuySkip::Reputation;
        else if (bot.rating < offer.arenaRating)
            verdict.skip = BuySkip::Rating;
        else
        {
            bool beats = false;
            float best = 0.0f;
            for (uint8_t slot : slots)
            {
                if (slot == SWAP_NONE || !BuyDetail::TrinketFits(ccBreakAt, offer.ccBreak, slot))
                    continue;

                float const replaced = BuyDetail::ReplacedScore(bot, offer, slot);
                if (BuyDetail::FirstBreaker(ccBreakAt, offer) || BuyBeats(offer.score, replaced, margin))
                {
                    if (!beats || offer.score - replaced > best)
                    {
                        best = offer.score - replaced;
                        verdict.slot = slot;
                    }
                    beats = true;
                }
            }
            if (!beats)
                verdict.skip = BuySkip::BelowThreshold;
            else
            {
                verdict.gain = best;
                candidates.push_back({i, best});
            }
        }
    }

    std::sort(candidates.begin(), candidates.end(),
              [&offers, &ccBreakAt](Candidate const& a, Candidate const& b)
              {
                  bool const breakerA = BuyDetail::FirstBreaker(ccBreakAt, offers[a.offer]);
                  if (breakerA != BuyDetail::FirstBreaker(ccBreakAt, offers[b.offer]))
                      return breakerA;

                  if (a.gain != b.gain)
                      return a.gain > b.gain;

                  BuyOffer const& x = offers[a.offer];
                  BuyOffer const& y = offers[b.offer];
                  if (x.cost.gold != y.cost.gold)
                      return x.cost.gold < y.cost.gold;

                  if (x.cost.honor + x.cost.arenaPoints != y.cost.honor + y.cost.arenaPoints)
                      return x.cost.honor + x.cost.arenaPoints < y.cost.honor + y.cost.arenaPoints;

                  return x.entry < y.entry;
              });

    std::array<bool, SWAP_SLOTS> taken{};
    std::array<uint32_t, SWAP_SLOTS> entryAt{};  // the set's entry or the pick's
    std::array<uint8_t, SWAP_SLOTS> typeAt{};
    for (uint8_t slot = 0; slot < SWAP_SLOTS; ++slot)
    {
        entryAt[slot] = bot.set[slot].entry;
        typeAt[slot] = bot.set[slot].invType;
    }
    BuyCost wallet = bot.wallet;
    for (Candidate const& candidate : candidates)
    {
        BuyOffer const& offer = offers[candidate.offer];
        BuyVerdict& verdict = result.verdicts[candidate.offer];
        std::array<uint8_t, 2> const slots =
            BuyDetail::SlotsOf(offer.invType, bot.canDualWield, bot.titanGrip && offer.offHandGrip);
        uint8_t target = SWAP_NONE;
        float gain = 0.0f;
        BuySkip refusal = BuySkip::SlotTaken;
        for (uint8_t slot : slots)
        {
            if (slot == SWAP_NONE)
                continue;

            if (taken[slot])
                continue;

            if (!BuyDetail::TrinketFits(ccBreakAt, offer.ccBreak, slot))
            {
                refusal = BuySkip::SamePair;
                continue;
            }

            if (entryAt[slot] == offer.entry)
            {
                refusal = BuySkip::SamePair;  // the set holds it in that slot already
                continue;
            }

            uint8_t const other = slot == SWAP_FINGER1     ? SWAP_FINGER2
                                  : slot == SWAP_FINGER2   ? SWAP_FINGER1
                                  : slot == SWAP_TRINKET1  ? SWAP_TRINKET2
                                  : slot == SWAP_TRINKET2  ? SWAP_TRINKET1
                                  : slot == SWAP_MAIN_HAND ? SWAP_OFF_HAND
                                  : slot == SWAP_OFF_HAND  ? SWAP_MAIN_HAND
                                                           : SWAP_NONE;
            if (other != SWAP_NONE && offer.unique && entryAt[other] == offer.entry)
            {
                refusal = BuySkip::SamePair;
                continue;
            }
            if (slot == SWAP_OFF_HAND && !bot.titanGrip && BuyDetail::TwoHander(typeAt[SWAP_MAIN_HAND]))
            {
                refusal = BuySkip::Group;
                continue;
            }
            if (BuyDetail::TwoHander(offer.invType) && !bot.titanGrip && taken[SWAP_OFF_HAND])
            {
                refusal = BuySkip::Group;
                continue;
            }

            float const replaced = BuyDetail::ReplacedScore(bot, offer, slot);
            if (!BuyDetail::FirstBreaker(ccBreakAt, offer) && !BuyBeats(offer.score, replaced, margin))
            {
                refusal = BuySkip::BelowThreshold;
                continue;
            }
            if (target == SWAP_NONE || replaced < BuyDetail::ReplacedScore(bot, offer, target))
            {
                target = slot;
                gain = offer.score - replaced;
            }
        }
        if (target == SWAP_NONE)
        {
            verdict.skip = refusal;
            continue;
        }

        verdict.slot = target;
        verdict.gain = gain;
        if (!BuyDetail::Affordable(wallet, offer.cost))
        {
            verdict.skip = BuySkip::BeyondCurrency;
            continue;
        }

        BuyDetail::Pay(wallet, offer.cost);
        taken[target] = true;
        ccBreakAt[target] = offer.ccBreak;
        entryAt[target] = offer.entry;
        typeAt[target] = offer.invType;
        if (BuyDetail::TwoHander(offer.invType) && !bot.titanGrip)
            taken[SWAP_OFF_HAND] = true;

        result.picks.push_back({offer.entry, target, gain, offer.cost, offer.vendor});
    }
    return result;
}
}  // namespace LoadoutRules

#endif
