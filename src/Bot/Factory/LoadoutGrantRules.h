/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LOADOUTGRANTRULES_H
#define _PLAYERBOT_LOADOUTGRANTRULES_H

#include <array>
#include <cstdint>
#include <vector>

#include "LoadoutStoreRules.h"

// Loadouts WLO7 (R4, game-free): the ladder's PvP set on a test server. On an arena server (Playerbots.Ladder.Role 2)
// and on a lab (its Ladder.ServerId starts with "lab"), never on main, a ladder bot's loadout (PvpTestShop's memory:
// DecideBuys' choice, or the base tier built at a first login) is put into the loadout store's set 1 by the test-only
// grant, which the context swap wears at the arrival and takes off at the leave like any bot's PvP set. The grant runs
// at the login (the hosting), at each match entry and after a purchase or a season reset; while the bot wears its PvP
// set it waits for the next of them. PvpTestShop's grant and tests/loadout-grant-selftest.cpp run the same code.
namespace LoadoutGrantRules
{
enum class Gate : uint8_t
{
    Grant,
    Off,            // PvP gear is off or has no catalogue
    NotLadder,      // not a random bot at the maximum level in an arena team
    NotTestServer,  // main (Ladder.Role 1), or a server that is neither an arena server nor a lab
    Away,           // a member of a departing team (its logouts have started)
    Worn,           // the bot wears its PvP set: the grant waits for the next login, match entry or purchase
    NoLoadout,      // memory holds no loadout for the bot
};

struct GateInput
{
    bool loaded = false;
    bool ladderBot = false;
    bool mainRole = false;   // Playerbots.Ladder.Role 1
    bool arenaRole = false;  // Playerbots.Ladder.Role 2
    bool labServer = false;  // Playerbots.Ladder.ServerId starts with "lab"
    bool away = false;
    bool wearsPvp = false;  // the store's rows of set 2 or 3
    bool loadout = false;
};

// The character's arena team slots (2v2, 3v3, 5v5). The core's MAX_ARENA_SLOT is 4: a fourth slot that custom arena
// modules fill through a script hook. Unhooked, Player::GetArenaTeamId(3) reads the update field after the team info,
// the honor points, so a loop to MAX_ARENA_SLOT made every bot with honor an arena team member (WLO7c)
constexpr uint8_t ARENA_TEAM_SLOTS = 3;

// In an arena team: teamIds by slot (Player::GetArenaTeamId or the cache's ArenaTeamId); entries past
// ARENA_TEAM_SLOTS are not team ids and are not read
template <size_t N>
inline bool InArenaTeam(std::array<uint32_t, N> const& teamIds)
{
    static_assert(N >= ARENA_TEAM_SLOTS);
    for (uint8_t slot = 0; slot < ARENA_TEAM_SLOTS; ++slot)
        if (teamIds[slot])
            return true;

    return false;
}

// A ladder bot: a random bot at the maximum level in an arena team
template <size_t N>
inline bool LadderBot(bool maxLevelRandomBot, std::array<uint32_t, N> const& teamIds)
{
    return maxLevelRandomBot && InArenaTeam(teamIds);
}

// A server whose ladder bots get their PvP set from the grant (the old worn-rows path never runs there)
inline bool TestServer(bool mainRole, bool arenaRole, bool labServer) { return !mainRole && (arenaRole || labServer); }

inline Gate GateOf(GateInput const& in)
{
    if (!in.loaded)
        return Gate::Off;
    if (!TestServer(in.mainRole, in.arenaRole, in.labServer))
        return Gate::NotTestServer;
    if (!in.ladderBot)
        return Gate::NotLadder;
    if (in.away)
        return Gate::Away;
    if (in.wearsPvp)
        return Gate::Worn;
    return in.loadout ? Gate::Grant : Gate::NoLoadout;
}

// The PvP purchase's vendor trip (WLO6b) where the ladder grants: a ladder bot's PvP set has one owner there, the
// ladder (DecideBuys' choice through the grant, which would discard a bought item), so it gets no vendor pick; on main
// and for every other bot nothing changes
inline bool BuysAtVendor(bool grantServer, bool ladderBot) { return !(grantServer && ladderBot); }

// A test server's PvP purchase is virtual (WLO.15): it raises the bot's spent total kept on that server (two lasting
// bot events, honor and arena points) and leaves the character's points as they are, so the ladder's return copies
// only what the bot earned. The wallet is the points less that total, never below 0: a copied-in value below the
// total buys nothing until the bot earns more (what earlier returns took is not given back).
constexpr std::array<char const*, 2> SpentEvent = {"pvp_spent_honor", "pvp_spent_arena"};

struct Spent
{
    uint32_t Honor = 0;
    uint32_t ArenaPoints = 0;
};

inline uint32_t WalletOf(uint32_t points, uint32_t spent) { return points > spent ? points - spent : 0; }

inline uint32_t SpentAfter(uint32_t spent, uint32_t price)
{
    return price > UINT32_MAX - spent ? UINT32_MAX : spent + price;
}

// A purchase's only currency effect: the total rises by the price (the points are not an input, so they stay)
inline Spent Paid(Spent const& spent, uint32_t honor, uint32_t arenaPoints)
{
    Spent after;
    after.Honor = SpentAfter(spent.Honor, honor);
    after.ArenaPoints = SpentAfter(spent.ArenaPoints, arenaPoints);
    return after;
}

// The equipment slots whose items depend on each other: two rings, two trinkets (a unique item twice), the main and
// the off hand (a two-hander's empty off hand)
constexpr std::array<std::array<uint8_t, 2>, 3> PAIRED_SLOTS = {{{10, 11}, {12, 13}, {15, 16}}};

// Loadouts WLO8c: the loadout memory builds for a ladder bot (PvpTestShop::EnsureLoadout), from the base tier with its
// stored PvP set (store set 1) laid over it. stored: the keys whose stored item is a catalogue item. A slot takes the
// stored item where there is one, else the base tier's; a pair takes both slots from the store when the store holds
// either, so a set from main with single bought pieces gets the base tier for the rest without a ring or trinket twice
// or a base off hand beside a stored two-hander. Returns, per slot, whether the stored item is taken.
inline std::array<bool, LoadoutStoreRules::SLOTS> StoredSlotsOf(
    std::array<bool, LoadoutStoreRules::SLOTS> const& stored)
{
    std::array<bool, LoadoutStoreRules::SLOTS> take = stored;
    for (std::array<uint8_t, 2> const& pair : PAIRED_SLOTS)
        if (stored[pair[0]] || stored[pair[1]])
            take[pair[0]] = take[pair[1]] = true;

    return take;
}

// The loadout memory is built only while the bot wears its PvE set: while the PvP set is worn its items are outside
// set 1 (in set 3 and on the bot), so a loadout read then would lack them and the next grant would discard them
inline bool BuildsLoadout(bool wearsPvp) { return !wearsPvp; }

inline char const* GateName(Gate gate)
{
    switch (gate)
    {
        case Gate::Grant:
            return "grant";
        case Gate::Off:
            return "pvp gear off";
        case Gate::NotLadder:
            return "not a ladder bot";
        case Gate::NotTestServer:
            return "not a test server";
        case Gate::Away:
            return "its team departs";
        case Gate::Worn:
            return "wears its PvP set";
        case Gate::NoLoadout:
            return "no loadout";
    }
    return "?";
}

// One key of set 1 (the equipment slot the item goes on): stored is the entry the set holds under it (0: none), wanted
// the loadout's entry for that slot (0: none). The set becomes the loadout: an equal entry stays, so a second hosting,
// a login or a purchase of another slot creates nothing; a different one is replaced; a key the loadout leaves empty
// is discarded (a two-hander's empty off hand)
enum class SlotAction : uint8_t
{
    Keep,
    Add,
    Replace,  // the stored item discarded, then the new one added (two batches: LoadoutStoreRules::OneBatchReplaces)
    Discard,
};

inline SlotAction SlotActionOf(uint32_t stored, uint32_t wanted)
{
    if (stored == wanted)
        return SlotAction::Keep;
    if (!wanted)
        return SlotAction::Discard;
    return stored ? SlotAction::Replace : SlotAction::Add;
}

struct SlotPlan
{
    uint8_t key = 0;
    SlotAction action = SlotAction::Keep;
    uint32_t entry = 0;  // the wanted entry (Add, Replace)
};

// Every key whose action is not Keep, ascending
inline std::vector<SlotPlan> PlanOf(std::array<uint32_t, LoadoutStoreRules::SLOTS> const& stored,
                                    std::array<uint32_t, LoadoutStoreRules::SLOTS> const& wanted)
{
    std::vector<SlotPlan> plan;
    for (uint8_t key = 0; key < LoadoutStoreRules::SLOTS; ++key)
    {
        SlotAction const action = SlotActionOf(stored[key], wanted[key]);
        if (action != SlotAction::Keep)
            plan.push_back({key, action, wanted[key]});
    }

    return plan;
}

// LoadoutStore::Discard (test-only, the grant and fixture pvpset): the item stored under a set-1 key destroyed. Its
// writes: the item row's delete in the characters transaction, then the store row's delete (BatchWrites' order), so a
// stop between the two leaves a store row without an item row, which the load drops (Load::NoItemRow), never an item
// that no table names
enum class DiscardStep : uint8_t
{
    Discard,
    NotRandom,
    NotInWorld,
    NotPvpSet,  // only set 1: a PvE item (set 2) or a test set's (set 0) is never destroyed
    NotStored,
    WearsPvp,  // the PvP set is worn: set 1 waits for the way back
};

struct DiscardInput
{
    bool random = false;
    bool inWorld = false;
    uint8_t set = LoadoutStoreRules::PVP_SET;
    bool stored = false;
    bool wearsPvp = false;
};

inline DiscardStep DiscardStepOf(DiscardInput const& in)
{
    if (!in.random)
        return DiscardStep::NotRandom;
    if (!in.inWorld)
        return DiscardStep::NotInWorld;
    if (in.set != LoadoutStoreRules::PVP_SET)
        return DiscardStep::NotPvpSet;
    if (in.wearsPvp)
        return DiscardStep::WearsPvp;
    return in.stored ? DiscardStep::Discard : DiscardStep::NotStored;
}

inline char const* DiscardStepName(DiscardStep step)
{
    switch (step)
    {
        case DiscardStep::Discard:
            return "";
        case DiscardStep::NotRandom:
            return "not a random bot";
        case DiscardStep::NotInWorld:
            return "not in the world";
        case DiscardStep::NotPvpSet:
            return "only the PvP set";
        case DiscardStep::NotStored:
            return "nothing stored";
        case DiscardStep::WearsPvp:
            return "wears its PvP set";
    }
    return "?";
}

// The discard's writes, in order (the characters transaction is BatchWrites' TakeOff stage)
inline std::array<LoadoutStoreRules::Write, 2> DiscardWrites()
{
    return {LoadoutStoreRules::Write::TakeOff, LoadoutStoreRules::Write::DeleteStoreRow};
}
}  // namespace LoadoutGrantRules

#endif
