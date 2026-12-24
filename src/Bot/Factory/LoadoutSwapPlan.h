/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LOADOUTSWAPPLAN_H
#define _PLAYERBOT_LOADOUTSWAPPLAN_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

#include "LoadoutStoreRules.h"

// What goes on when a bot puts its PvP set on (loadouts WLO5a, R4, game-free): per slot group, which PvP item
// replaces which worn item, and the inverse for the way back. The caller computes every item's score (the PvP weights
// of the bot's PvP spec, resilience counted) and whether the bot can wear it; the rule compares numbers only.
// src/Bot/LoadoutSwap* (WLO5b) and tests/loadout-swap-selftest.cpp run the same code.
namespace LoadoutRules
{
constexpr uint8_t SWAP_SLOTS = LoadoutStoreRules::SLOTS;
constexpr uint8_t SWAP_NONE = 0xFF;
constexpr uint8_t SWAP_SHIRT = 3;
constexpr uint8_t SWAP_FINGER1 = 10;
constexpr uint8_t SWAP_FINGER2 = 11;
constexpr uint8_t SWAP_TRINKET1 = 12;
constexpr uint8_t SWAP_TRINKET2 = 13;
constexpr uint8_t SWAP_MAIN_HAND = 15;
constexpr uint8_t SWAP_OFF_HAND = 16;
constexpr uint8_t SWAP_TABARD = 18;
// the template's InventoryType values the weapon group tells apart
constexpr uint8_t SWAP_INVTYPE_ONE_HAND = 13;
constexpr uint8_t SWAP_INVTYPE_SHIELD = 14;
constexpr uint8_t SWAP_INVTYPE_TWO_HAND = 17;
constexpr uint8_t SWAP_INVTYPE_MAIN_HAND = 21;
constexpr uint8_t SWAP_INVTYPE_OFF_HAND = 22;
constexpr uint8_t SWAP_INVTYPE_HOLDABLE = 23;
// the tuning default of the margin: a PvP item stays off when it scores below this share of the worn item's score
constexpr float SWAP_MARGIN = 0.85f;

struct SwapItem  // one item, the facts the plan needs (empty: guid 0)
{
    uint64_t guid = 0;
    uint32_t entry = 0;
    uint8_t invType = 0;   // InventoryType of the template, only the weapon group reads it
    float score = 0.0f;    // by the PvP weights of the bot's PvP spec, resilience counted
    bool usable = true;    // the bot can wear it now (level, skill, class, armour proficiency)
    bool unique = false;   // unique-equipped: not two of one entry on a pair
    bool ccBreak = false;  // the trinket that frees from control
};

struct SwapState  // per slot: what is worn (PvE) and what the PvP set holds under that slot's key
{
    std::array<SwapItem, SWAP_SLOTS> worn;
    std::array<SwapItem, SWAP_SLOTS> pvp;
    bool canDualWield = false;  // the off hand may hold a one-hand weapon
    bool titanGrip = false;     // the off hand may hold a two-hander
};

struct SwapMove  // one slot that changes
{
    uint8_t wear = 0;          // the slot that takes the PvP item
    uint8_t from = SWAP_NONE;  // the PvP set's key the item comes from (differs from wear only for a crossed pair);
                               // SWAP_NONE: the slot ends empty (a two-hander displaced the off hand)
    uint64_t pvpGuid = 0;      // the item put on (0 with from SWAP_NONE)
    uint64_t pveGuid = 0;      // the worn item that goes to the store (0: the slot was empty)
};

struct SwapPlan  // ascending by wear slot; empty = nothing swaps
{
    std::vector<SwapMove> moves;
};

// The way back: each move says which PvE item returns to `wear` and which worn PvP item returns to the PvP set under
// `from` (where it came from, so a crossed pair is restored crossed back). Same shape as the plan, read the other way.
struct BackMove
{
    uint8_t wear = 0;         // the slot the PvP item comes off; the PvE item goes back on it
    uint8_t key = SWAP_NONE;  // the PvP set key the taken-off item returns to (SWAP_NONE: no PvP item was put on)
    uint64_t pvpGuid = 0;
    uint64_t pveGuid = 0;
};

struct BackPlan
{
    std::vector<BackMove> moves;
    std::vector<uint8_t> unmark;  // stale set-3 markers (BackOfRows): their rows go first
};

// The per-slot rule: a usable PvP item goes on unless it scores below the worn item's score (at least 0) times margin;
// an empty slot takes any usable item with a score of 0 or more
inline bool SwapGoesOn(SwapItem const& pvp, SwapItem const& worn, float margin)
{
    if (!pvp.guid || !pvp.usable)
        return false;

    float const wornScore = worn.guid ? std::max(worn.score, 0.0f) : 0.0f;
    return !(pvp.score < wornScore * margin);
}

namespace SwapDetail
{
inline float ScoreOf(SwapItem const& item) { return item.guid ? item.score : 0.0f; }

inline void AddMove(SwapPlan& plan, uint8_t wear, uint8_t from, SwapItem const& pvp, SwapItem const& worn)
{
    SwapMove move;
    move.wear = wear;
    move.from = from;
    move.pvpGuid = from == SWAP_NONE ? 0 : pvp.guid;
    move.pveGuid = worn.guid;
    plan.moves.push_back(move);
}

// Rings and trinkets: the PvP items (0-2, keyed a/b) are assigned to the pair's two wear slots; the assignment with
// the most slots that pass wins, then the higher sum of the resulting scores, then the straight one. Whatever the
// scores, the PvP set's trinket that frees from control goes on: over the weaker of the two that would be worn when
// neither is one. A worn one gives way only to its own kind
inline void PlanPair(SwapState const& state, uint8_t a, uint8_t b, float margin, SwapPlan& plan)
{
    bool const hasA = state.pvp[a].guid != 0;
    bool const hasB = state.pvp[b].guid != 0;
    if (!hasA && !hasB)
        return;

    std::array<std::array<uint8_t, 2>, 2> candidates;  // per candidate: the key put on slot a and on slot b
    if (hasA && hasB)
        candidates = {{{a, b}, {b, a}}};
    else
    {
        uint8_t const key = hasA ? a : b;
        if (hasA)
            candidates = {{{key, SWAP_NONE}, {SWAP_NONE, key}}};
        else
            candidates = {{{SWAP_NONE, key}, {key, SWAP_NONE}}};
    }

    std::array<uint8_t, 2> const wear = {a, b};
    auto const frees = [](SwapItem const& item) { return item.guid && item.ccBreak; };
    int bestPasses = -1;
    float bestSum = 0.0f;
    std::array<uint8_t, 2> best = {SWAP_NONE, SWAP_NONE};
    for (auto const& candidate : candidates)
    {
        std::array<SwapItem, 2> result;
        std::array<bool, 2> on = {false, false};
        int passes = 0;
        for (int i = 0; i < 2; ++i)
        {
            SwapItem const& worn = state.worn[wear[i]];
            result[i] = worn;
            bool const keeps = candidate[i] != SWAP_NONE && frees(worn) && !frees(state.pvp[candidate[i]]);
            if (candidate[i] != SWAP_NONE && !keeps && SwapGoesOn(state.pvp[candidate[i]], worn, margin))
            {
                on[i] = true;
                result[i] = state.pvp[candidate[i]];
                ++passes;
            }
        }

        if (result[0].guid && result[1].guid && result[0].entry == result[1].entry && result[0].unique &&
            result[1].unique)
            continue;  // two of one unique-equipped entry

        float const sum = ScoreOf(result[0]) + ScoreOf(result[1]);
        if (passes > bestPasses || (passes == bestPasses && sum > bestSum))
        {
            bestPasses = passes;
            bestSum = sum;
            best = {on[0] ? candidate[0] : SWAP_NONE, on[1] ? candidate[1] : SWAP_NONE};
        }
    }

    auto const inSlot = [&](int i) -> SwapItem const&
    { return best[i] != SWAP_NONE ? state.pvp[best[i]] : state.worn[wear[i]]; };
    if (!frees(inSlot(0)) && !frees(inSlot(1)))
    {
        uint8_t breaker = SWAP_NONE;
        for (uint8_t key : wear)
            if (frees(state.pvp[key]) && state.pvp[key].usable &&
                (breaker == SWAP_NONE || state.pvp[key].score > state.pvp[breaker].score))
                breaker = key;

        if (breaker != SWAP_NONE)
            best[ScoreOf(inSlot(1)) < ScoreOf(inSlot(0)) ? 1 : 0] = breaker;
    }

    for (int i = 0; i < 2; ++i)
        if (best[i] != SWAP_NONE)
            AddMove(plan, wear[i], best[i], state.pvp[best[i]], state.worn[wear[i]]);
}

// What the core refuses in the off hand beside this main hand
inline bool OffHandLegal(SwapState const& state, SwapItem const& main, SwapItem const& off)
{
    if (main.guid && main.invType == SWAP_INVTYPE_TWO_HAND && !state.titanGrip)
        return false;

    switch (off.invType)
    {
        case SWAP_INVTYPE_SHIELD:
        case SWAP_INVTYPE_HOLDABLE:
            return true;
        case SWAP_INVTYPE_ONE_HAND:
        case SWAP_INVTYPE_OFF_HAND:
            return state.canDualWield;
        case SWAP_INVTYPE_TWO_HAND:
            return state.titanGrip;
        default:
            return false;
    }
}

// Main hand and off hand are one choice: the PvP weapons on their slots (a PvE weapon stays in a hand without one),
// what that makes illegal dropped, then the sums of both hands compared by the margin
inline void PlanWeapons(SwapState const& state, float margin, SwapPlan& plan)
{
    SwapItem const& wornMain = state.worn[SWAP_MAIN_HAND];
    SwapItem const& wornOff = state.worn[SWAP_OFF_HAND];
    SwapItem const& pvpMain = state.pvp[SWAP_MAIN_HAND];
    SwapItem const& pvpOff = state.pvp[SWAP_OFF_HAND];
    bool const mainOn = pvpMain.guid && pvpMain.usable;
    bool const offOn = pvpOff.guid && pvpOff.usable;
    if (!mainOn && !offOn)
        return;

    SwapItem const newMain = mainOn ? pvpMain : wornMain;
    SwapItem newOff = offOn ? pvpOff : wornOff;
    if (newOff.guid && !OffHandLegal(state, newMain, newOff))
        newOff = SwapItem();

    float const pvpSum = ScoreOf(newMain) + ScoreOf(newOff);
    float const pveSum = ScoreOf(wornMain) + ScoreOf(wornOff);
    if (pvpSum < std::max(pveSum, 0.0f) * margin)
        return;

    if (newMain.guid != wornMain.guid)
        AddMove(plan, SWAP_MAIN_HAND, SWAP_MAIN_HAND, newMain, wornMain);
    if (newOff.guid != wornOff.guid)
        AddMove(plan, SWAP_OFF_HAND, newOff.guid ? SWAP_OFF_HAND : SWAP_NONE, newOff, wornOff);
}
}  // namespace SwapDetail

// Per slot group, which PvP item goes on. Pure: the same state and margin give the same plan.
inline SwapPlan PlanSwap(SwapState const& state, float margin = SWAP_MARGIN)
{
    SwapPlan plan;
    for (uint8_t slot = 0; slot < SWAP_SLOTS; ++slot)
    {
        if (slot == SWAP_SHIRT || slot == SWAP_TABARD || slot == SWAP_FINGER1 || slot == SWAP_FINGER2 ||
            slot == SWAP_TRINKET1 || slot == SWAP_TRINKET2 || slot == SWAP_MAIN_HAND || slot == SWAP_OFF_HAND)
            continue;

        if (SwapGoesOn(state.pvp[slot], state.worn[slot], margin))
            SwapDetail::AddMove(plan, slot, slot, state.pvp[slot], state.worn[slot]);
    }

    SwapDetail::PlanPair(state, SWAP_FINGER1, SWAP_FINGER2, margin, plan);
    SwapDetail::PlanPair(state, SWAP_TRINKET1, SWAP_TRINKET2, margin, plan);
    SwapDetail::PlanWeapons(state, margin, plan);
    std::sort(plan.moves.begin(), plan.moves.end(),
              [](SwapMove const& x, SwapMove const& y) { return x.wear < y.wear; });
    return plan;
}

// The inverse: the PvE item returns to `wear`, the PvP item to the PvP set under the key it came from
inline BackPlan PlanBack(SwapPlan const& plan)
{
    BackPlan back;
    for (SwapMove const& move : plan.moves)
    {
        BackMove step;
        step.wear = move.wear;
        step.key = move.from;
        step.pvpGuid = move.pvpGuid;
        step.pveGuid = move.pveGuid;
        back.moves.push_back(step);
    }
    return back;
}
}  // namespace LoadoutRules

#endif
