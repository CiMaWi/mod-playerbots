/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the loadout store's rules (src/Bot/Factory/LoadoutStoreRules.h, loadouts WLO4): the load rule
// keeps a store row only when its item row exists, is the bot's and is in no inventory, each drop with its reason;
// Store's and Restore's refusals and the order of their writes (the store row before the characters transaction, the
// characters transaction before the row's delete); and a sequence property: over random store and restore calls the
// multiset of the bot's item guids, worn and stored, never changes, and no slot is worn and stored at once.
#include <algorithm>
#include <cstdint>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "LoadoutStoreRules.h"

using namespace LoadoutStoreRules;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    if (condition)
    {
        ++passed;
        return;
    }

    ++failed;
    std::cout << "FAIL: " << name << "\n";
}

LoadInput Row(uint32_t owner, bool inInventory)
{
    LoadInput in;
    in.itemRow = true;
    in.owner = owner;
    in.bot = 7;
    in.inInventory = inInventory;
    return in;
}

void LoadRule()
{
    Check(LoadOf(Row(7, false)) == Load::Keep, "load: the bot's item in no inventory is kept");

    LoadInput gone = Row(7, false);
    gone.itemRow = false;
    Check(LoadOf(gone) == Load::NoItemRow, "load: an item row deleted while stored drops the row");
    Check(LoadOf(Row(8, false)) == Load::OtherOwner, "load: an item of another owner drops the row");
    Check(LoadOf(Row(7, true)) == Load::InInventory, "load: an item in character_inventory drops the row");

    // a login whose inventory load read the row before a store's take-off committed: the query finds no inventory
    // row, but the bot holds the item; the row is dropped (no second Item of that guid), the C++ marks it changed
    LoadInput late = Row(7, false);
    late.held = true;
    Check(LoadOf(late) == Load::InInventory, "load: an item the bot's loaded inventory holds drops the row");
    late.inInventory = true;
    Check(LoadOf(late) == Load::InInventory, "load: held and in character_inventory drops the row");

    LoadInput refused = Row(7, false);
    refused.loaded = false;
    Check(LoadOf(refused) == Load::NoTemplate, "load: an item the core refuses to load drops the row");

    // the first failing reason wins: a deleted row is reported as gone, not as another owner's
    LoadInput both = Row(8, true);
    both.itemRow = false;
    Check(LoadOf(both) == Load::NoItemRow, "load: no item row before other owner");
    Check(LoadOf(Row(8, true)) == Load::OtherOwner, "load: other owner before in inventory");

    for (Load const load : {Load::Keep, Load::NoItemRow, Load::OtherOwner, Load::InInventory, Load::NoTemplate})
        Check(std::string(LoadName(load)) != "?", "load: every reason has a name");
}

void StoreRule()
{
    StoreInput in;
    Check(StoreStepOf(in) == StoreStep::Store, "store: a worn slot of a random bot in world is stored");

    StoreInput s = in;
    s.random = false;
    Check(StoreStepOf(s) == StoreStep::NotRandom, "store: a player-led bot is refused");
    s = in;
    s.inWorld = false;
    Check(StoreStepOf(s) == StoreStep::NotInWorld, "store: a bot not in world is refused");
    s = in;
    s.slot = SLOTS;
    Check(StoreStepOf(s) == StoreStep::BadSlot, "store: slot 19 (a bag) is refused");
    s = in;
    s.worn = false;
    Check(StoreStepOf(s) == StoreStep::SlotEmpty, "store: an empty slot is refused");
    s = in;
    s.stored = true;
    Check(StoreStepOf(s) == StoreStep::AlreadyStored, "store: a slot the set already holds is refused");
    s = in;
    s.canUnequip = false;
    Check(StoreStepOf(s) == StoreStep::CannotUnequip, "store: an item the core will not take off is refused");

    std::array<Write, 2> const order = StoreWrites();
    Check(order[0] == Write::StoreRow && order[1] == Write::TakeOff,
          "store: the store row is written before the characters transaction");
}

void RestoreRule()
{
    RestoreInput in;
    Check(RestoreStepOf(in) == RestoreStep::Restore, "restore: a stored item onto its empty slot");

    RestoreInput r = in;
    r.random = false;
    Check(RestoreStepOf(r) == RestoreStep::NotRandom, "restore: a player-led bot is refused");
    r = in;
    r.inWorld = false;
    Check(RestoreStepOf(r) == RestoreStep::NotInWorld, "restore: a bot not in world is refused");
    r = in;
    r.slot = 22;
    Check(RestoreStepOf(r) == RestoreStep::BadSlot, "restore: a bag slot is refused");
    r = in;
    r.stored = false;
    Check(RestoreStepOf(r) == RestoreStep::NoRow, "restore: a slot with no row is refused");
    r = in;
    r.worn = true;
    Check(RestoreStepOf(r) == RestoreStep::SlotOccupied, "restore: an occupied slot is refused (no swap)");
    r = in;
    r.canEquip = false;
    Check(RestoreStepOf(r) == RestoreStep::CannotEquip, "restore: an item the core will not equip is refused");

    std::array<Write, 2> const order = RestoreWrites();
    Check(order[0] == Write::PutOn && order[1] == Write::DeleteStoreRow,
          "restore: the characters transaction before the store row's delete");
}

// A crash after each write of a primitive: the load rule then drops the leftover row and the item is in exactly
// one place (worn or stored), never in none
void CrashWindows()
{
    // Store: a crash after its first write leaves a row whose item is still worn
    Check(StoreWrites()[0] == Write::StoreRow && LoadOf(Row(7, true)) == Load::InInventory,
          "crash in a store: the row of a still-worn item is dropped, the item stays worn");
    // Restore: a crash after its first write leaves a row whose item is worn again
    Check(RestoreWrites()[0] == Write::PutOn && LoadOf(Row(7, true)) == Load::InInventory,
          "crash in a restore: the row of an item worn again is dropped, the item stays worn");
}

// Random store and restore calls through the rules on a model bot: worn[slot] and stored[slot] hold item guids
void RoundTrip()
{
    std::mt19937 rng(20261220);
    for (int run = 0; run < 200; ++run)
    {
        std::vector<uint32_t> worn(SLOTS, 0);
        std::map<uint8_t, uint32_t> stored;
        std::vector<uint32_t> start;
        for (uint8_t slot = 0; slot < SLOTS; ++slot)
            if (rng() % 4 != 0)
            {
                worn[slot] = 1000 + run * 100 + slot;
                start.push_back(worn[slot]);
            }
        std::sort(start.begin(), start.end());

        bool steady = true;
        bool exclusive = true;
        for (int call = 0; call < 300; ++call)
        {
            uint8_t const slot = uint8_t(rng() % (SLOTS + 2));  // now and then a bag slot
            bool const combat = rng() % 6 == 0;
            if (rng() % 2)
            {
                StoreInput in;
                in.slot = slot;
                in.worn = slot < SLOTS && worn[slot];
                in.stored = stored.contains(slot);
                in.canUnequip = !combat;
                if (StoreStepOf(in) == StoreStep::Store)
                {
                    stored[slot] = worn[slot];
                    worn[slot] = 0;
                }
            }
            else
            {
                RestoreInput in;
                in.slot = slot;
                in.stored = stored.contains(slot);
                in.worn = slot < SLOTS && worn[slot];
                in.canEquip = !combat;
                if (RestoreStepOf(in) == RestoreStep::Restore)
                {
                    worn[slot] = stored[slot];
                    stored.erase(slot);
                }
            }

            std::vector<uint32_t> now;
            for (uint8_t s = 0; s < SLOTS; ++s)
            {
                if (worn[s])
                    now.push_back(worn[s]);
                if (worn[s] && stored.contains(s))
                    exclusive = false;
            }
            for (auto const& [s, item] : stored)
                now.push_back(item);
            std::sort(now.begin(), now.end());
            steady = steady && now == start;
        }
        Check(steady, "round trip " + std::to_string(run) + ": worn plus stored items never change");
        Check(exclusive, "round trip " + std::to_string(run) + ": no slot is worn and stored at once");
    }
}
}  // namespace

int main()
{
    LoadRule();
    StoreRule();
    RestoreRule();
    CrashWindows();
    RoundTrip();
    std::cout << "loadout-store: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
