/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the loadout store's rules (src/Bot/Factory/LoadoutStoreRules.h, loadouts WLO4): the load rule
// keeps a store row only when its item row exists, is the bot's and is in no inventory, each drop with its reason;
// Store's and Restore's refusals and the order of their writes (the store row before the characters transaction, the
// characters transaction before the row's delete); and a sequence property: over random store and restore calls the
// multiset of the bot's item guids, worn and stored, never changes, and no slot is worn and stored at once. WLO5b: the
// sets (0 test, 1 PvP, 2 PvE, 3 a worn PvP item's marker) and their keys, the load rule of a marker, Mark's and the
// set's refusals, a crossed ring pair that keeps its keys, the batch's write order and the WearsPvpSet fact.
#include <algorithm>
#include <array>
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

// Sets 0-2 hold items; only rows of sets 2 and 3 mean the PvP set is worn
void SetRules()
{
    Check(HoldsItems(TEST_SET) && HoldsItems(PVP_SET) && HoldsItems(PVE_SET) && !HoldsItems(PVP_WORN_SET),
          "sets: 0-2 hold items, 3 only marks");
    Check(!MarksPvpWorn(TEST_SET) && !MarksPvpWorn(PVP_SET) && MarksPvpWorn(PVE_SET) && MarksPvpWorn(PVP_WORN_SET),
          "sets: only rows of sets 2 and 3 mark the PvP set worn");
    Check(!WearsPvpSet(std::vector<uint8_t>{}), "wears: a bot without rows does not wear its PvP set");
    Check(!WearsPvpSet(std::vector<uint8_t>{TEST_SET, TEST_SET}), "wears: a test verb's store (set 0) does not count");
    Check(!WearsPvpSet(std::vector<uint8_t>{PVP_SET, PVP_SET, TEST_SET}),
          "wears: PvP items kept while the PvE set is worn (set 1) do not count");
    Check(WearsPvpSet(std::vector<uint8_t>{PVP_SET, PVE_SET}), "wears: a PvE item taken off (set 2) counts");
    Check(WearsPvpSet(std::vector<uint8_t>{TEST_SET, PVP_WORN_SET}),
          "wears: a marker alone (a PvP item on a slot that was empty) counts");
}

// A set-3 marker is kept only while its item is worn on the marked slot; sets 1 and 2 follow set 0's rule
void MarkerLoad()
{
    LoadInput mark = Row(7, true);
    mark.set = PVP_WORN_SET;
    mark.held = true;
    mark.wornAtKey = true;
    Check(LoadOf(mark) == Load::Keep, "load marker: its item worn on the marked slot is kept");
    LoadInput moved = mark;
    moved.wornAtKey = false;
    Check(LoadOf(moved) == Load::NotWorn, "load marker: its item in the bags or on another slot drops the row");
    moved.held = false;
    moved.inInventory = false;
    Check(LoadOf(moved) == Load::NotWorn, "load marker: an item in no inventory (stored, mailed) drops the row");
    LoadInput gone = mark;
    gone.itemRow = false;
    Check(LoadOf(gone) == Load::NoItemRow, "load marker: a deleted item drops the row");
    LoadInput other = mark;
    other.owner = 8;
    Check(LoadOf(other) == Load::OtherOwner, "load marker: another owner's item drops the row");
    LoadInput unloadable = mark;
    unloadable.loaded = false;
    Check(LoadOf(unloadable) == Load::Keep, "load marker: no Item is loaded for a marker, so loaded is not read");

    for (uint8_t const set : {PVP_SET, PVE_SET})
    {
        LoadInput stored = Row(7, false);
        stored.set = set;
        Check(LoadOf(stored) == Load::Keep, "load set " + std::to_string(set) + ": a stored item is kept");
        stored.inInventory = true;
        Check(LoadOf(stored) == Load::InInventory,
              "load set " + std::to_string(set) + ": an item in character_inventory drops the row (a crash window)");
        stored.inInventory = false;
        stored.held = true;
        stored.wornAtKey = true;
        Check(LoadOf(stored) == Load::InInventory,
              "load set " + std::to_string(set) + ": wornAtKey is a marker's input only");
    }
    Check(std::string(LoadName(Load::NotWorn)) != "?", "load: not worn has a name");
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

    // sets and keys (WLO5b)
    s = in;
    s.set = PVE_SET;
    s.slot = 15;
    s.key = 15;
    Check(StoreStepOf(s) == StoreStep::Store, "store: a worn PvE item into set 2 under its slot");
    s.set = PVP_SET;
    s.slot = 11;
    s.key = 10;
    Check(StoreStepOf(s) == StoreStep::Store, "store: a worn PvP ring of slot 11 back into set 1 under key 10");
    s.key = SLOTS;
    Check(StoreStepOf(s) == StoreStep::BadSlot, "store: key 19 is refused");
    s = in;
    s.set = PVP_WORN_SET;
    Check(StoreStepOf(s) == StoreStep::BadSet, "store: set 3 holds no item, a store into it is refused");
    s.set = SETS;
    Check(StoreStepOf(s) == StoreStep::BadSet, "store: set 4 does not exist");
    s = in;
    s.set = PVE_SET;
    s.random = false;
    Check(StoreStepOf(s) == StoreStep::NotRandom, "store: a player-led bot is refused before the set is read");

    StoreInput m = in;
    m.mark = true;
    m.set = PVP_WORN_SET;
    m.slot = 4;
    m.key = 4;
    m.canUnequip = false;
    Check(StoreStepOf(m) == StoreStep::Store, "mark: a worn item's marker, also where it could not be taken off");
    StoreInput bad = m;
    bad.set = PVP_SET;
    Check(StoreStepOf(bad) == StoreStep::BadSet, "mark: a marker only goes into set 3");
    bad = m;
    bad.key = 5;
    Check(StoreStepOf(bad) == StoreStep::BadSlot, "mark: the key is the slot the item is worn on");
    bad = m;
    bad.worn = false;
    Check(StoreStepOf(bad) == StoreStep::SlotEmpty, "mark: an empty slot has nothing to mark");
    bad = m;
    bad.stored = true;
    Check(StoreStepOf(bad) == StoreStep::AlreadyStored, "mark: a slot already marked is refused");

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

    // sets, keys and the destination (WLO5b)
    r = in;
    r.set = PVP_SET;
    r.key = 10;
    r.slot = 11;
    Check(RestoreStepOf(r) == RestoreStep::Restore, "restore: set 1's key 10 onto slot 11 (a crossed ring pair)");
    r.key = SLOTS;
    Check(RestoreStepOf(r) == RestoreStep::BadSlot, "restore: key 19 is refused");
    r = in;
    r.set = PVP_WORN_SET;
    Check(RestoreStepOf(r) == RestoreStep::BadSet, "restore: a marker holds no item to put on");
    r.set = SETS;
    Check(RestoreStepOf(r) == RestoreStep::BadSet, "restore: set 4 does not exist");

    std::array<Write, 2> const order = RestoreWrites();
    Check(order[0] == Write::PutOn && order[1] == Write::DeleteStoreRow,
          "restore: the characters transaction before the store row's delete");
}

// A batch keeps each primitive's order, every take-off before every put-on, the rows around the characters work
void BatchRule()
{
    std::array<Write, 4> const order = BatchWrites();
    auto const at = [&order](Write write) { return std::find(order.begin(), order.end(), write) - order.begin(); };
    Check(at(Write::StoreRow) == 0 && at(Write::DeleteStoreRow) == 3,
          "batch: every store row before the characters work, every row delete after it");
    Check(at(Write::TakeOff) < at(Write::PutOn), "batch: every take-off before every put-on");
    Check(at(StoreWrites()[0]) < at(StoreWrites()[1]) && at(RestoreWrites()[0]) < at(RestoreWrites()[1]),
          "batch: each primitive's own order holds");
}

// A crossed ring pair: PvP ring A (set 1 key 10) went on slot 11, ring B (key 11) on slot 10. The way back stores
// each worn ring under its key, not under the slot it leaves, so set 1 holds A at 10 and B at 11 again
void CrossedPair()
{
    std::map<std::pair<uint8_t, uint8_t>, uint32_t> rows{{{PVP_SET, 10}, 501}, {{PVP_SET, 11}, 502}};
    std::array<uint32_t, SLOTS> worn{};
    worn[10] = 301;
    worn[11] = 302;
    auto const store = [&](uint8_t slot, uint8_t set, uint8_t key)
    {
        StoreInput in;
        in.set = set;
        in.slot = slot;
        in.key = key;
        in.worn = worn[slot] != 0;
        in.stored = rows.contains({set, key});
        if (StoreStepOf(in) != StoreStep::Store)
            return false;
        rows[{set, key}] = worn[slot];
        worn[slot] = 0;
        return true;
    };
    auto const restore = [&](uint8_t set, uint8_t key, uint8_t dest)
    {
        RestoreInput in;
        in.set = set;
        in.key = key;
        in.slot = dest;
        in.stored = rows.contains({set, key});
        in.worn = worn[dest] != 0;
        if (RestoreStepOf(in) != RestoreStep::Restore)
            return false;
        worn[dest] = rows[{set, key}];
        rows.erase({set, key});
        return true;
    };

    // entry: take-offs first, then the crossed put-ons
    bool ok = store(10, PVE_SET, 10) && store(11, PVE_SET, 11);
    ok = ok && restore(PVP_SET, 10, 11) && restore(PVP_SET, 11, 10);
    Check(ok && worn[11] == 501 && worn[10] == 502, "crossed pair: ring A on slot 11, ring B on slot 10");
    Check(!restore(PVP_SET, 10, 11), "crossed pair: a put-on onto a worn slot is refused (take-offs first)");

    // leave: each PvP ring back under its key, then the PvE rings onto their slots
    ok = store(11, PVP_SET, 10) && store(10, PVP_SET, 11);
    ok = ok && restore(PVE_SET, 10, 10) && restore(PVE_SET, 11, 11);
    Check(ok && worn[10] == 301 && worn[11] == 302, "crossed pair: the PvE rings are back on their slots");
    Check(rows.size() == 2 && rows[{PVP_SET, 10}] == 501 && rows[{PVP_SET, 11}] == 502,
          "crossed pair: set 1's keys hold the same rings, so a second entry plans the same");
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
        std::map<std::pair<uint8_t, uint8_t>, uint32_t> stored;  // (set, key) of sets 0-2 -> item
        std::map<uint8_t, uint32_t> marks;                       // set 3: slot -> the worn item it names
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
        bool marksTrue = true;
        for (int call = 0; call < 300; ++call)
        {
            uint8_t const slot = uint8_t(rng() % (SLOTS + 2));  // now and then a bag slot
            uint8_t const set = uint8_t(rng() % (SETS + 1));    // now and then no such set
            uint8_t const key = rng() % 3 ? slot : uint8_t(rng() % (SLOTS + 1));
            bool const combat = rng() % 6 == 0;
            uint32_t const kind = rng() % 4;
            if (kind == 0)
            {
                StoreInput in;
                in.set = set;
                in.slot = slot;
                in.key = key;
                in.worn = slot < SLOTS && worn[slot];
                in.stored = stored.contains({set, key});
                in.canUnequip = !combat;
                if (StoreStepOf(in) == StoreStep::Store)
                {
                    stored[{set, key}] = worn[slot];
                    worn[slot] = 0;
                    marks.erase(slot);  // the way back takes the marked item off and drops its marker
                }
            }
            else if (kind == 1)
            {
                RestoreInput in;
                in.set = set;
                in.key = key;
                in.slot = slot;
                in.stored = stored.contains({set, key});
                in.worn = slot < SLOTS && worn[slot];
                in.canEquip = !combat;
                if (RestoreStepOf(in) == RestoreStep::Restore)
                {
                    worn[slot] = stored[{set, key}];
                    stored.erase({set, key});
                }
            }
            else if (kind == 2)
            {
                StoreInput in;
                in.mark = true;
                in.set = set;
                in.slot = slot;
                in.key = key;
                in.worn = slot < SLOTS && worn[slot];
                in.stored = marks.contains(key);
                if (StoreStepOf(in) == StoreStep::Store)
                    marks[slot] = worn[slot];
            }
            else if (marks.contains(slot))
                marks.erase(slot);  // an unmark

            // a marker names the item worn on its slot; the fact equals "a set-2 or set-3 row"
            for (auto const& [s, item] : marks)
                marksTrue = marksTrue && worn[s] == item;
            std::vector<uint8_t> sets;
            bool any = !marks.empty();
            for (auto const& [row, item] : stored)
            {
                sets.push_back(row.first);
                any = any || row.first == PVE_SET;
            }
            for (size_t i = 0; i < marks.size(); ++i)
                sets.push_back(PVP_WORN_SET);
            marksTrue = marksTrue && WearsPvpSet(sets) == any;

            std::vector<uint32_t> now;
            for (uint8_t s = 0; s < SLOTS; ++s)
                if (worn[s])
                    now.push_back(worn[s]);
            for (auto const& [row, item] : stored)
            {
                now.push_back(item);
                if (std::find(worn.begin(), worn.end(), item) != worn.end())
                    exclusive = false;
            }
            std::sort(now.begin(), now.end());
            steady = steady && now == start;
        }
        Check(steady, "round trip " + std::to_string(run) + ": worn plus stored items never change");
        Check(exclusive, "round trip " + std::to_string(run) + ": no item is worn and stored at once");
        Check(marksTrue, "round trip " + std::to_string(run) + ": markers name worn items; the fact follows the rows");
    }
}
}  // namespace

// WLO6b: TakeFromBags' and PutInBags' refusals in order, their writes, and the replace of a key's item in two batches:
// over every order the two pools may run the writes in, the end state keeps both items; in the batches' order no stop
// leaves an item that no table names
void BagMoves()
{
    BagMoveInput take;
    Check(BagMoveStepOf(take) == BagMoveStep::Move, "bag take: a bag item into set 1 of a bot in its PvE set");
    BagMoveInput t = take;
    t.random = false;
    Check(BagMoveStepOf(t) == BagMoveStep::NotRandom, "bag take: a player-led bot is refused");
    t = take;
    t.inWorld = false;
    Check(BagMoveStepOf(t) == BagMoveStep::NotInWorld, "bag take: a bot not in world is refused");
    for (uint8_t set : {PVE_SET, PVP_WORN_SET, SETS})
    {
        t = take;
        t.set = set;
        Check(BagMoveStepOf(t) == BagMoveStep::BadSet,
              "bag take: set " + std::to_string(set) + " (the swap's, a marker or none) is refused");
    }
    t = take;
    t.set = TEST_SET;
    t.wearsPvp = true;
    Check(BagMoveStepOf(t) == BagMoveStep::Move, "bag take: set 0 does not care for the worn PvP set");
    t = take;
    t.key = SLOTS;
    Check(BagMoveStepOf(t) == BagMoveStep::BadSlot, "bag take: key 19 is refused");
    t = take;
    t.wearsPvp = true;
    Check(BagMoveStepOf(t) == BagMoveStep::PvpWorn, "bag take: set 1 while the PvP set is worn is refused");
    t = take;
    t.inBags = false;
    t.fits = false;
    Check(BagMoveStepOf(t) == BagMoveStep::NotInBags, "bag take: an item not in the bags is refused before its slot");
    t = take;
    t.fits = false;
    Check(BagMoveStepOf(t) == BagMoveStep::BadSlot, "bag take: a key the item does not go on is refused");
    t = take;
    t.stored = true;
    Check(BagMoveStepOf(t) == BagMoveStep::AlreadyStored, "bag take: a key the set holds is refused (no overwrite)");

    BagMoveInput put;
    put.take = false;
    put.stored = true;
    Check(BagMoveStepOf(put) == BagMoveStep::Move, "bag put: a set-1 item into a free bag slot");
    BagMoveInput u = put;
    u.stored = false;
    u.bagRoom = false;
    Check(BagMoveStepOf(u) == BagMoveStep::NoRow, "bag put: an empty key is refused before the bags");
    u = put;
    u.bagRoom = false;
    Check(BagMoveStepOf(u) == BagMoveStep::BagsFull, "bag put: full bags are refused");
    u = put;
    u.wearsPvp = true;
    Check(BagMoveStepOf(u) == BagMoveStep::PvpWorn, "bag put: set 1 while the PvP set is worn is refused");
    u = put;
    u.inBags = false;
    u.fits = false;
    Check(BagMoveStepOf(u) == BagMoveStep::Move, "bag put: the take's item tests are not read");
    for (int step = 0; step <= int(BagMoveStep::BagsFull); ++step)
        Check(std::string(BagMoveStepName(BagMoveStep(step))) != "?", "bag move: every step has a name");

    Check(TakeWrites() == StoreWrites() && TakeWrites()[0] == Write::StoreRow,
          "bag take: the row first, then the inventory row deleted");
    Check(PutWrites() == RestoreWrites() && PutWrites()[0] == Write::PutOn,
          "bag put: the inventory row first, then the row deleted");
    Check(!OneBatchReplaces(), "replace: one batch's row delete follows its row write, so a replace is two batches");

    // The replace: batch A puts the old item (O) in the bags (C1: its inventory row; P1: the row's delete), batch B
    // takes the new one (N) (P2: the row naming N; C2: N's inventory row deleted). The playerbots pool's one worker
    // runs P1 before P2; the characters pool's writes may run in any order with the other pool's
    enum Op : uint8_t
    {
        C1,
        P1,
        P2,
        C2,
    };
    std::vector<std::array<Op, 4>> orders;
    std::array<Op, 4> perm = {C1, P1, P2, C2};
    std::sort(perm.begin(), perm.end());
    do
    {
        auto const at = [&](Op op) { return std::find(perm.begin(), perm.end(), op) - perm.begin(); };
        if (at(P1) < at(P2))
            orders.push_back(perm);
    } while (std::next_permutation(perm.begin(), perm.end()));
    Check(orders.size() == 12, "replace: twelve orders keep the playerbots pool's order");

    // An item is named when an inventory row holds it or a row the login keeps (LoadOf) names it
    auto const lost = [](std::array<Op, 4> const& order, size_t ran, bool& endOk)
    {
        bool oldInv = false;
        bool newInv = true;
        uint32_t row = 1;  // 1: O, 2: N, 0: none
        for (size_t i = 0; i < ran; ++i)
            switch (order[i])
            {
                case C1:
                    oldInv = true;
                    break;
                case P1:
                    row = 0;
                    break;
                case P2:
                    row = 2;
                    break;
                case C2:
                    newInv = false;
                    break;
            }
        auto const kept = [&](uint32_t item, bool inInventory)
        {
            LoadInput in;
            in.set = PVP_SET;
            in.itemRow = true;
            in.owner = 7;
            in.bot = 7;
            in.inInventory = inInventory;
            return row == item && LoadOf(in) == Load::Keep;
        };
        bool const oldNamed = oldInv || kept(1, oldInv);
        bool const newNamed = newInv || kept(2, newInv);
        endOk = oldInv && !newInv && row == 2;
        return !oldNamed || !newNamed;
    };
    bool endsRight = true;
    uint32_t windows = 0;
    for (std::array<Op, 4> const& order : orders)
    {
        bool endOk = false;
        for (size_t ran = 0; ran <= order.size(); ++ran)
            windows += lost(order, ran, endOk) ? 1 : 0;
        endsRight = endsRight && endOk;
    }
    Check(endsRight, "replace: every order ends with N stored and O in the bags");
    Check(windows > 0, "replace: a stop in some cross-pool orders leaves an item unnamed (the WLO5b crash window)");
    std::array<Op, 4> const batchOrder = {C1, P1, P2, C2};
    bool safe = true;
    bool endOk = false;
    for (size_t ran = 0; ran <= batchOrder.size(); ++ran)
        safe = safe && !lost(batchOrder, ran, endOk);
    Check(safe && endOk, "replace: in the batches' own order no stop leaves an item that no table names");
}

int main()
{
    LoadRule();
    SetRules();
    MarkerLoad();
    StoreRule();
    RestoreRule();
    BatchRule();
    CrossedPair();
    CrashWindows();
    RoundTrip();
    BagMoves();
    std::cout << "loadout-store: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
