/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the context swap's rule (src/Bot/Factory/LoadoutRules.h, loadouts WLO3): the wanted group per
// map kind; the step per state (swap, defer, wait, refuse, nothing); the rows it names; a round trip arrival, leave,
// login ends on group 1; and a sequence property: from any start, with random moments and random states, every
// moment that finds the bot able leaves the wanted group active, and no step ever swaps an unable bot.
// It also checks the swap's plan (src/Bot/Factory/LoadoutSwapPlan.h, loadouts WLO5a): which PvP item goes on per slot
// group (named cases on real item rows, margin edges, rings and trinkets crossed, one- and two-handers), a brute force
// oracle of the pair rule, and a search of random swap sequences (PvE to PvP to PvE, display, repeated) over random
// sets for a violated invariant; two deliberately wrong variants must be found (the red proof).
#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "LoadoutRules.h"
#include "LoadoutSwapPlan.h"
#include "LoadoutSwapSteps.h"

using LoadoutRules::SwapInput;
using LoadoutRules::SwapStep;
using LoadoutRules::SwapStepOf;
using LoadoutRules::WantedGroup;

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

SwapInput Able(uint8_t want, uint8_t active)
{
    SwapInput in;
    in.want = want;
    in.active = active;
    in.groups = 2;
    in.owned = true;
    return in;
}

// The swap's effect on the bot's active group, as the server applies it
uint8_t Apply(SwapInput const& in) { return SwapStepOf(in) == SwapStep::Swap ? in.want : in.active; }

void Wanted()
{
    Check(WantedGroup(true) == 1, "a battleground or arena map wants group 2");
    Check(WantedGroup(false) == 0, "every other map wants group 1");
}

void Steps()
{
    Check(SwapStepOf(Able(1, 1)) == SwapStep::Nothing, "group 2 active on a pvp map: nothing");
    Check(SwapStepOf(Able(0, 0)) == SwapStep::Nothing, "group 1 active elsewhere: nothing");
    Check(SwapStepOf(Able(1, 0)) == SwapStep::Swap, "arrival, able: swap");
    Check(SwapStepOf(Able(0, 1)) == SwapStep::Swap, "leave, able: swap");

    SwapInput dead = Able(1, 0);
    dead.alive = false;
    Check(SwapStepOf(dead) == SwapStep::Defer, "dead: defer");
    SwapInput fighting = Able(0, 1);
    fighting.inCombat = true;
    Check(SwapStepOf(fighting) == SwapStep::Defer, "in combat: defer");
    SwapInput near = Able(1, 0);
    near.nearTeleport = true;
    Check(SwapStepOf(near) == SwapStep::Defer, "near teleport: defer");
    SwapInput far = Able(0, 1);
    far.farTeleport = true;
    Check(SwapStepOf(far) == SwapStep::Wait, "far teleport (the leave's): wait for the map arrival");
    SwapInput gone = Able(0, 1);
    gone.inWorld = false;
    gone.alive = false;
    Check(SwapStepOf(gone) == SwapStep::Wait, "not in the world: wait, before the dead check");
    SwapInput locked = Able(0, 1);
    locked.gearLocked = true;
    Check(SwapStepOf(locked) == SwapStep::Wait, "disarmed or stunned at the leave: wait for the aura's end, no row");
    locked.inCombat = true;
    Check(SwapStepOf(locked) == SwapStep::Defer, "disarmed in combat: defer (the combat's row)");
    SwapInput lockedHome = Able(0, 0);
    lockedHome.gearLocked = true;
    Check(SwapStepOf(lockedHome) == SwapStep::Nothing, "disarmed with the wanted group: nothing");
    SwapInput lockedGear = Able(0, 0);
    lockedGear.gearLocked = true;
    Check(SwapStepOf(lockedGear, false) == SwapStep::Wait, "the gear alone due while disarmed: wait");
    lockedGear.gearLocked = false;
    Check(SwapStepOf(lockedGear, false) == SwapStep::Swap, "the gear alone due after the disarm: swap");
    SwapInput lockedOnly = Able(0, 1);
    lockedOnly.gearLocked = true;
    Check(LoadoutRules::DisplayDeferralOf(lockedOnly) == LoadoutRules::DisplayRefusal::Busy,
          "a show's end that waits for a disarm says busy");
    Check(LoadoutRules::DisplayDeferralOf(locked) == LoadoutRules::DisplayRefusal::Combat,
          "a show's end deferred by combat and a disarm says combat");

    SwapInput one = Able(1, 0);
    one.groups = 1;
    Check(SwapStepOf(one) == SwapStep::Refuse, "one group: refuse");
    one.alive = false;
    Check(SwapStepOf(one) == SwapStep::Refuse, "one group, dead: still refuse (a fault, not a deferral)");
    SwapInput oneHome = Able(0, 0);
    oneHome.groups = 1;
    Check(SwapStepOf(oneHome) == SwapStep::Nothing, "one group, group 1 wanted: nothing");

    SwapInput led = Able(1, 0);
    led.owned = false;
    Check(SwapStepOf(led) == SwapStep::Nothing, "a bot a player leads keeps its group");
    SwapInput ledBack = Able(0, 1);
    ledBack.owned = false;
    Check(SwapStepOf(ledBack) == SwapStep::Nothing, "a led bot's group 2 stays outside a battleground too");
    led.groups = 1;
    Check(SwapStepOf(led) == SwapStep::Nothing, "a led bot with one group: no refuse row");
}

void Rows()
{
    using LoadoutRules::SwapRowSource;
    Check(std::string(SwapRowSource(SwapStep::Swap, 1)) == "pvp swapped", "row pvp swapped");
    Check(std::string(SwapRowSource(SwapStep::Swap, 0)) == "pve swapped", "row pve swapped");
    Check(std::string(SwapRowSource(SwapStep::Defer, 1)) == "pvp deferred", "row pvp deferred");
    Check(std::string(SwapRowSource(SwapStep::Defer, 0)) == "pve deferred", "row pve deferred");
    Check(std::string(SwapRowSource(SwapStep::Refuse, 1)) == "pvp refused", "row pvp refused");
    Check(SwapRowSource(SwapStep::Wait, 0) == nullptr, "wait writes no row");
    Check(SwapRowSource(SwapStep::Nothing, 1) == nullptr, "nothing writes no row");
}

void RoundTrip()
{
    uint8_t active = 0;
    active = Apply(Able(WantedGroup(true), active));
    Check(active == 1, "round trip: group 2 after the arrival");
    SwapInput leave = Able(WantedGroup(false), active);
    leave.farTeleport = true;
    active = Apply(leave);
    Check(active == 1, "round trip: the leave's teleport waits");
    active = Apply(Able(WantedGroup(false), active));
    Check(active == 0, "round trip: group 1 at the map arrival after the leave");

    // a logout on the battleground map (group 2 active), the login outside it
    active = 1;
    active = Apply(Able(WantedGroup(false), active));
    Check(active == 0, "login outside a battleground with group 2 active: group 1");
    // a rejoin: the login on the battleground map keeps group 2
    Check(Apply(Able(WantedGroup(true), 1)) == 1, "login on a battleground map keeps group 2");

    // a bot killed before its leave: dead at the arena, revived at the leave (the core resurrects first)
    SwapInput killed = Able(WantedGroup(true), 1);
    killed.alive = false;
    Check(Apply(killed) == 1, "a dead bot on the arena map keeps group 2");
    Check(Apply(Able(WantedGroup(false), 1)) == 0, "revived at its release, outside: group 1");
}

// From any start, moments arrive in random states; whenever a moment finds the bot able, the wanted group is active
// after it; an unable bot's group never changes; a bot nobody's leads never changes
void Sequences()
{
    std::mt19937 rng(4711);
    std::uniform_int_distribution<int> coin(0, 1);
    std::uniform_int_distribution<int> die(0, 5);
    int ableMoments = 0;
    bool ableHolds = true;
    bool unableHolds = true;
    bool ledHolds = true;
    for (int run = 0; run < 2000; ++run)
    {
        uint8_t active = uint8_t(coin(rng));
        bool const owned = run % 10 != 0;
        bool onPvp = coin(rng) != 0;
        for (int moment = 0; moment < 30; ++moment)
        {
            if (die(rng) == 0)
                onPvp = !onPvp;
            SwapInput in;
            in.want = WantedGroup(onPvp);
            in.active = active;
            in.groups = 2;
            in.owned = owned;
            in.alive = die(rng) != 0;
            in.inCombat = die(rng) == 0;
            in.inWorld = die(rng) != 0;
            in.farTeleport = die(rng) == 0;
            in.nearTeleport = die(rng) == 0;
            in.gearLocked = die(rng) == 0;
            bool const able =
                in.alive && !in.inCombat && in.inWorld && !in.farTeleport && !in.nearTeleport && !in.gearLocked;
            uint8_t const next = Apply(in);
            if (!owned)
                ledHolds = ledHolds && next == active;
            else if (able)
            {
                ++ableMoments;
                ableHolds = ableHolds && next == in.want;
            }
            else
                unableHolds = unableHolds && next == active;
            active = next;
        }
    }
    Check(ableMoments > 1000, "the sequences reach able moments");
    Check(ableHolds, "every able moment ends on the wanted group");
    Check(unableHolds, "an unable moment never changes the group");
    Check(ledHolds, "a led bot's group never changes");
}
// ---- the swap plan (WLO5a) ----
using namespace LoadoutRules;

// Rows of wg1c-items.tsv (item_template of the dev DB): entry, InventoryType, quality, item level, required level,
// four (stat type, value) pairs (35 resilience, 3 agi, 4 str, 5 int, 6 spi, 7 sta, 13 dodge, 31 hit, 32 crit)
struct Row
{
    uint32_t entry;
    uint8_t inv;
    uint8_t quality;
    uint16_t ilvl;
    uint8_t req;
    int stats[4][2];
};

std::vector<Row> const Rows_ = {
    // PvP-ish (resilience), required level 60-70
    {24151, 11, 3, 85, 60, {{7, 16}, {35, 14}, {0, 0}, {0, 0}}},
    {24376, 12, 3, 91, 62, {{35, 30}, {0, 0}, {0, 0}, {0, 0}}},
    {24150, 16, 3, 85, 60, {{7, 21}, {35, 21}, {0, 0}, {0, 0}}},
    {28246, 11, 3, 100, 70, {{7, 21}, {32, 16}, {35, 16}, {0, 0}}},
    {28559, 1, 3, 100, 66, {{7, 30}, {4, 25}, {32, 25}, {35, 11}}},
    {28560, 1, 3, 100, 66, {{7, 30}, {5, 16}, {32, 16}, {35, 11}}},
    {27647, 7, 3, 100, 66, {{7, 39}, {3, 25}, {32, 11}, {35, 13}}},
    {27648, 7, 3, 100, 66, {{7, 30}, {5, 10}, {4, 20}, {3, 7}}},
    {24551, 12, 4, 90, 70, {{35, 34}, {0, 0}, {0, 0}, {0, 0}}},
    // PvE at 69-70, item level 110-130
    {24545, 1, 4, 123, 70, {{7, 52}, {4, 30}, {32, 28}, {35, 25}}},
    {24547, 7, 4, 123, 70, {{7, 55}, {4, 40}, {32, 36}, {35, 21}}},
    {24549, 10, 4, 123, 70, {{7, 42}, {4, 28}, {32, 26}, {35, 21}}},
    {28510, 11, 4, 115, 70, {{7, 22}, {5, 24}, {0, 0}, {0, 0}}},
    {28528, 12, 4, 115, 70, {{13, 38}, {0, 0}, {0, 0}, {0, 0}}},
    {24567, 16, 4, 130, 70, {{7, 43}, {31, 20}, {5, 20}, {0, 0}}},
    {28297, 21, 4, 123, 70, {{7, 28}, {5, 18}, {35, 18}, {0, 0}}},
    {28302, 22, 4, 123, 70, {{7, 21}, {32, 15}, {35, 10}, {31, 9}}},
    {28346, 23, 4, 123, 70, {{7, 21}, {5, 14}, {35, 15}, {0, 0}}},
    {24550, 17, 4, 123, 70, {{7, 48}, {4, 32}, {32, 35}, {35, 28}}},
    // greens at 36-40
    {10008, 1, 2, 43, 38, {{5, 11}, {0, 0}, {0, 0}, {0, 0}}},
    {10007, 5, 2, 43, 38, {{5, 18}, {0, 0}, {0, 0}, {0, 0}}},
    {10002, 7, 2, 42, 37, {{7, 6}, {0, 0}, {0, 0}, {0, 0}}},
    {7552, 11, 2, 44, 39, {{4, 3}, {3, 9}, {0, 0}, {0, 0}}},
    {12253, 16, 2, 41, 36, {{7, 9}, {0, 0}, {0, 0}, {0, 0}}},
    {19808, 13, 2, 45, 40, {{7, 8}, {0, 0}, {0, 0}, {0, 0}}},
    {14597, 14, 2, 41, 36, {{7, 4}, {6, 7}, {0, 0}, {0, 0}}},
    {1521, 17, 2, 44, 39, {{4, 15}, {7, 7}, {0, 0}, {0, 0}}},
    {1680, 17, 2, 44, 39, {{4, 9}, {0, 0}, {0, 0}, {0, 0}}},
};

Row const& RowOf(uint32_t entry)
{
    for (Row const& row : Rows_)
        if (row.entry == entry)
            return row;
    std::cout << "FAIL: no row " << entry << "\n";
    ++failed;
    return Rows_[0];
}

using Weights = std::array<float, 40>;

// The test's stand-in for StatsWeightCalculator: a main stat, stamina, resilience, crit/hit, dodge
Weights WeightsOf(bool caster)
{
    Weights w{};
    w[3] = w[4] = caster ? 0.0f : 2.0f;  // agi, str
    w[5] = caster ? 2.0f : 0.0f;         // int
    w[6] = caster ? 0.3f : 0.0f;         // spi
    w[7] = 0.5f;                         // sta
    w[13] = 2.0f;                        // dodge
    w[31] = w[32] = 1.0f;                // hit, crit
    w[35] = 1.5f;                        // resilience
    return w;
}

float Score(Row const& row, Weights const& w)
{
    float sum = 0.0f;
    for (auto const& stat : row.stats)
        sum += float(stat[1]) * w[size_t(stat[0])];
    return sum;
}

uint64_t nextGuid = 1;

// An item from a row for a bot of `level`; `req` > 0 overrides the row's required level (a stand-in tier)
SwapItem ItemOf(uint32_t entry, Weights const& w, int level, int req = 0)
{
    Row const& row = RowOf(entry);
    SwapItem item;
    item.guid = nextGuid++;
    item.entry = row.entry;
    item.invType = row.inv;
    item.score = Score(row, w);
    item.usable = (req ? req : row.req) <= level;
    return item;
}

SwapItem Plain(uint32_t entry, uint8_t invType, float score, bool usable = true, bool unique = false)
{
    SwapItem item;
    item.guid = nextGuid++;
    item.entry = entry;
    item.invType = invType;
    item.score = score;
    item.usable = usable;
    item.unique = unique;
    return item;
}

bool Moved(SwapPlan const& plan, uint8_t wear, uint8_t from)
{
    for (SwapMove const& move : plan.moves)
        if (move.wear == wear && move.from == from)
            return true;
    return false;
}

bool HasWear(SwapPlan const& plan, uint8_t wear)
{
    for (SwapMove const& move : plan.moves)
        if (move.wear == wear)
            return true;
    return false;
}

void Items()
{
    Weights const caster = WeightsOf(true);
    // (a) a level-60 set against a level-69 bot's PvE gear: every slot keeps PvE
    {
        SwapState s;
        s.worn[1] = ItemOf(24545, caster, 69);
        s.pvp[1] = ItemOf(28559, caster, 69);
        s.worn[6] = ItemOf(24547, caster, 69);
        s.pvp[6] = ItemOf(27647, caster, 69);
        s.worn[10] = ItemOf(28510, caster, 69);
        s.worn[11] = ItemOf(28510, caster, 69);  // both ring and trinket slots worn: no empty slot to fill
        s.pvp[10] = ItemOf(24151, caster, 69);
        s.worn[12] = ItemOf(28528, caster, 69);
        s.worn[13] = ItemOf(28528, caster, 69);
        s.pvp[12] = ItemOf(24376, caster, 69);
        s.worn[14] = ItemOf(24567, caster, 69);
        s.pvp[14] = ItemOf(24150, caster, 69);
        Check(PlanSwap(s, SWAP_MARGIN).moves.empty(), "a level-60 set against level-69 gear: PvE kept everywhere");
        Check(s.pvp[1].usable && s.pvp[14].usable, "case (a): the PvP rows are wearable at 69");
    }
    // (b) a set against greens at 40 (stand-in tier rows with required level 40): they go on, a weaker one stays
    {
        SwapState s;
        s.worn[1] = ItemOf(10008, caster, 40);
        s.pvp[1] = ItemOf(28559, caster, 40, 40);
        s.worn[6] = ItemOf(10002, caster, 40);
        s.pvp[6] = ItemOf(27647, caster, 40, 40);
        s.worn[10] = ItemOf(7552, caster, 40);
        s.pvp[10] = ItemOf(24151, caster, 40, 40);
        s.worn[14] = ItemOf(12253, caster, 40);
        s.pvp[14] = ItemOf(24150, caster, 40, 40);
        s.worn[4] = ItemOf(10007, caster, 40);
        s.pvp[4] = Plain(555, 0, s.worn[4].score * 0.5f);  // planted: below the margin of the worn chest
        SwapPlan const plan = PlanSwap(s, SWAP_MARGIN);
        Check(Moved(plan, 1, 1) && Moved(plan, 6, 6) && Moved(plan, 14, 14), "a set against greens at 40: PvP goes on");
        Check(!HasWear(plan, 4), "the planted weaker chest stays off");
        Check(Moved(plan, 11, 10) || Moved(plan, 10, 10), "the one PvP ring goes on a ring slot");
        Check(plan.moves.size() == 4, "greens: exactly the three armour slots and the ring");
        for (size_t i = 1; i < plan.moves.size(); ++i)
            Check(plan.moves[i - 1].wear < plan.moves[i].wear, "the plan is ascending by slot");
    }
    // (c) an unusable PvP item never goes on, however much it beats the worn item
    {
        SwapState s;
        s.worn[1] = ItemOf(10008, caster, 40);
        s.pvp[1] = ItemOf(28559, caster, 40);  // required level 66 at a bot of 40
        Check(!s.pvp[1].usable, "case (c): required level 66 is unusable at 40");
        Check(PlanSwap(s, 0.0f).moves.empty(), "an unusable PvP item never goes on, margin 0");
    }
    // (d) an empty slot takes a usable PvP item; a worn score at or below 0 counts as empty
    {
        SwapState s;
        s.pvp[1] = Plain(1, 0, 5.0f);
        s.pvp[2] = Plain(2, 0, -1.0f);
        s.worn[5] = Plain(3, 0, -3.0f);
        s.pvp[5] = Plain(4, 0, 0.0f);
        s.worn[7] = Plain(5, 0, 0.0f);
        s.pvp[7] = Plain(6, 0, 0.5f);
        SwapPlan const plan = PlanSwap(s, SWAP_MARGIN);
        Check(Moved(plan, 1, 1) && plan.moves[0].pveGuid == 0, "an empty slot takes the PvP item");
        Check(!HasWear(plan, 2), "an empty slot does not take a negative item");
        Check(HasWear(plan, 5), "a worn score below 0 counts as empty: a 0 item goes on");
        Check(HasWear(plan, 7), "a worn score of 0 is beaten by 0.5");
    }
    // slots 3 and 18 are never swapped
    {
        SwapState s;
        s.pvp[3] = Plain(1, 0, 50.0f);
        s.pvp[18] = Plain(2, 0, 50.0f);
        Check(PlanSwap(s, SWAP_MARGIN).moves.empty(), "shirt and tabard never swap");
    }
    // (g) margin edges
    {
        SwapState s;
        s.worn[1] = Plain(1, 0, 100.0f);
        s.pvp[1] = Plain(2, 0, 50.0f);
        Check(HasWear(PlanSwap(s, 0.5f), 1), "pvp == worn * margin goes on");
        s.pvp[1].score = 49.99f;
        Check(!HasWear(PlanSwap(s, 0.5f), 1), "just below the margin stays");
        s.pvp[1].score = 0.0f;
        Check(HasWear(PlanSwap(s, 0.0f), 1), "margin 0 puts every usable item of score 0 or more on");
        s.pvp[1].score = 50.0f;
        Check(PlanSwap(s, 100.0f).moves.empty(), "a large margin keeps PvE");
        Check(HasWear(PlanSwap(s, 0.5f), 1) && !HasWear(PlanSwap(s, 2.0f), 1),
              "margin 2: half the worn score stays off");
    }
}

SwapState Hands(float mainScore, uint8_t mainInv, float offScore, uint8_t offInv)
{
    SwapState s;
    if (mainInv)
        s.worn[15] = Plain(28297, mainInv, mainScore);
    if (offInv)
        s.worn[16] = Plain(28302, offInv, offScore);
    return s;
}

void Weapons()
{
    // PvP two-hander against PvE one-hand + off hand (50 + 40): one choice
    {
        SwapState s = Hands(50, 13, 40, 22);
        s.canDualWield = true;
        s.pvp[15] = Plain(24550, 17, 80);
        SwapPlan const plan = PlanSwap(s, SWAP_MARGIN);
        Check(plan.moves.size() == 2 && plan.moves[0].wear == 15 && plan.moves[0].from == 15,
              "2h on: the main hand moves");
        Check(plan.moves.size() == 2 && plan.moves[1].wear == 16 && plan.moves[1].from == SWAP_NONE &&
                  plan.moves[1].pveGuid == s.worn[16].guid && plan.moves[1].pvpGuid == 0,
              "2h on: the off hand is a displaced move (from none)");
        s.pvp[15].score = 70;
        Check(PlanSwap(s, SWAP_MARGIN).moves.empty(), "2h below the pair's sum * margin: both hands stay PvE");
    }
    // PvP main + off against a PvE two-hander
    {
        SwapState s = Hands(60, 17, 0, 0);
        s.pvp[15] = Plain(1, 13, 40);
        s.pvp[16] = Plain(2, 22, 40);
        Check(PlanSwap(s, SWAP_MARGIN).moves.empty(), "no dual wield: the off hand is dropped, 40 < 51, PvE stays");
        s.canDualWield = true;
        SwapPlan plan = PlanSwap(s, SWAP_MARGIN);
        Check(plan.moves.size() == 2 && plan.moves[0].wear == 15 && plan.moves[1].wear == 16 &&
                  plan.moves[1].from == 16 && plan.moves[1].pveGuid == 0,
              "dual wield: both go on, the empty off hand is filled");
        s.canDualWield = false;
        s.pvp[15].score = 60;
        plan = PlanSwap(s, SWAP_MARGIN);
        Check(plan.moves.size() == 1 && plan.moves[0].wear == 15,
              "no dual wield, strong main: only the main hand goes on");
        s.pvp[16] = Plain(3, 14, 5);  // a shield is fine without dual wield
        plan = PlanSwap(s, SWAP_MARGIN);
        Check(plan.moves.size() == 2 && plan.moves[1].wear == 16, "a shield beside a one-hander is legal");
    }
    // PvP one-hand main, the PvE off hand kept
    {
        SwapState s = Hands(50, 13, 40, 14);
        s.pvp[15] = Plain(1, 21, 80);
        SwapPlan const plan = PlanSwap(s, SWAP_MARGIN);
        Check(plan.moves.size() == 1 && plan.moves[0].wear == 15, "a PvP main hand keeps the PvE off hand");
    }
    // PvP off hand alone against a PvE two-hander (no titan grip): nothing changes
    {
        SwapState s = Hands(60, 17, 0, 0);
        s.canDualWield = true;
        s.pvp[16] = Plain(1, 22, 90);
        Check(PlanSwap(s, SWAP_MARGIN).moves.empty(), "an off hand beside a kept two-hander cannot be worn");
    }
    // Titan's Grip pair
    {
        SwapState s = Hands(70, 17, 50, 17);
        s.titanGrip = true;
        s.pvp[15] = Plain(1, 17, 60);
        s.pvp[16] = Plain(2, 17, 60);
        SwapPlan const plan = PlanSwap(s, SWAP_MARGIN);
        Check(plan.moves.size() == 2 && plan.moves[0].from == 15 && plan.moves[1].from == 16,
              "titan grip: both two-handers go on");
        s.titanGrip = false;
        Check(PlanSwap(s, SWAP_MARGIN).moves.empty(), "without titan grip the two-hander pair does not go on");
    }
    // a ranged slot is a single slot
    {
        SwapState s;
        s.worn[17] = Plain(1, 15, 10);
        s.pvp[17] = Plain(2, 15, 30);
        Check(Moved(PlanSwap(s, SWAP_MARGIN), 17, 17), "the ranged slot is a single slot");
    }
}

void Pairs()
{
    // rings: the stronger PvE ring in 10, the weaker in 11; PvP key 10 weak, key 11 strong: crossed passes both
    {
        SwapState s;
        s.worn[10] = Plain(1, 0, 50);
        s.worn[11] = Plain(2, 0, 10);
        s.pvp[10] = Plain(3, 0, 12);
        s.pvp[11] = Plain(4, 0, 48);
        SwapPlan const plan = PlanSwap(s, SWAP_MARGIN);
        Check(plan.moves.size() == 2 && plan.moves[0].wear == 10 && plan.moves[0].from == 11 &&
                  plan.moves[0].pvpGuid == s.pvp[11].guid && plan.moves[1].wear == 11 && plan.moves[1].from == 10,
              "rings crossed: the crossed assignment passes both slots");
        BackPlan const back = PlanBack(plan);
        Check(back.moves.size() == 2 && back.moves[0].wear == 10 && back.moves[0].key == 11 &&
                  back.moves[0].pvpGuid == s.pvp[11].guid && back.moves[0].pveGuid == s.worn[10].guid &&
                  back.moves[1].key == 10,
              "the way back returns the crossed pair to keys 10/11 as they were");
        // one PvP ring replaces the weaker PvE ring only
        SwapState one = s;
        one.pvp[11] = SwapItem();
        SwapPlan const single = PlanSwap(one, SWAP_MARGIN);
        Check(single.moves.size() == 1 && single.moves[0].wear == 11 && single.moves[0].from == 10,
              "one PvP ring goes onto the weaker PvE ring only");
        SwapState two = s;
        two.pvp[10] = SwapItem();
        SwapPlan const single2 = PlanSwap(two, SWAP_MARGIN);
        Check(single2.moves.size() == 1 && single2.moves[0].wear == 11 && single2.moves[0].from == 11,
              "a strong ring keyed 11 passes both slots: the higher sum keeps it straight, on the weaker ring");
    }
    // a straight pair stays straight; the tie goes to the straight one
    {
        SwapState s;
        s.worn[12] = Plain(1, 0, 10);
        s.worn[13] = Plain(2, 0, 10);
        s.pvp[12] = Plain(3, 0, 20);
        s.pvp[13] = Plain(4, 0, 20);
        SwapPlan const plan = PlanSwap(s, SWAP_MARGIN);
        Check(plan.moves.size() == 2 && plan.moves[0].from == 12 && plan.moves[1].from == 13,
              "a tie goes to the straight pair");
    }
    // the same unique entry on both is illegal: the straight assignment with one pass wins over the illegal crossed one
    {
        SwapState s;
        s.worn[10] = Plain(1, 0, 50);
        s.worn[11] = Plain(2, 0, 10);
        s.pvp[10] = Plain(9, 0, 12, true, true);
        s.pvp[11] = Plain(9, 0, 48, true, true);
        SwapPlan const plan = PlanSwap(s, SWAP_MARGIN);
        Check(plan.moves.size() == 1 && plan.moves[0].wear == 11 && plan.moves[0].from == 11,
              "two of one unique entry: the legal straight assignment with one pass");
        // a unique ring of that entry is already worn beside: the PvP ring of the entry never joins it
        SwapState t;
        t.worn[10] = Plain(9, 0, 50, true, true);
        t.worn[11] = Plain(8, 0, 10);
        t.pvp[11] = Plain(9, 0, 48, true, true);
        Check(!HasWear(PlanSwap(t, SWAP_MARGIN), 11), "a unique PvP ring never joins the same entry worn beside it");
    }
    // VL20: the trinket that frees from control goes on whatever its stats
    {
        SwapState s;
        s.worn[12] = Plain(1, 0, 100);
        s.worn[13] = Plain(2, 0, 80);
        s.pvp[12] = Plain(3, 0, 0);
        s.pvp[12].ccBreak = true;
        SwapPlan const one = PlanSwap(s, SWAP_MARGIN);
        Check(one.moves.size() == 1 && Moved(one, 13, 12), "better trinkets worn: it takes the weaker one's slot");
        s.pvp[13] = Plain(4, 0, 90);
        SwapPlan const both = PlanSwap(s, SWAP_MARGIN);
        Check(both.moves.size() == 1 && Moved(both, 13, 12),
              "both PvP trinkets stored: it takes the slot the other one would have, the weaker of the two");
        s.pvp[12].usable = false;
        Check(!Moved(PlanSwap(s, SWAP_MARGIN), 12, 12) && !Moved(PlanSwap(s, SWAP_MARGIN), 13, 12),
              "one the bot cannot use stays off");
        s.pvp[12].usable = true;
        s.worn[12].ccBreak = true;
        Check(!Moved(PlanSwap(s, SWAP_MARGIN), 12, 12) && !Moved(PlanSwap(s, SWAP_MARGIN), 13, 12),
              "one worn already is enough: the stats decide");
        SwapState t;
        t.worn[12] = Plain(5, 0, 0);
        t.worn[12].ccBreak = true;
        t.worn[13] = Plain(6, 0, 80);
        t.pvp[13] = Plain(7, 0, 90);
        SwapPlan const kept = PlanSwap(t, SWAP_MARGIN);
        Check(kept.moves.size() == 1 && Moved(kept, 13, 13), "a PvP trinket never takes off the only one of the kind");
    }
}

// ---- the oracle of the pair rule: every injective placement of the present items, scored by the plan's three keys
// ----
struct PairCase
{
    std::array<SwapItem, 2> worn;
    std::array<SwapItem, 2> pvp;
};

bool OracleGoes(SwapItem const& p, SwapItem const& w, float margin)
{
    if (!p.guid || !p.usable)
        return false;
    float const base = w.guid ? std::max(w.score, 0.0f) : 0.0f;
    return p.score >= base * margin;
}

// the worn guids of both slots the oracle expects
std::array<uint64_t, 2> OraclePair(PairCase const& c, float margin)
{
    std::vector<int> items;  // the present items' keys (0/1)
    for (int k = 0; k < 2; ++k)
        if (c.pvp[size_t(k)].guid)
            items.push_back(k);
    std::array<uint64_t, 2> best = {c.worn[0].guid, c.worn[1].guid};
    if (items.empty())
        return best;

    // placements: item i goes to slot target[i], all targets distinct
    std::vector<std::vector<int>> placements;
    if (items.size() == 2)
        placements = {{0, 1}, {1, 0}};
    else
        placements = {{0}, {1}};
    int bestPasses = -1;
    float bestSum = 0.0f;
    int bestStraight = -1;
    for (auto const& target : placements)
    {
        std::array<SwapItem, 2> result = c.worn;
        int passes = 0;
        int straight = 1;
        for (size_t i = 0; i < items.size(); ++i)
        {
            SwapItem const& p = c.pvp[size_t(items[i])];
            int const slot = target[i];
            if (slot != items[i])
                straight = 0;
            if (OracleGoes(p, c.worn[size_t(slot)], margin))
            {
                result[size_t(slot)] = p;
                ++passes;
            }
        }
        if (result[0].guid && result[1].guid && result[0].entry == result[1].entry && result[0].unique &&
            result[1].unique)
            continue;
        float const sum = (result[0].guid ? result[0].score : 0) + (result[1].guid ? result[1].score : 0);
        bool const better = passes > bestPasses || (passes == bestPasses && sum > bestSum) ||
                            (passes == bestPasses && sum == bestSum && straight > bestStraight);
        if (better)
        {
            bestPasses = passes;
            bestSum = sum;
            bestStraight = straight;
            best = {result[0].guid, result[1].guid};
        }
    }
    return best;
}

std::array<uint64_t, 2> PlanPairWorn(PairCase const& c, uint8_t a, uint8_t b, float margin)
{
    SwapState s;
    s.worn[a] = c.worn[0];
    s.worn[b] = c.worn[1];
    s.pvp[a] = c.pvp[0];
    s.pvp[b] = c.pvp[1];
    std::array<uint64_t, 2> out = {c.worn[0].guid, c.worn[1].guid};
    for (SwapMove const& move : PlanSwap(s, margin).moves)
        out[move.wear == a ? 0 : 1] = move.pvpGuid;
    return out;
}

// Every pair state over a small alphabet of items, three margins, both pairs: the plan equals the oracle
void PairOracle()
{
    std::vector<SwapItem> wornAlpha;  // the worn item: empty, or score, entry, unique
    std::vector<SwapItem> pvpAlpha;
    wornAlpha.push_back(SwapItem());
    pvpAlpha.push_back(SwapItem());
    uint64_t guid = 1;
    for (float score : {-1.0f, 0.0f, 4.0f, 10.0f})
        for (uint32_t entry : {1u, 2u})
            for (bool unique : {false, true})
            {
                SwapItem item;
                item.entry = entry;
                item.unique = unique;
                item.score = score;
                item.guid = guid++;
                wornAlpha.push_back(item);
                for (bool usable : {true, false})
                {
                    SwapItem p = item;
                    p.usable = usable;
                    p.guid = guid++;
                    pvpAlpha.push_back(p);
                }
            }
    int cases = 0;
    int differences = 0;
    for (float margin : {0.85f, 1.0f, 0.4f})
        for (auto const& w0 : wornAlpha)
            for (auto const& w1 : wornAlpha)
                for (auto const& p0 : pvpAlpha)
                    for (auto const& p1 : pvpAlpha)
                    {
                        PairCase c;
                        c.worn = {w0, w1};
                        c.pvp = {p0, p1};
                        ++cases;
                        std::array<uint64_t, 2> const expect = OraclePair(c, margin);
                        if (PlanPairWorn(c, 10, 11, margin) != expect || PlanPairWorn(c, 12, 13, margin) != expect)
                            ++differences;
                    }
    std::cout << "loadout-swap pair oracle: " << cases << " states, " << differences << " differences\n";
    Check(cases > 100000, "the pair oracle covers over 100000 states");
    Check(differences == 0, "the pair plan equals the brute force oracle");
}

// ---- the search over swap sequences ----
using Arr = std::array<SwapItem, SWAP_SLOTS>;

struct Model
{
    Arr worn;
    Arr pve;  // the PvE items in the store, keyed by the slot they were worn in
    Arr pvp;  // the PvP set, keyed by the slot key
    bool away = false;
    BackPlan back;
    bool canDualWield = false;
    bool titanGrip = false;
};

enum class Mutant
{
    None,
    BackToWear,   // the way back puts every PvP item under the slot it was worn in, not its key
    MarginShift,  // the plan runs with half the margin the invariants check
};

std::vector<uint64_t> Guids(Arr const& a)
{
    std::vector<uint64_t> g;
    for (SwapItem const& i : a)
        g.push_back(i.guid);
    return g;
}

std::vector<uint64_t> AllGuids(Model const& m)
{
    std::vector<uint64_t> g;
    for (Arr const* a : {&m.worn, &m.pve, &m.pvp})
        for (SwapItem const& i : *a)
            if (i.guid)
                g.push_back(i.guid);
    std::sort(g.begin(), g.end());
    return g;
}

SwapState StateOf(Model const& m)
{
    SwapState s;
    s.worn = m.worn;
    s.pvp = m.pvp;
    s.canDualWield = m.canDualWield;
    s.titanGrip = m.titanGrip;
    return s;
}

void Enter(Model& m, SwapPlan const& plan)
{
    for (SwapMove const& move : plan.moves)
    {
        m.pve[move.wear] = m.worn[move.wear];
        if (move.from == SWAP_NONE)
            m.worn[move.wear] = SwapItem();
        else
        {
            m.worn[move.wear] = m.pvp[move.from];
            m.pvp[move.from] = SwapItem();
        }
    }
    m.back = PlanBack(plan);
    m.away = true;
}

void Leave(Model& m, Mutant mutant)
{
    for (BackMove const& move : m.back.moves)
    {
        if (move.key != SWAP_NONE)
            m.pvp[mutant == Mutant::BackToWear ? move.wear : move.key] = m.worn[move.wear];
        m.worn[move.wear] = m.pve[move.wear];
        m.pve[move.wear] = SwapItem();
    }
    m.back = BackPlan();
    m.away = false;
}

struct Counters
{
    long sequences = 0;
    long moments = 0;
    long enters = 0;
    long crossed = 0;
    long twoHand = 0;
    long displaced = 0;
    long titanPairs = 0;
    long nonEmpty = 0;
    long counterexamples = 0;
};

float ScoreIf(SwapItem const& i) { return i.guid ? i.score : 0.0f; }

bool InPair(uint8_t slot, uint8_t a) { return slot == a || slot == a + 1; }

// the invariants of one entered plan against the home state; empty string = fine
std::string CheckEntered(Model const& home, Model const& now, SwapPlan const& plan, float margin)
{
    std::vector<uint64_t> seen;
    uint8_t prev = 0;
    bool first = true;
    bool pairMove[2] = {false, false};
    bool weaponMove = false;
    for (SwapMove const& move : plan.moves)
    {
        if (!first && move.wear <= prev)
            return "plan not ascending";
        first = false;
        prev = move.wear;
        if (move.wear == SWAP_SHIRT || move.wear == SWAP_TABARD || move.wear >= SWAP_SLOTS)
            return "shirt/tabard/out of range moved";
        if (move.pveGuid != home.worn[move.wear].guid)
            return "pveGuid is not the worn item";
        if (move.from == SWAP_NONE)
        {
            if (move.wear != SWAP_OFF_HAND || move.pvpGuid != 0)
                return "a displacement outside the off hand";
        }
        else
        {
            if (move.from >= SWAP_SLOTS || home.pvp[move.from].guid != move.pvpGuid || !move.pvpGuid)
                return "pvpGuid is not the keyed item";
            if (move.from != move.wear && !(InPair(move.wear, 10) && InPair(move.from, 10)) &&
                !(InPair(move.wear, 12) && InPair(move.from, 12)))
                return "a crossing outside the pairs";
            if (!home.pvp[move.from].usable)
                return "an unusable item went on";
            if (move.wear != SWAP_MAIN_HAND && move.wear != SWAP_OFF_HAND)
            {
                SwapItem const& w = home.worn[move.wear];
                float const base = w.guid ? std::max(w.score, 0.0f) : 0.0f;
                if (!home.pvp[move.from].ccBreak && home.pvp[move.from].score < base * margin)
                    return "an item below the margin went on";
            }
        }
        if (move.pveGuid)
            seen.push_back(move.pveGuid);
        if (move.pvpGuid)
            seen.push_back(move.pvpGuid);
        if (InPair(move.wear, 10))
            pairMove[0] = true;
        if (InPair(move.wear, 12))
            pairMove[1] = true;
        if (InPair(move.wear, 15))
            weaponMove = true;
    }
    std::sort(seen.begin(), seen.end());
    if (std::adjacent_find(seen.begin(), seen.end()) != seen.end())
        return "a guid twice in a plan";
    for (int p = 0; p < 2; ++p)
    {
        uint8_t const a = p ? 12 : 10;
        SwapItem const& x = now.worn[a];
        SwapItem const& y = now.worn[a + 1];
        if (pairMove[p] && x.guid && y.guid && x.entry == y.entry && x.unique && y.unique)
            return "two of one unique entry on a pair";
    }
    auto const frees = [](SwapItem const& item) { return item.guid && item.ccBreak && item.usable; };
    if ((frees(home.pvp[12]) || frees(home.pvp[13]) || frees(home.worn[12]) || frees(home.worn[13])) &&
        !frees(now.worn[12]) && !frees(now.worn[13]))
        return "no trinket that frees from control is worn, though the bot has one";
    if (weaponMove)
    {
        float const sumNow = ScoreIf(now.worn[15]) + ScoreIf(now.worn[16]);
        float const sumHome = ScoreIf(home.worn[15]) + ScoreIf(home.worn[16]);
        if (sumNow < std::max(sumHome, 0.0f) * margin)
            return "weapons below the group's margin went on";
        SwapItem const& m = now.worn[15];
        SwapItem const& o = now.worn[16];
        if (m.guid && o.guid && m.invType == SWAP_INVTYPE_TWO_HAND && !home.titanGrip)
            return "a two-hander beside an off hand";
        if (o.guid && (o.invType == SWAP_INVTYPE_ONE_HAND || o.invType == SWAP_INVTYPE_OFF_HAND) && !home.canDualWield)
            return "a one-hander in the off hand without dual wield";
    }
    return std::string();
}

float DrawScore(std::mt19937& rng, int mode)
{
    std::uniform_real_distribution<float> unit(0.0f, 100.0f);
    if (mode == 0)
    {
        switch (rng() % 5)
        {
            case 0:
                return 0.0f;
            case 1:
                return -1.5f;
            default:
                return unit(rng);
        }
    }
    if (mode == 1)
    {
        Weights const w = WeightsOf(rng() % 5 < 2);
        return Score(Rows_[size_t(rng() % Rows_.size())], w);
    }
    return float(1 + int(rng() % 6)) * 10.0f;  // a coarse alphabet: ties and crossings are frequent
}

Model RandomHome(std::mt19937& rng, uint64_t& guid, int mode)
{
    Model m;
    std::uniform_int_distribution<int> pct(0, 99);
    m.canDualWield = pct(rng) < 60;
    m.titanGrip = pct(rng) < 25;
    for (uint8_t slot = 0; slot < SWAP_SLOTS; ++slot)
    {
        for (int side = 0; side < 2; ++side)
        {
            if (pct(rng) >= (side ? 55 : 90))
                continue;
            SwapItem item;
            item.guid = guid++;
            item.entry = 1 + uint32_t(rng() % 4);
            item.unique = pct(rng) < 30;
            item.ccBreak = InPair(slot, 12) && item.entry == 4;
            item.score = DrawScore(rng, mode);
            item.usable = side == 0 || pct(rng) < 85;
            if (slot == 15)
            {
                uint8_t const t[] = {13, 17, 21};
                item.invType = t[rng() % 3];
            }
            else if (slot == 16)
            {
                uint8_t const t[] = {13, 22, 14, 23, 17};
                item.invType = t[rng() % 5];
            }
            (side ? m.pvp : m.worn)[slot] = item;
        }
    }
    return m;
}

float DrawMargin(std::mt19937& rng)
{
    std::uniform_real_distribution<float> unit(0.0f, 2.0f);
    switch (rng() % 5)
    {
        case 0:
            return SWAP_MARGIN;
        case 1:
            return 1.0f;
        case 2:
            return 0.0f;
        default:
            return unit(rng);
    }
}

Counters Search(uint32_t seed, int runs, Mutant mutant, bool verbose)
{
    Counters c;
    std::mt19937 rng(seed);
    uint64_t guid = 1;
    for (int run = 0; run < runs; ++run)
    {
        ++c.sequences;
        Model const home = RandomHome(rng, guid, run % 3);
        Model m = home;
        std::vector<uint64_t> const start = AllGuids(home);
        std::map<float, std::vector<SwapMove>> first;
        bool bad = false;
        auto fail = [&](std::string const& what)
        {
            if (!bad && verbose)
                std::cout << "COUNTEREXAMPLE seed " << seed << " run " << run << ": " << what << "\n";
            bad = true;
        };
        for (int moment = 0; moment < 12 && !bad; ++moment)
        {
            ++c.moments;
            int const op = int(rng() % 4);  // 0 enter, 1 leave, 2 display on, 3 display off
            if (op == 0 || op == 2)
            {
                if (!m.away)
                {
                    float const margin = DrawMargin(rng);
                    SwapPlan const plan = PlanSwap(StateOf(m), mutant == Mutant::MarginShift ? margin * 0.5f : margin);
                    Enter(m, plan);
                    ++c.enters;
                    if (!plan.moves.empty())
                        ++c.nonEmpty;
                    for (SwapMove const& move : plan.moves)
                    {
                        if (move.from != SWAP_NONE && move.from != move.wear)
                            ++c.crossed;
                        if (move.wear == 15 && move.from == 15 && home.pvp[15].invType == SWAP_INVTYPE_TWO_HAND)
                            ++c.twoHand;
                        if (move.from == SWAP_NONE)
                            ++c.displaced;
                        if (move.wear == 16 && move.from == 16 && home.pvp[16].invType == SWAP_INVTYPE_TWO_HAND)
                            ++c.titanPairs;
                    }
                    std::string const what = CheckEntered(home, m, plan, margin);
                    if (!what.empty())
                        fail(what);
                    auto it = first.find(margin);
                    if (it == first.end())
                        first[margin] = plan.moves;
                    else
                    {
                        bool same = it->second.size() == plan.moves.size();
                        for (size_t i = 0; same && i < plan.moves.size(); ++i)
                            same = it->second[i].wear == plan.moves[i].wear &&
                                   it->second[i].from == plan.moves[i].from &&
                                   it->second[i].pvpGuid == plan.moves[i].pvpGuid &&
                                   it->second[i].pveGuid == plan.moves[i].pveGuid;
                        if (!same)
                            fail("the same state and margin gave another plan");
                    }
                }
                // away: a display request or a second enter is refused, nothing changes
            }
            else if (m.away)
                Leave(m, mutant);

            if (AllGuids(m) != start)
                fail("conservation: the guids over worn, PvE store and PvP store changed");
            if (!m.away && (Guids(m.worn) != Guids(home.worn) || Guids(m.pvp) != Guids(home.pvp) ||
                            Guids(m.pve) != Guids(home.pve)))
                fail("back at home the worn items or the stores differ from the start");
        }
        if (!bad && m.away)
        {
            Leave(m, mutant);  // the sequence's end: the way back restores home
            if (Guids(m.worn) != Guids(home.worn) || Guids(m.pvp) != Guids(home.pvp))
                fail("the final leave does not restore home");
        }
        if (bad)
            ++c.counterexamples;
    }
    return c;
}

void SearchAll()
{
    uint32_t const seeds[] = {4711, 20261220, 7, 99991};
    Counters sum;
    std::cout << "loadout-swap search seeds:";
    for (uint32_t seed : seeds)
        std::cout << " " << seed;
    std::cout << "\n";
    for (uint32_t seed : seeds)
    {
        Counters const c = Search(seed, 4000, Mutant::None, true);
        sum.sequences += c.sequences;
        sum.moments += c.moments;
        sum.counterexamples += c.counterexamples;
        sum.crossed += c.crossed;
        sum.twoHand += c.twoHand;
        sum.displaced += c.displaced;
        sum.nonEmpty += c.nonEmpty;
        sum.titanPairs += c.titanPairs;
    }
    std::cout << "loadout-swap search: " << sum.sequences << " sequences, " << sum.moments << " moments, "
              << sum.counterexamples << " counterexamples (crossed pair moves " << sum.crossed << ", two-hander moves "
              << sum.twoHand << ", displaced off hands " << sum.displaced << ", titan pairs " << sum.titanPairs
              << ", non-empty swaps " << sum.nonEmpty << ")\n";
    Check(sum.counterexamples == 0, "the search finds 0 counterexamples");
    Check(sum.sequences >= 3 * 3000, "the search runs at least 3 seeds of 3000 sequences");
    Check(sum.crossed > 100 && sum.twoHand > 100 && sum.displaced > 100 && sum.nonEmpty > 5000,
          "the search exercises crossed pairs, two-handers and displaced off hands");

    // the red proof: two deliberately wrong variants must be found
    long const wrongBack = Search(4711, 4000, Mutant::BackToWear, false).counterexamples;
    long const wrongMargin = Search(4711, 4000, Mutant::MarginShift, false).counterexamples;
    std::cout << "loadout-swap red proof: wrong way back " << wrongBack << ", wrong margin " << wrongMargin
              << " counterexamples\n";
    Check(wrongBack > 0, "red proof: a way back that ignores the key is found");
    Check(wrongMargin > 0, "red proof: a plan at the wrong margin is found");
}

// ---- WLO5b: the gear in the swap's decision ----
void GearDecision()
{
    using LoadoutRules::GearMatches;
    Check(GearMatches(0, false, true) && !GearMatches(0, true, true), "elsewhere: the gear matches without a PvP set");
    Check(GearMatches(1, true, true) && !GearMatches(1, false, true), "on the map: the PvP set worn matches");
    Check(GearMatches(1, false, false), "on the map with no PvP item kept: the PvE gear matches");

    Check(SwapStepOf(Able(0, 0), false) == SwapStep::Swap, "group 1 right, PvP set still worn: swap");
    Check(SwapStepOf(Able(1, 1), false) == SwapStep::Swap, "group 2 right, PvP set not on: swap");
    Check(SwapStepOf(Able(0, 0), true) == SwapStep::Nothing, "group and gear right: nothing");
    Check(SwapStepOf(Able(1, 0), true) == SwapStep::Swap, "group wrong, gear right: swap (WLO3's case)");
    SwapInput dead = Able(0, 0);
    dead.alive = false;
    Check(SwapStepOf(dead, false) == SwapStep::Defer, "gear wrong, dead: defer (one deferral for both halves)");
    SwapInput fighting = Able(0, 0);
    fighting.inCombat = true;
    Check(SwapStepOf(fighting, false) == SwapStep::Defer, "gear wrong, in combat: defer");
    SwapInput far = Able(0, 0);
    far.farTeleport = true;
    Check(SwapStepOf(far, false) == SwapStep::Wait, "gear wrong, far teleport: wait");
    SwapInput led = Able(0, 0);
    led.owned = false;
    Check(SwapStepOf(led, false) == SwapStep::Nothing, "a led bot's gear is not touched");
    SwapInput one = Able(0, 0);
    one.groups = 1;
    Check(SwapStepOf(one, false) == SwapStep::Swap, "gear wrong, one group: the gear swaps, no refuse row");
    SwapInput oneAway = Able(1, 0);
    oneAway.groups = 1;
    Check(SwapStepOf(oneAway, true) == SwapStep::Refuse, "one group, group 2 wanted: still refuse");
    Check(std::string(LoadoutRules::SwapMismatchSource(1)) == "pvp mismatch" &&
              std::string(LoadoutRules::SwapMismatchSource(0)) == "pve mismatch",
          "mismatch rows");
}

// ---- WLO9: the display interface ----
// A show's refusal over every input against a plain reading of the rules, and the end rule's gear decision: a shown bot
// (gear wanted, group 1) swaps its set on once and off at its end
void Display()
{
    using LoadoutRules::DisplayCause;
    using LoadoutRules::DisplayInput;
    using LoadoutRules::DisplayRefusal;
    using LoadoutRules::DisplayRefusalOf;
    auto reference = [](DisplayInput const& in)
    {
        if (!in.owned)
            return DisplayRefusal::NotOwned;
        if (in.pvpMap)
            return DisplayRefusal::PvpMap;
        if (!in.alive)
            return DisplayRefusal::Dead;
        if (in.inCombat)
            return DisplayRefusal::Combat;
        if (!in.wearsPvp && !in.holdsPvp)
            return DisplayRefusal::NoSet;
        return in.settled ? DisplayRefusal::None : DisplayRefusal::Busy;
    };
    // the same without the pvp-map reason: what a rule that forgot the battleground would answer
    auto wrongReference = [&](DisplayInput in)
    {
        in.pvpMap = false;
        return reference(in);
    };
    uint32_t wrong = 0;
    uint32_t shown = 0;
    for (uint32_t bits = 0; bits < 64; ++bits)
    {
        DisplayInput in;
        in.owned = bits & 1;
        in.pvpMap = bits & 2;
        in.alive = bits & 4;
        in.inCombat = bits & 8;
        in.wearsPvp = bits & 16;
        in.holdsPvp = bits & 32;
        in.settled = true;
        Check(DisplayRefusalOf(in) == reference(in), "refusal matches the rules for every input");
        if (DisplayRefusalOf(in) != wrongReference(in))
            ++wrong;
        if (DisplayRefusalOf(in) == DisplayRefusal::None)
            ++shown;
    }
    DisplayInput busy;
    busy.settled = false;
    Check(DisplayRefusalOf(busy) == DisplayRefusal::Busy, "a bot in a teleport: busy");
    Check(DisplayRefusalOf(DisplayInput()) == DisplayRefusal::None, "a bot able with a set: shown");
    DisplayInput worn;
    worn.wearsPvp = true;
    worn.holdsPvp = false;
    Check(DisplayRefusalOf(worn) == DisplayRefusal::None, "a set already worn: shown again, idempotent");
    DisplayInput none;
    none.holdsPvp = false;
    Check(std::string(LoadoutRules::DisplayRefusalWord(DisplayRefusalOf(none))) == "no_set", "empty set: no_set");
    Check(
        std::string(LoadoutRules::DisplayRefusedSource(DisplayRefusal::Combat)) == "display refused combat" &&
            std::string(LoadoutRules::DisplayRefusedSource(DisplayRefusal::PvpMap)) == "display refused pvp_map" &&
            std::string(LoadoutRules::DisplayRefusedSource(DisplayRefusal::NotOwned)) == "display refused not_owned" &&
            std::string(LoadoutRules::DisplayRefusedSource(DisplayRefusal::Dead)) == "display refused dead" &&
            std::string(LoadoutRules::DisplayRefusedSource(DisplayRefusal::NoSet)) == "display refused no_set" &&
            std::string(LoadoutRules::DisplayRefusedSource(DisplayRefusal::Busy)) == "display refused busy" &&
            LoadoutRules::DisplayRefusedSource(DisplayRefusal::None) == nullptr,
        "refused rows");
    Check(std::string(LoadoutRules::DisplayRowSource(DisplayCause::On)) == "display on" &&
              std::string(LoadoutRules::DisplayRowSource(DisplayCause::Off)) == "display off" &&
              std::string(LoadoutRules::DisplayRowSource(DisplayCause::Ended)) == "display ended" &&
              LoadoutRules::DisplayRowSource(DisplayCause::Context) == nullptr,
          "display rows");

    // the gear decision of a show: group 1 active and wanted, the set wanted (a show) or not (its end)
    using LoadoutRules::GearMatches;
    Check(!GearMatches(1, false, true) && SwapStepOf(Able(0, 0), GearMatches(1, false, true)) == SwapStep::Swap,
          "shown, set off: the gear swaps in at group 1");
    Check(SwapStepOf(Able(0, 0), GearMatches(1, true, true)) == SwapStep::Nothing, "shown, set on: nothing");
    Check(SwapStepOf(Able(0, 0), GearMatches(0, true, true)) == SwapStep::Swap, "ended, set still on: the swap back");
    Check(SwapStepOf(Able(0, 0), GearMatches(1, false, false)) == SwapStep::Nothing,
          "shown with no set kept: no swap (the request is refused as no_set)");
    SwapInput fighting = Able(0, 0);
    fighting.inCombat = true;
    Check(SwapStepOf(fighting, GearMatches(0, true, true)) == SwapStep::Defer, "end in combat: the swap defers");
    std::cout << "loadout-swap red proof: a refusal without the battleground reason differs on " << wrong << " inputs, "
              << shown << " inputs show\n";
    Check(wrong > 0, "red proof: a refusal that forgets the battleground map is found");

    // the end's retry state (review WLO9 finding 1): kept, ending, until the swap back ran
    using LoadoutRules::ShowEnd;
    using LoadoutRules::ShowEndOf;
    Check(
        ShowEndOf(SwapStep::Defer, false) == ShowEnd::Deferred && ShowEndOf(SwapStep::Wait, false) == ShowEnd::Deferred,
        "an end that cannot swap now is kept (deferred)");
    Check(ShowEndOf(SwapStep::Swap, true) == ShowEnd::Retry && ShowEndOf(SwapStep::Swap, false) == ShowEnd::Ended &&
              ShowEndOf(SwapStep::Nothing, false) == ShowEnd::Ended &&
              ShowEndOf(SwapStep::Refuse, false) == ShowEnd::Ended,
          "a swap back with a refused primitive is kept; a whole one or nothing to do ends the show");
    SwapInput dead = Able(0, 0);
    dead.alive = false;
    SwapInput away = Able(0, 0);
    away.farTeleport = true;
    Check(std::string(LoadoutRules::DisplayDeferredSource(LoadoutRules::DisplayDeferralOf(dead))) ==
                  "display deferred dead" &&
              std::string(LoadoutRules::DisplayDeferredSource(LoadoutRules::DisplayDeferralOf(fighting))) ==
                  "display deferred combat" &&
              std::string(LoadoutRules::DisplayDeferredSource(LoadoutRules::DisplayDeferralOf(away))) ==
                  "display deferred busy",
          "deferred rows: dead, combat, busy");
    // a show's end at a death, then the next status start alive: does the PvE gear come back? The model holds the
    // shown map's entry (0 none, 1 in force, 2 ending) and the worn set; the status start retries only a kept entry
    auto endsAfterDeath = [&](auto endOf)
    {
        int state = 2;  // the off at the death marks the show ending
        bool wears = true;
        auto moment = [&](SwapInput const& bot)
        {
            SwapStep const step = SwapStepOf(bot, GearMatches(0, wears, true));
            if (step == SwapStep::Swap)
                wears = false;
            if (endOf(step, false) == ShowEnd::Ended)
                state = 0;
        };
        moment(dead);
        if (state != 0)
            moment(Able(0, 0));  // EndDisplay finds the entry and queues the swap back
        return !wears && state == 0;
    };
    Check(endsAfterDeath(ShowEndOf), "a deferred end swaps back at the next status start and forgets the show");
    auto forgetsAlways = [](SwapStep, bool) { return ShowEnd::Ended; };
    Check(!endsAfterDeath(forgetsAlways),
          "red proof: an end rule that forgets the show at a deferral leaves the PvP set worn after the status start");
}

// ---- WLO5b: the swap's sequence over a model of the store ----
// The store as LoadoutStore keeps it: worn items, and rows (set, key) -> item; its refusals as StoreStepOf and
// RestoreStepOf give them (a key taken, a slot not worn, a slot taken, no row)
struct FakeStore
{
    Arr worn;
    std::map<std::pair<uint8_t, uint8_t>, SwapItem> rows;
};

std::vector<uint64_t> StoreGuids(FakeStore const& f)
{
    std::vector<uint64_t> g;
    for (SwapItem const& i : f.worn)
        if (i.guid)
            g.push_back(i.guid);
    for (auto const& [key, item] : f.rows)
        if (key.first != LoadoutStoreRules::PVP_WORN_SET)
            g.push_back(item.guid);
    std::sort(g.begin(), g.end());
    return g;
}

// One step as LoadoutStore's primitive: false when it refuses
bool FakeStep(FakeStore& f, LoadoutRules::GearStep const& step)
{
    using LoadoutRules::GearOp;
    auto const key = std::make_pair(step.set, step.key);
    switch (step.op)
    {
        case GearOp::TakeOff:
        {
            if (!f.worn[step.slot].guid || f.rows.count(key))
                return false;
            f.rows[key] = f.worn[step.slot];
            auto const mark = f.rows.find({LoadoutStoreRules::PVP_WORN_SET, step.slot});
            if (mark != f.rows.end() && mark->second.guid == f.worn[step.slot].guid)
                f.rows.erase(mark);
            f.worn[step.slot] = SwapItem();
            return true;
        }
        case GearOp::PutOn:
        {
            auto const row = f.rows.find(key);
            if (row == f.rows.end() || f.worn[step.slot].guid)
                return false;
            f.worn[step.slot] = row->second;
            f.rows.erase(row);
            return true;
        }
        case GearOp::Mark:
            if (!f.worn[step.slot].guid || f.rows.count({LoadoutStoreRules::PVP_WORN_SET, step.slot}))
                return false;
            f.rows[{LoadoutStoreRules::PVP_WORN_SET, step.slot}] = f.worn[step.slot];
            return true;
        case GearOp::Unmark:
            return f.rows.erase({LoadoutStoreRules::PVP_WORN_SET, step.slot}) != 0;
        default:
            return true;  // Activate: the talent group, no item
    }
}

// The swap's runner as LoadoutSwap's RunSteps: a slot whose step was refused takes no later step; the refusals
int FakeRun(FakeStore& f, std::vector<LoadoutRules::GearStep> const& steps)
{
    int refused = 0;
    std::array<bool, SWAP_SLOTS> failed{};
    for (LoadoutRules::GearStep const& step : steps)
    {
        if (step.op != LoadoutRules::GearOp::Activate && failed[step.slot])
            continue;
        if (!FakeStep(f, step))
        {
            failed[step.slot] = true;
            ++refused;
        }
    }
    return refused;
}

SwapState FakeState(FakeStore const& f, bool canDualWield, bool titanGrip)
{
    SwapState s;
    s.worn = f.worn;
    for (auto const& [key, item] : f.rows)
        if (key.first == LoadoutStoreRules::PVP_SET)
            s.pvp[key.second] = item;
    s.canDualWield = canDualWield;
    s.titanGrip = titanGrip;
    return s;
}

LoadoutRules::BackRows FakeRows(FakeStore const& f)
{
    LoadoutRules::BackRows rows;
    for (uint8_t slot = 0; slot < SWAP_SLOTS; ++slot)
    {
        auto const mark = f.rows.find({LoadoutStoreRules::PVP_WORN_SET, slot});
        if (mark != f.rows.end() && f.worn[slot].guid == mark->second.guid)
            rows.marked[slot] = mark->second.guid;
        else if (mark != f.rows.end())
            rows.staleMark[slot] = true;
        auto const pve = f.rows.find({LoadoutStoreRules::PVE_SET, slot});
        if (pve != f.rows.end())
            rows.pve[slot] = pve->second.guid;
        rows.keyHeld[slot] = f.rows.count({LoadoutStoreRules::PVP_SET, slot}) != 0;
    }
    return rows;
}

bool FakeWears(FakeStore const& f)
{
    std::vector<uint8_t> sets;
    for (auto const& [key, item] : f.rows)
        sets.push_back(key.first);
    return LoadoutStoreRules::WearsPvpSet(sets);
}

// The worn guids after the plan of this state went on (on a copy)
std::vector<uint64_t> WornAfterEnter(FakeStore f, float margin, bool canDualWield, bool titanGrip)
{
    FakeRun(f, LoadoutRules::EnterSteps(PlanSwap(FakeState(f, canDualWield, titanGrip), margin)));
    return Guids(f.worn);
}

struct StepCounters
{
    long sequences = 0;
    long enters = 0;
    long restarts = 0;
    long crossedRestarts = 0;
    long counterexamples = 0;
};

StepCounters SearchSteps(uint32_t seed, int runs, bool verbose)
{
    StepCounters c;
    std::mt19937 rng(seed);
    uint64_t guid = 1;
    for (int run = 0; run < runs; ++run)
    {
        ++c.sequences;
        Model const home = RandomHome(rng, guid, run % 3);
        FakeStore f;
        f.worn = home.worn;
        for (uint8_t key = 0; key < SWAP_SLOTS; ++key)
            if (home.pvp[key].guid)
                f.rows[{LoadoutStoreRules::PVP_SET, key}] = home.pvp[key];
        FakeStore const start = f;
        std::vector<uint64_t> const all = StoreGuids(f);
        float const margin = DrawMargin(rng);
        std::vector<uint64_t> const firstEntry = WornAfterEnter(f, margin, home.canDualWield, home.titanGrip);
        bool bad = false;
        auto fail = [&](std::string const& what)
        {
            if (!bad && verbose)
                std::cout << "COUNTEREXAMPLE (steps) seed " << seed << " run " << run << ": " << what << "\n";
            bad = true;
        };
        bool away = false;
        SwapPlan executed;
        FakeStore atEntry = f;
        for (int moment = 0; moment < 8 && !bad; ++moment)
        {
            if (!away)
            {
                atEntry = f;
                executed = PlanSwap(FakeState(f, home.canDualWield, home.titanGrip), margin);
                if (FakeRun(f, LoadoutRules::EnterSteps(executed)))
                    fail("the store refused a step of the way to PvP");
                if (Guids(f.worn) != firstEntry)
                    fail("an entry puts other items on than the first entry");
                if (FakeWears(f) != !executed.moves.empty())
                    fail("WearsPvpSet differs from a non-empty plan being worn");
                ++c.enters;
                away = true;
            }
            else
            {
                bool const restart = rng() % 2 == 0;
                bool crossed = false;
                for (SwapMove const& move : executed.moves)
                    crossed = crossed || (move.from != SWAP_NONE && move.from != move.wear);
                LoadoutRules::BackPlan const back =
                    LoadoutRules::BackOfRows(FakeRows(f), restart ? LoadoutRules::BackPlan() : PlanBack(executed));
                if (FakeRun(f, LoadoutRules::LeaveSteps(back)))
                    fail("the store refused a step of the way back");
                if (Guids(f.worn) != Guids(start.worn))
                    fail("the way back does not restore every worn item");
                if (FakeWears(f))
                    fail("WearsPvpSet after the way back");
                if (StoreGuids(f) != all)
                    fail("conservation: an item appeared or vanished");
                if (!restart && Guids(FakeState(f, false, false).pvp) != Guids(FakeState(atEntry, false, false).pvp))
                    fail("the way back by the executed plan does not restore the PvP keys of the entry");
                c.restarts += restart ? 1 : 0;
                c.crossedRestarts += restart && crossed ? 1 : 0;
                away = false;
            }
            if (StoreGuids(f) != all)
                fail("conservation over worn, PvE rows and PvP rows");
        }
        if (bad)
            ++c.counterexamples;
    }
    return c;
}

// A crossed put-on of a pair's one PvP item whose partner stayed off: after a restart the way back finds the key
// the item came from (the worn slot's key holds the other item)
void CrossedRestart()
{
    FakeStore f;
    SwapItem ring;
    ring.guid = 1;
    ring.entry = 1;
    ring.score = 10.0f;
    f.worn[SWAP_FINGER1] = ring;
    SwapItem weak = ring;
    weak.guid = 2;
    weak.score = 50.0f;
    f.worn[SWAP_FINGER2] = weak;
    SwapItem x = ring;
    x.guid = 3;
    x.entry = 2;
    x.score = 40.0f;  // passes on finger 2 (40 >= 50 * 0.5) and on finger 1
    SwapItem y = ring;
    y.guid = 4;
    y.entry = 3;
    y.score = 1.0f;  // passes nowhere
    f.rows[{LoadoutStoreRules::PVP_SET, SWAP_FINGER1}] = x;
    f.rows[{LoadoutStoreRules::PVP_SET, SWAP_FINGER2}] = y;
    SwapPlan plan = PlanSwap(FakeState(f, false, false), 0.5f);
    bool crossedOne =
        plan.moves.size() == 1 && plan.moves[0].wear == SWAP_FINGER2 && plan.moves[0].from == SWAP_FINGER1;
    if (!crossedOne)
    {
        // the plan put x straight: force the crossed state by the plan's own shape
        plan.moves.clear();
        SwapMove move;
        move.wear = SWAP_FINGER2;
        move.from = SWAP_FINGER1;
        move.pvpGuid = x.guid;
        move.pveGuid = weak.guid;
        plan.moves.push_back(move);
    }
    Check(FakeRun(f, LoadoutRules::EnterSteps(plan)) == 0, "crossed one: the way to PvP runs");
    LoadoutRules::BackPlan const back = LoadoutRules::BackOfRows(FakeRows(f), LoadoutRules::BackPlan());
    Check(back.moves.size() == 1 && back.moves[0].key == SWAP_FINGER1,
          "crossed one after a restart: back under the key it came from (the partner's)");
    Check(FakeRun(f, LoadoutRules::LeaveSteps(back)) == 0, "crossed one: the way back runs");
    Check(f.rows.count({LoadoutStoreRules::PVP_SET, SWAP_FINGER1}) &&
              f.rows[{LoadoutStoreRules::PVP_SET, SWAP_FINGER1}].guid == x.guid,
          "crossed one: x is under its key again");

    // the order: every take-off before every put-on, the activation between the way back's halves
    SwapPlan two;
    SwapMove main;
    main.wear = SWAP_MAIN_HAND;
    main.from = SWAP_MAIN_HAND;
    main.pvpGuid = 9;
    main.pveGuid = 7;
    SwapMove off;
    off.wear = SWAP_OFF_HAND;
    off.from = SWAP_NONE;
    off.pveGuid = 8;
    two.moves = {main, off};
    std::vector<LoadoutRules::GearStep> const enter = LoadoutRules::EnterSteps(two);
    Check(enter.size() == 4 && enter[0].op == LoadoutRules::GearOp::TakeOff &&
              enter[1].op == LoadoutRules::GearOp::TakeOff && enter[2].op == LoadoutRules::GearOp::PutOn &&
              enter[2].slot == SWAP_MAIN_HAND && enter[3].op == LoadoutRules::GearOp::Mark,
          "a two-hander: both hands off, then the two-hander on and marked");
    std::vector<LoadoutRules::GearStep> const leave = LoadoutRules::LeaveSteps(PlanBack(two));
    Check(leave.size() == 4 && leave[0].op == LoadoutRules::GearOp::TakeOff &&
              leave[1].op == LoadoutRules::GearOp::Activate && leave[2].op == LoadoutRules::GearOp::PutOn &&
              leave[3].op == LoadoutRules::GearOp::PutOn && leave[3].slot == SWAP_OFF_HAND,
          "the way back: the two-hander off, the PvE group, both PvE hands on");
}

// WLO8 (WLO5b review finding 2): a set-3 marker whose item is not worn on its slot (a refused primitive, a crash) is
// dropped by the way back, so WearsPvpSet and the gear upkeep's gate clear; the slot's displaced PvE item comes back
void StaleMarkers()
{
    constexpr uint8_t SWAP_HEAD = 0;
    constexpr uint8_t SWAP_CHEST = 4;
    FakeStore f;
    SwapItem pvp;
    pvp.guid = 5;
    pvp.entry = 5;
    SwapItem pve = pvp;
    pve.guid = 6;
    pve.entry = 6;
    SwapItem other = pvp;
    other.guid = 7;
    other.entry = 7;
    // head: the marker names 5, the slot is empty and 6 waits in set 2; chest: the marker names 5, 7 is worn there
    f.rows[{LoadoutStoreRules::PVP_WORN_SET, SWAP_HEAD}] = pvp;
    f.rows[{LoadoutStoreRules::PVE_SET, SWAP_HEAD}] = pve;
    f.rows[{LoadoutStoreRules::PVP_WORN_SET, SWAP_CHEST}] = pvp;
    f.worn[SWAP_CHEST] = other;
    Check(FakeWears(f), "stale markers: the rows say the PvP set is worn");
    LoadoutRules::BackPlan const back = LoadoutRules::BackOfRows(FakeRows(f), LoadoutRules::BackPlan());
    Check(back.unmark.size() == 2 && back.unmark[0] == SWAP_HEAD && back.unmark[1] == SWAP_CHEST,
          "stale markers: both are dropped by the way back");
    std::vector<LoadoutRules::GearStep> const steps = LoadoutRules::LeaveSteps(back);
    Check(!steps.empty() && steps[0].op == LoadoutRules::GearOp::Unmark, "stale markers: their rows go first");
    Check(FakeRun(f, steps) == 0, "stale markers: the way back runs");
    Check(!FakeWears(f), "stale markers: no row of set 2 or 3 is left (the gate opens)");
    Check(f.worn[SWAP_HEAD].guid == pve.guid && f.worn[SWAP_CHEST].guid == other.guid,
          "stale markers: the PvE item is back on the head, the chest keeps its item");
    Check(LoadoutRules::BackOfRows(FakeRows(f), LoadoutRules::BackPlan()).unmark.empty(),
          "stale markers: a second way back finds none");
}

void SearchStepsAll()
{
    StepCounters sum;
    for (uint32_t seed : {4711u, 20261220u, 7u, 99991u})
    {
        StepCounters const c = SearchSteps(seed, 3000, true);
        sum.sequences += c.sequences;
        sum.enters += c.enters;
        sum.restarts += c.restarts;
        sum.crossedRestarts += c.crossedRestarts;
        sum.counterexamples += c.counterexamples;
    }
    std::cout << "loadout-swap steps search: " << sum.sequences << " sequences, " << sum.enters << " entries, "
              << sum.restarts << " ways back after a restart (" << sum.crossedRestarts << " with a crossed pair), "
              << sum.counterexamples << " counterexamples\n";
    Check(sum.counterexamples == 0, "the steps search finds 0 counterexamples");
    Check(sum.crossedRestarts > 100, "the steps search covers restarts with crossed pairs");
}
}  // namespace

int main()
{
    Wanted();
    Steps();
    Rows();
    RoundTrip();
    Sequences();
    Items();
    Weapons();
    Pairs();
    PairOracle();
    SearchAll();
    GearDecision();
    Display();
    CrossedRestart();
    StaleMarkers();
    SearchStepsAll();
    std::cout << "loadout-swap: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
