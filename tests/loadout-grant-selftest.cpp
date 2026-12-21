/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the ladder grant's rules (src/Bot/Factory/LoadoutGrantRules.h, loadouts WLO7): the gate (only a
// ladder bot on an arena server or a lab, never on main, not while its team departs, waiting while the PvP set is
// worn), the replace-by-slot rule (set 1 becomes the loadout; an equal entry stays, so a second grant plans nothing),
// the discard's refusals and the order of its writes inside a batch.
#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "LoadoutGrantRules.h"

using namespace LoadoutGrantRules;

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

GateInput Ladder()
{
    GateInput in;
    in.loaded = true;
    in.ladderBot = true;
    in.arenaRole = true;
    in.loadout = true;
    return in;
}

void GateRule()
{
    Check(GateOf(Ladder()) == Gate::Grant, "gate: a ladder bot on an arena server is granted");

    GateInput lab = Ladder();
    lab.arenaRole = false;
    lab.labServer = true;
    Check(GateOf(lab) == Gate::Grant, "gate: a ladder bot on a lab is granted");

    GateInput main = Ladder();
    main.arenaRole = false;
    main.mainRole = true;
    Check(GateOf(main) == Gate::NotTestServer, "gate: never on main");
    main.labServer = true;
    Check(GateOf(main) == Gate::NotTestServer, "gate: never on main, whatever its server id");

    GateInput world = Ladder();
    world.arenaRole = false;
    Check(GateOf(world) == Gate::NotTestServer, "gate: a server neither arena nor lab keeps the old path");

    GateInput off = Ladder();
    off.loaded = false;
    Check(GateOf(off) == Gate::Off, "gate: PvP gear off grants nothing");

    GateInput pve = Ladder();
    pve.ladderBot = false;
    Check(GateOf(pve) == Gate::NotLadder, "gate: a bot in no arena team gets no set");

    GateInput away = Ladder();
    away.away = true;
    Check(GateOf(away) == Gate::Away, "gate: a departing team's member is left alone");

    GateInput worn = Ladder();
    worn.wearsPvp = true;
    Check(GateOf(worn) == Gate::Worn, "gate: a worn PvP set waits for the next grant moment");

    GateInput none = Ladder();
    none.loadout = false;
    Check(GateOf(none) == Gate::NoLoadout, "gate: no loadout, nothing to grant");

    Check(TestServer(false, true, false) && TestServer(false, false, true) && !TestServer(true, true, true) &&
              !TestServer(false, false, false),
          "test server: arena or lab, never main");
    for (Gate gate :
         {Gate::Grant, Gate::Off, Gate::NotLadder, Gate::NotTestServer, Gate::Away, Gate::Worn, Gate::NoLoadout})
        Check(std::string(GateName(gate)) != "?", "gate: every gate has a name");
}

void VendorRule()
{
    Check(!BuysAtVendor(true, true), "vendor: a ladder bot where the ladder grants buys at no vendor");
    Check(BuysAtVendor(true, false), "vendor: any other bot there still buys");
    Check(BuysAtVendor(false, true) && BuysAtVendor(false, false), "vendor: on main nothing changes");
}

void OverlayRule()
{
    using Keys = std::array<bool, LoadoutStoreRules::SLOTS>;
    Keys none{};
    Keys taken = StoredSlotsOf(none);
    bool any = false;
    for (bool t : taken)
        any = any || t;
    Check(!any, "overlay: no stored item: the whole base tier");

    Keys head{};
    head[0] = true;
    taken = StoredSlotsOf(head);
    Check(taken[0] && !taken[1] && !taken[10] && !taken[15], "overlay: a stored head, the base tier for the rest");

    Keys ring{};
    ring[11] = true;
    taken = StoredSlotsOf(ring);
    Check(taken[10] && taken[11] && !taken[12], "overlay: one stored ring takes the pair (no ring twice)");

    Keys trinket{};
    trinket[12] = true;
    taken = StoredSlotsOf(trinket);
    Check(taken[12] && taken[13], "overlay: one stored trinket takes the pair");

    Keys twoHand{};
    twoHand[15] = true;
    taken = StoredSlotsOf(twoHand);
    Check(taken[15] && taken[16] && !taken[17], "overlay: a stored main hand keeps its off hand (no base off hand)");

    Keys full{};
    full.fill(true);
    taken = StoredSlotsOf(full);
    Check(taken == full, "overlay: a full stored set is taken as it is");

    Check(BuildsLoadout(false) && !BuildsLoadout(true), "overlay: no loadout is built while the PvP set is worn");
}

void LadderRule()
{
    // What Player::GetArenaTeamId returns for slots 0..3 (the core's MAX_ARENA_SLOT is 4): slot 3 is the honor points
    std::array<uint32_t, 4> const honorOnly{0, 0, 0, 75000};
    std::array<uint32_t, 4> const team3v3{0, 1234, 0, 75000};
    Check(!LadderBot(true, honorOnly), "ladder: honor in the fourth slot's field is no arena team");
    Check(LadderBot(true, team3v3), "ladder: a team in a real slot makes a ladder bot");
    Check(!LadderBot(false, team3v3), "ladder: not a random bot at the maximum level: no ladder bot");
    Check(!LadderBot(true, std::array<uint32_t, 3>{}), "ladder: no team: no ladder bot");
    Check(!InArenaTeam(honorOnly), "arena team: honor in the fourth slot's field is no arena team");
    Check(InArenaTeam(team3v3), "arena team: a team in a real slot is an arena team");
    Check(!InArenaTeam(std::array<uint32_t, 3>{}), "arena team: no team: no arena team");
}

void SlotRule()
{
    Check(SlotActionOf(0, 0) == SlotAction::Keep, "slot: empty and wanted empty stays");
    Check(SlotActionOf(51, 51) == SlotAction::Keep, "slot: the same entry stays (no item recreated)");
    Check(SlotActionOf(0, 51) == SlotAction::Add, "slot: an empty key gets the loadout's item");
    Check(SlotActionOf(50, 51) == SlotAction::Replace, "slot: another entry is replaced");
    Check(SlotActionOf(50, 0) == SlotAction::Discard, "slot: a key the loadout leaves empty is discarded");
}

void PlanRule()
{
    std::array<uint32_t, LoadoutStoreRules::SLOTS> stored{};
    std::array<uint32_t, LoadoutStoreRules::SLOTS> wanted{};
    for (uint8_t key = 0; key < LoadoutStoreRules::SLOTS; ++key)
        if (key != 3 && key != 18)
            wanted[key] = 1000 + key;

    // The first hosting: every wanted key is added
    std::vector<SlotPlan> first = PlanOf(stored, wanted);
    bool allAdds = first.size() == LoadoutStoreRules::SLOTS - 2;
    for (SlotPlan const& step : first)
        allAdds = allAdds && step.action == SlotAction::Add && step.entry == 1000u + step.key;
    Check(allAdds, "plan: the first grant adds every slot of the loadout");

    // Applied, the second grant (a rehost, a login, a match entry) plans nothing: idempotent
    for (SlotPlan const& step : first)
        stored[step.key] = step.entry;
    Check(PlanOf(stored, wanted).empty(), "plan: a second grant of the same loadout plans nothing");

    // A purchase changes one slot: only that key is replaced
    wanted[5] = 2005;
    std::vector<SlotPlan> bought = PlanOf(stored, wanted);
    Check(
        bought.size() == 1 && bought[0].key == 5 && bought[0].action == SlotAction::Replace && bought[0].entry == 2005,
        "plan: a bought slot alone is replaced");

    // A two-hander bought: the main hand replaced, the off hand discarded
    wanted[5] = 1005;
    wanted[16] = 3016;
    wanted[17] = 0;
    std::vector<SlotPlan> twoHand = PlanOf(stored, wanted);
    Check(twoHand.size() == 2 && twoHand[0].key == 16 && twoHand[0].action == SlotAction::Replace &&
              twoHand[1].key == 17 && twoHand[1].action == SlotAction::Discard,
          "plan: a two-hander's empty off hand is discarded");

    // Ascending keys
    bool ascending = true;
    for (size_t i = 1; i < first.size(); ++i)
        ascending = ascending && first[i - 1].key < first[i].key;
    Check(ascending, "plan: keys ascend");
}

DiscardInput Stored()
{
    DiscardInput in;
    in.random = true;
    in.inWorld = true;
    in.stored = true;
    return in;
}

void DiscardRule()
{
    Check(DiscardStepOf(Stored()) == DiscardStep::Discard, "discard: a stored set-1 item is discarded");

    DiscardInput player = Stored();
    player.random = false;
    Check(DiscardStepOf(player) == DiscardStep::NotRandom, "discard: only a random bot's");

    DiscardInput away = Stored();
    away.inWorld = false;
    Check(DiscardStepOf(away) == DiscardStep::NotInWorld, "discard: only in the world");

    for (uint8_t set : {LoadoutStoreRules::TEST_SET, LoadoutStoreRules::PVE_SET, LoadoutStoreRules::PVP_WORN_SET})
    {
        DiscardInput other = Stored();
        other.set = set;
        Check(DiscardStepOf(other) == DiscardStep::NotPvpSet,
              "discard: set " + std::to_string(set) + " is never destroyed");
    }

    DiscardInput worn = Stored();
    worn.wearsPvp = true;
    Check(DiscardStepOf(worn) == DiscardStep::WearsPvp, "discard: not while the PvP set is worn");

    DiscardInput empty = Stored();
    empty.stored = false;
    Check(DiscardStepOf(empty) == DiscardStep::NotStored, "discard: nothing stored under the key");

    Check(std::string(DiscardStepName(DiscardStep::Discard)).empty(), "discard: done is the empty refusal");
}

int IndexIn(std::array<LoadoutStoreRules::Write, 4> const& order, LoadoutStoreRules::Write write)
{
    for (int i = 0; i < int(order.size()); ++i)
        if (order[i] == write)
            return i;
    return -1;
}

void DiscardWritesRule()
{
    std::array<LoadoutStoreRules::Write, 2> const writes = DiscardWrites();
    std::array<LoadoutStoreRules::Write, 4> const batch = LoadoutStoreRules::BatchWrites();
    Check(writes[0] == LoadoutStoreRules::Write::TakeOff && writes[1] == LoadoutStoreRules::Write::DeleteStoreRow,
          "discard writes: the item row, then the store row");
    Check(IndexIn(batch, writes[0]) >= 0 && IndexIn(batch, writes[0]) < IndexIn(batch, writes[1]),
          "discard writes: a batch keeps the item row's delete before the store row's");
    // A replace is two batches: in one, the discarded key's row delete would follow the new row's write
    Check(IndexIn(batch, LoadoutStoreRules::Write::StoreRow) < IndexIn(batch, LoadoutStoreRules::Write::DeleteStoreRow),
          "replace: a batch's row delete follows its row writes, so a replace is two batches");
}

// WLO.15: a test server's purchase raises the spent total and leaves the points; the wallet is points less the total
void WalletRule()
{
    Check(WalletOf(1000, 300) == 700, "wallet: 1000 points less 300 spent is 700");
    Check(WalletOf(1000, 0) == 1000, "wallet: nothing spent, the whole points");
    Check(WalletOf(300, 300) == 0, "wallet: points equal to the total, nothing left");
    Check(WalletOf(200, 300) == 0, "wallet: a copied-in value below the total is 0, never below");
    Check(!(1 <= WalletOf(200, 300)), "wallet: below the total, not even a price of 1 is paid (nothing bought)");

    // A purchase of 400 honor and 20 arena points off 1000 / 100 points with 300 / 50 already spent
    uint32_t const honorPoints = 1000;
    uint32_t const arenaPoints = 100;
    Spent before;
    before.Honor = 300;
    before.ArenaPoints = 50;
    Check(400 <= WalletOf(honorPoints, before.Honor) && 20 <= WalletOf(arenaPoints, before.ArenaPoints),
          "purchase: the wallet pays the price");
    Spent const after = Paid(before, 400, 20);
    Check(honorPoints == 1000 && arenaPoints == 100, "purchase: the points stay as they were");
    Check(after.Honor == before.Honor + 400 && after.ArenaPoints == before.ArenaPoints + 20,
          "purchase: the total rises by the price");
    Check(WalletOf(honorPoints, after.Honor) == 300 && WalletOf(arenaPoints, after.ArenaPoints) == 30,
          "purchase: the wallet falls by exactly the price");
    Spent const none = Paid(after, 0, 0);
    Check(none.Honor == after.Honor && none.ArenaPoints == after.ArenaPoints, "purchase: a price of 0 keeps the total");

    // Earned points after a purchase grow the wallet again; the total stays
    Check(WalletOf(honorPoints + 500, after.Honor) == 800, "income: 500 earned honor after the purchase, wallet 800");
    Check(SpentAfter(UINT32_MAX - 5, 10) == UINT32_MAX, "total: saturates at the maximum, never wraps");
    Check(std::string(SpentEvent[0]) != SpentEvent[1], "events: honor and arena totals have their own names");
}
}  // namespace

int main()
{
    GateRule();
    WalletRule();
    VendorRule();
    OverlayRule();
    LadderRule();
    SlotRule();
    PlanRule();
    DiscardRule();
    DiscardWritesRule();
    std::cout << "loadout-grant: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
