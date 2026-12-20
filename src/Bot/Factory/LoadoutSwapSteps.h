/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LOADOUTSWAPSTEPS_H
#define _PLAYERBOT_LOADOUTSWAPSTEPS_H

#include <array>
#include <cstdint>
#include <vector>

#include "LoadoutRules.h"
#include "LoadoutStoreRules.h"
#include "LoadoutSwapPlan.h"

// How the swap carries a plan out on the loadout store (loadouts WLO5b, R4, game-free): when the gear alone makes a
// swap due, the order of the store's primitives in each direction, and the way back from the store's rows when the
// executed plan is not known. src/Bot/LoadoutSwap.cpp and tests/loadout-swap-selftest.cpp run the same code.
namespace LoadoutRules
{
// The gear matches the place: elsewhere no PvP set is worn; on a battleground or arena map it is worn, or the bot
// keeps no PvP item to put on
constexpr bool GearMatches(uint8_t want, bool wearsPvp, bool holdsPvp)
{
    return want ? (wearsPvp || !holdsPvp) : !wearsPvp;
}

// The swap's decision with the gear: the group decides as SwapStepOf; when the group is right but the gear is not (a
// way back that failed, a stop between the two halves), the gear alone is due under the same checks of the bot
// being able (a led bot is never touched)
constexpr SwapStep SwapStepOf(SwapInput const& in, bool gearMatches)
{
    if (!in.owned || in.want != in.active || gearMatches)
        return SwapStepOf(in);

    SwapInput gear = in;
    gear.active = in.want ? 0 : 1;
    gear.groups = 2;  // the gear's swap needs no second group
    return SwapStepOf(gear);
}

// The row of a swap whose store primitives the core refused (amount = the slots that did not move)
constexpr char const* SwapMismatchSource(uint8_t want) { return want ? "pvp mismatch" : "pve mismatch"; }

// One store primitive of a swap, in order
enum class GearOp : uint8_t
{
    TakeOff,   // LoadoutStore::Store(slot -> set, key)
    PutOn,     // LoadoutStore::Restore(set, key -> slot)
    Mark,      // LoadoutStore::Mark(slot): a PvP item is worn there
    Unmark,    // LoadoutStore::Unmark(slot): the way back drops a stale marker (its item is not worn there)
    Activate,  // the way back: the PvE talent group is activated here (between the take-offs and the put-ons)
};

struct GearStep
{
    GearOp op = GearOp::TakeOff;
    uint8_t slot = 0;
    uint8_t set = 0;
    uint8_t key = 0;
};

// The PvP set goes on (after the PvP group is active; the plan is scored under it): every take-off first, then every
// put-on with its marker. A two-hander needs the off hand empty and a crossed pair both slots free, so the order is
// not slot by slot
inline std::vector<GearStep> EnterSteps(SwapPlan const& plan)
{
    std::vector<GearStep> steps;
    for (SwapMove const& move : plan.moves)
        if (move.pveGuid)
            steps.push_back({GearOp::TakeOff, move.wear, LoadoutStoreRules::PVE_SET, move.wear});

    for (SwapMove const& move : plan.moves)
        if (move.from != SWAP_NONE)
        {
            steps.push_back({GearOp::PutOn, move.wear, LoadoutStoreRules::PVP_SET, move.from});
            steps.push_back({GearOp::Mark, move.wear, LoadoutStoreRules::PVP_WORN_SET, move.wear});
        }

    return steps;
}

// The PvE set comes back: the stale markers dropped, every PvP item off (its marker goes with it), the PvE group
// activated, then every PvE item on. The core judges a PvE weapon by the group it belongs to (dual wield, Titan's Grip:
// CanEquipItem), and the activation finds no PvP off hand it would have to unequip into the bags
// (Player::AutoUnequipOffhandIfNeed)
inline std::vector<GearStep> LeaveSteps(BackPlan const& back)
{
    std::vector<GearStep> steps;
    for (uint8_t slot : back.unmark)
        steps.push_back({GearOp::Unmark, slot, LoadoutStoreRules::PVP_WORN_SET, slot});

    for (BackMove const& move : back.moves)
        if (move.key != SWAP_NONE)
            steps.push_back({GearOp::TakeOff, move.wear, LoadoutStoreRules::PVP_SET, move.key});

    steps.push_back({GearOp::Activate, 0, 0, 0});
    for (BackMove const& move : back.moves)
        if (move.pveGuid)
            steps.push_back({GearOp::PutOn, move.wear, LoadoutStoreRules::PVE_SET, move.wear});

    return steps;
}

// What the store's rows say while the PvP set is worn, per slot: the marked PvP item worn there (set 3), the PvE item
// it displaced (set 2, key = slot), which PvP keys still hold an item (set 1), and the stale markers (a set-3 row whose
// item is not worn on its slot: a refused take-off or put-on, a crash; WearsPvpSet would hold on them for good)
struct BackRows
{
    std::array<uint64_t, SWAP_SLOTS> marked{};
    std::array<bool, SWAP_SLOTS> staleMark{};
    std::array<uint64_t, SWAP_SLOTS> pve{};
    std::array<bool, SWAP_SLOTS> keyHeld{};
};

inline uint8_t PairPartner(uint8_t slot)
{
    switch (slot)
    {
        case SWAP_FINGER1:
            return SWAP_FINGER2;
        case SWAP_FINGER2:
            return SWAP_FINGER1;
        case SWAP_TRINKET1:
            return SWAP_TRINKET2;
        case SWAP_TRINKET2:
            return SWAP_TRINKET1;
        default:
            return SWAP_NONE;
    }
}

// The way back from the rows: every slot with a marker or a displaced PvE item; a stale marker is dropped. A worn PvP
// item returns under the key the executed plan took it from (`executed`: PlanBack of it, matched by slot and item);
// without it (a restart) under its worn slot's key, or the pair partner's when that key holds a PvP item that stayed
// off (a crossed put-on of one item). Two crossed items both worn return straight: the pair rule puts the same items on
// the same slots again (the straight order wins its ties), so only the keys' order differs
inline BackPlan BackOfRows(BackRows const& rows, BackPlan const& executed)
{
    BackPlan back;
    for (uint8_t slot = 0; slot < SWAP_SLOTS; ++slot)
    {
        if (rows.staleMark[slot])
            back.unmark.push_back(slot);

        if (!rows.marked[slot] && !rows.pve[slot])
            continue;

        BackMove move;
        move.wear = slot;
        move.pvpGuid = rows.marked[slot];
        move.pveGuid = rows.pve[slot];
        if (move.pvpGuid)
        {
            move.key = slot;
            bool known = false;
            for (BackMove const& done : executed.moves)
                if (done.wear == slot && done.pvpGuid == move.pvpGuid && done.key != SWAP_NONE)
                {
                    move.key = done.key;
                    known = true;
                }

            uint8_t const partner = PairPartner(slot);
            if (!known && rows.keyHeld[slot] && partner != SWAP_NONE && !rows.keyHeld[partner])
                move.key = partner;
        }
        back.moves.push_back(move);
    }
    return back;
}
}  // namespace LoadoutRules

#endif
