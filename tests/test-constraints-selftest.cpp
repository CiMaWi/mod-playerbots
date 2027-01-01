/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of a test's constraints on a bot (travel plan WT39, WT50; TestConstraints.h): every table row has its
// gate (hold rows), or a reader of its bit that the row's line checks plus an apply/undo pair where it has one
// (APPLIED); `hold` is the five hold rows, an unknown name is refused; a held
// bot's idle update picks no goal, status or errand; an order is taken while held and the bot holds again after the
// trip ends; a release clears only hold rows; any other row never ends the bot's status; orders merge later-wins per
// bit; a constraint change is taken also in combat, a trip or an aboard order once out of it; the set is two 64-bit
// words and a bit of either survives every step that carries a set, the free bits printed. The model bot below follows
// PlayerbotAI::UpdateAI's order intake (TravelOrders::TakeAndApply), then NewRpgStatusUpdateAction::Execute's idle
// gate; its state rows run through TestConstraints::ChangeStates and KeepStates as the server's do (the engine's side,
// aggro and damage refusal, is a live test). Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg tests/test-constraints-selftest.cpp

#include <cstdio>
#include <optional>
#include <string>
#include <type_traits>

#include "TestConstraints.h"

namespace
{
using namespace TestConstraints;

int passed = 0;
int failed = 0;

void Check(bool pass, std::string const& name)
{
    std::printf("%s %s\n", pass ? "PASS" : "FAIL", name.c_str());
    (pass ? passed : failed)++;
}

struct Order
{
    int dest{0};
    std::string place;
    bool stop{false};
    std::uint32_t postedMs{0};
    Set on{0};
    Set off{0};
    std::uint32_t aboard{0};
    std::optional<int> aboardAt;  // the order's deck offset (TravelCrossing::Spot): its identity is enough here
    std::uint32_t quest{0};
    std::optional<int> errand;  // the errand order: its purpose's identity is enough here
    std::uint32_t tactics{0};
    int tune{0};  // the settings (Tune.h): their identity is enough here
    int without{0};
    std::optional<int> skill;
    bool field{false};
    float minutes{0.0f};
    float detour{0.0f};
    bool ghost{false};
    std::string status;
    std::uint32_t entry{0};
    bool flush{false};
    std::uint32_t sight{0};
    bool sightObject{false};
    std::uint32_t talkFlight{0};
    bool forget{false};
    std::uint32_t rememberNode{0};
    std::string remember;
};

enum class Status
{
    Idle,
    Travel,
    Wander
};

enum class Step
{
    Nothing,  // held: stands still
    Goal,     // a planner goal
    Pick,     // the weighted status pick
    Order,    // took an order
    Busy      // not idle: the current status runs
};

// The units a state row changes: the bot and its pets
struct ModelUnits
{
    bool botImmune{false};
    bool petImmune{false};
    bool hasPet{true};
    bool god{false};
    bool traced{false};     // casttrace: the bot is in the combat record's registry (CombatRecord::Track)
    bool clientLog{false};  // the quest log keeps a client's 25 slots
    bool slowed{false};     // slow: the snare on the bot (renewed only while no flight is under way)
    bool fleeing{false};
    bool tacticStrategies{false};  // tactics: the set's strategies in the engines
    int applies{0};
};

void ApplyNoFight(ModelUnits& units)
{
    units.botImmune = true;
    if (units.hasPet)
        units.petImmune = true;
    ++units.applies;
}
void UndoNoFight(ModelUnits& units)
{
    units.botImmune = false;
    if (units.hasPet)
        units.petImmune = false;
}
void ApplyNoDamage(ModelUnits& units)
{
    units.god = true;
    ++units.applies;
}
void UndoNoDamage(ModelUnits& units) { units.god = false; }
void ApplyTrace(ModelUnits& units) { units.traced = true; }
void UndoTrace(ModelUnits& units) { units.traced = false; }
void ApplyLog(ModelUnits& units) { units.clientLog = true; }
void UndoLog(ModelUnits& units) { units.clientLog = false; }
void ApplySlow(ModelUnits& units)
{
    if (!units.fleeing)
        units.slowed = true;
}
void UndoSlow(ModelUnits& units) { units.slowed = false; }
void ApplyTactics(ModelUnits& units) { units.tacticStrategies = true; }
void UndoTactics(ModelUnits& units) { units.tacticStrategies = false; }

constexpr StateOps<ModelUnits> MODEL_OPS[] = {
    {NOFIGHT, ApplyNoFight, UndoNoFight}, {NODAMAGE, ApplyNoDamage, UndoNoDamage},
    {CASTTRACE, ApplyTrace, UndoTrace},   {CLIENTLOG, ApplyLog, UndoLog},
    {SLOW, ApplySlow, UndoSlow},          {TACTICS, ApplyTactics, UndoTactics}};
static_assert(Covered(MODEL_OPS) == APPLIED, "the model covers every applied row");

struct ModelBot
{
    Set set{0};
    Status status{Status::Idle};
    std::optional<Order> pending;
    bool inCombat{false};
    ModelUnits units;
    std::uint32_t aboard{0};
    int constraintRows{0};

    void Post(Order order)
    {
        if (pending)
            Merge(*pending, std::move(order));
        else
            pending = std::move(order);
    }

    // The update: an order first (its constraints, its aboard, then its trip), then the idle gate
    Step Update(bool plannerHasGoal = true)
    {
        if (pending && TakeNow(*pending, inCombat))
        {
            Order const order = std::move(*pending);
            pending.reset();
            if (order.on || order.off)
            {
                Set const before = set;
                set = Next(before, order.on, order.off);
                ChangeStates(MODEL_OPS, units, before, set);
                ++constraintRows;
                if (EndsStatus(before, set) && !HasTrip(order))
                    status = Status::Idle;
            }
            if (order.aboard)
                aboard = order.aboard;
            if (order.stop)
            {
                if (status == Status::Travel)
                    status = Status::Idle;
            }
            else if (HasTrip(order))
                status = Status::Travel;
            return Step::Order;
        }
        if (status != Status::Idle)
            return Step::Busy;
        IdleGate const gate = GateOf(set);
        if (gate.planner && plannerHasGoal)
            return Step::Goal;
        if (gate.status)
            return Step::Pick;
        return Step::Nothing;
    }
};

Order On(Set bits)
{
    Order order;
    order.on = bits;
    return order;
}

Order Off(Set bits)
{
    Order order;
    order.off = bits;
    return order;
}

// `route release <bot> <kept>`
Order Release(Set kept)
{
    Order order;
    order.on = kept;
    order.off = HOLD & ~kept;
    return order;
}

Order Go(char const* place)
{
    Order order;
    order.place = place;
    order.dest = 1;
    return order;
}

Order Stop()
{
    Order order;
    order.stop = true;
    order.place = "stop";
    return order;
}

Order Aboard(std::uint32_t entry)
{
    Order order;
    order.aboard = entry;
    return order;
}

// One line per table row: its gate reads the bit, or its reader and, where it has one, its apply/undo pair. A row
// without a line here fails, so a new row needs its harness line
bool RowWorks(Row const& row)
{
    std::string const name = row.name;
    if (row.kind == Kind::Hold)
    {
        if (name == "planner")
            return GateOf(0).planner && !GateOf(PLANNER).planner && GateOf(PLANNER).status;
        if (name == "status")
            return GateOf(0).status && !GateOf(STATUS).status && GateOf(STATUS).planner;
        if (name == "errand")
            return FreesErrands(ERRAND, 0) && !FreesErrands(HOLD & ~ERRAND, 0);
        if (name == "hearth")
            return HearthAllowed(0) && !HearthAllowed(HEARTH) && HearthAllowed(HOLD & ~HEARTH);
        if (name == "noquest")
            return QuestChoicesAllowed(0) && !QuestChoicesAllowed(NOQUEST) && QuestChoicesAllowed(HOLD & ~NOQUEST);
        return false;
    }
    ModelUnits units;
    ChangeStates(MODEL_OPS, units, 0, row.bit);
    ModelUnits const applied = units;
    ChangeStates(MODEL_OPS, units, row.bit, 0);
    if (name == "nofight")
        return applied.botImmune && applied.petImmune && !applied.god && !units.botImmune && !units.petImmune &&
               !StartsFights(NOFIGHT) && StartsFights(HOLD | NODAMAGE);
    if (name == "nodamage")
        return applied.god && !applied.botImmune && !units.god;
    if (name == "clientlog")
        return applied.clientLog && !applied.god && !applied.botImmune && !units.clientLog;
    if (name == "slow")
    {
        // a flight's slow runs out or a get-free tool ends it: no renewal while the bot flees
        ModelUnits freed;
        freed.fleeing = true;
        KeepStates(MODEL_OPS, freed, SLOW);
        return applied.slowed && !applied.god && !applied.botImmune && !units.slowed && !freed.slowed;
    }
    // tactics (CF.335): its apply puts the set's strategies in, its undo takes them out; the hold never sets it and
    // it ends no status
    if (name == "tactics")
        return applied.tacticStrategies && !applied.god && !applied.botImmune && !units.tacticStrategies &&
               (TACTICS & HOLD) == 0 && !EndsStatus(0, TACTICS);
    // Fails only in the air and past the leg's middle; no other row fails a fly leg; nothing on the bot changes
    bool const untouched = !applied.god && !applied.botImmune && !applied.petImmune && applied.applies == 0;
    bool const failsRight = FlyLegFails(row.bit, 50.0f, 100.0f, true) && FlyLegFails(row.bit, 90.0f, 100.0f, true) &&
                            !FlyLegFails(row.bit, 49.0f, 100.0f, true) && !FlyLegFails(row.bit, 90.0f, 100.0f, false) &&
                            !FlyLegFails(HOLD | NOFIGHT | NODAMAGE, 90.0f, 100.0f, true) && !EndsStatus(0, row.bit);
    if (name == "flyfail")
        return untouched && failsRight && !FlyFailAborts(FLYFAIL) && !FlyFailAborts(STATES & ~FLYABORT);
    if (name == "flyabort")
        return untouched && failsRight && FlyFailAborts(FLYABORT) && FlyFailAborts(FLYFAIL | FLYABORT);
    // Read by the retreat trigger only: nothing to apply; no other row flees
    if (name == "flee")
        return untouched && Flees(FLEE) && !Flees(HOLD | (STATES & ~FLEE)) && StartsFights(FLEE) &&
               !EndsStatus(0, FLEE);
    // Read by world PvP's real master only: nothing to apply; no other row and not the hold sets it; it ends no status
    if (name == "realmaster")
        return untouched && HasRealMaster(REALMASTER) && !HasRealMaster(HOLD) &&
               !HasRealMaster(HOLD | (STATES & ~REALMASTER)) && StartsFights(REALMASTER) && !Flees(REALMASTER) &&
               (REALMASTER & HOLD) == 0 && !EndsStatus(0, REALMASTER);
    // Read by world PvP's place of a bot only: nothing to apply; no other row and not the hold sets it; it ends no
    // status
    if (name == "onsight")
        return untouched && OnSight(ONSIGHT) && !OnSight(HOLD) && !OnSight(HOLD | (STATES & ~ONSIGHT)) &&
               StartsFights(ONSIGHT) && !Flees(ONSIGHT) && !HasRealMaster(ONSIGHT) && (ONSIGHT & HOLD) == 0 &&
               !EndsStatus(0, ONSIGHT);
    // Only nouse stops the bot's own item use, only nospend puts it in the control cohort; nothing on the bot changes,
    // the hold never sets them, they end no status
    if (name == "nouse")
        return untouched && !UsesItemsOnItsOwn(NOUSE) && !UsesItemsOnItsOwn(HOLD | NOUSE) && UsesItemsOnItsOwn(0) &&
               UsesItemsOnItsOwn(STATES & ~NOUSE) && SpendsOnItsOwn(NOUSE) && (NOUSE & HOLD) == 0 &&
               !EndsStatus(0, NOUSE);
    if (name == "nospend")
        return untouched && !SpendsOnItsOwn(NOSPEND) && !SpendsOnItsOwn(HOLD | NOSPEND) && SpendsOnItsOwn(0) &&
               SpendsOnItsOwn(STATES & ~NOSPEND) && UsesItemsOnItsOwn(NOSPEND) && (NOSPEND & HOLD) == 0 &&
               !EndsStatus(0, NOSPEND);
    // Only nodestroy stops the destroy; nothing on the bot changes, the hold never sets it, it ends no status
    if (name == "nodestroy")
        return !applied.god && !applied.botImmune && !applied.petImmune && applied.applies == 0 &&
               !DestroysForSpace(NODESTROY) && !DestroysForSpace(HOLD | NODESTROY) && DestroysForSpace(0) &&
               DestroysForSpace(HOLD | NOFIGHT | NODAMAGE) && (NODESTROY & HOLD) == 0 && !EndsStatus(0, NODESTROY);
    // Only notaxi takes the flights out of a route request; nothing on the bot changes, the hold never sets it
    if (name == "notaxi")
        return !applied.god && !applied.botImmune && !applied.petImmune && applied.applies == 0 &&
               !TaxiAllowed(NOTAXI) && !TaxiAllowed(HOLD | NOTAXI) && TaxiAllowed(0) && TaxiAllowed(STATES & ~NOTAXI) &&
               TaxiAllowed(HOLD) && (NOTAXI & HOLD) == 0 && !EndsStatus(0, NOTAXI) && OwnFlyingAllowed(NOTAXI);
    // Only nocast stops the bot's own casts; nothing on the bot changes, the hold never sets it, it ends no status
    if (name == "nocast")
        return untouched && !CastsOnItsOwn(NOCAST) && !CastsOnItsOwn(HOLD | NOCAST) && CastsOnItsOwn(0) &&
               CastsOnItsOwn(STATES & ~NOCAST) && CastsOnItsOwn(HOLD) && (NOCAST & HOLD) == 0 && !EndsStatus(0, NOCAST);
    // Only novendor stops the wander status's vendor trades; nothing on the bot changes, the hold never sets it, it
    // ends no status
    if (name == "novendor")
        return untouched && !VendorStops(NOVENDOR) && !VendorStops(HOLD | NOVENDOR) && VendorStops(0) &&
               VendorStops(STATES & ~NOVENDOR) && VendorStops(HOLD) && (NOVENDOR & HOLD) == 0 &&
               !EndsStatus(0, NOVENDOR);
    // Only noplan drops the planner's answers (the bot falls back, planning WT63e); nothing on the bot changes, the
    // hold never sets it, it ends no status, the planner row stays free
    if (name == "noplan")
        return untouched && !PlansTaken(NOPLAN) && !PlansTaken(HOLD | NOPLAN) && PlansTaken(0) &&
               PlansTaken(STATES & ~NOPLAN) && PlansTaken(HOLD) && GateOf(NOPLAN).planner && (NOPLAN & HOLD) == 0 &&
               !EndsStatus(0, NOPLAN);
    // Only shortgiveup shortens the quest give-up limit; nothing on the bot changes, the hold never sets it, it ends no
    // status
    if (name == "shortgiveup")
        return untouched && GiveUpShortened(SHORTGIVEUP) && GiveUpShortened(HOLD | SHORTGIVEUP) &&
               !GiveUpShortened(0) && !GiveUpShortened(STATES & ~SHORTGIVEUP) && !GiveUpShortened(HOLD) &&
               (SHORTGIVEUP & HOLD) == 0 && !EndsStatus(0, SHORTGIVEUP);
    // Only anypath makes the skill path take the fastest climb; nothing on the bot changes, the hold never sets it, it
    // ends no status
    if (name == "anypath")
        return untouched && TakesAnyPath(ANYPATH) && TakesAnyPath(HOLD | ANYPATH) && !TakesAnyPath(0) &&
               !TakesAnyPath(STATES & ~ANYPATH) && !TakesAnyPath(HOLD) && (ANYPATH & HOLD) == 0 &&
               !EndsStatus(0, ANYPATH);
    // Only passive stops the bot's own actions; nothing on the bot changes, the hold never sets it, it ends no status
    if (name == "passive")
        return untouched && !ActsOnItsOwn(PASSIVE) && !ActsOnItsOwn(HOLD | PASSIVE) && ActsOnItsOwn(0) &&
               ActsOnItsOwn(STATES & ~PASSIVE) && ActsOnItsOwn(HOLD) && (PASSIVE & HOLD) == 0 &&
               !EndsStatus(0, PASSIVE);
    // Only nofactory keeps the random-bot manager off the bot; nothing on the bot changes, the hold never sets it, it
    // ends no status
    if (name == "nofactory")
        return untouched && !FactoryMayRun(NOFACTORY) && !FactoryMayRun(HOLD | NOFACTORY) && FactoryMayRun(0) &&
               FactoryMayRun(STATES & ~NOFACTORY) && FactoryMayRun(HOLD) && (NOFACTORY & HOLD) == 0 &&
               !EndsStatus(0, NOFACTORY);
    // Only nofly takes the bot's own flying out of a route request (taxis stay); nothing on the bot changes, the hold
    // never sets it, it ends no status
    if (name == "nofly")
        return untouched && !OwnFlyingAllowed(NOFLY) && !OwnFlyingAllowed(HOLD | NOFLY) && OwnFlyingAllowed(0) &&
               OwnFlyingAllowed(STATES & ~NOFLY) && OwnFlyingAllowed(HOLD) && TaxiAllowed(NOFLY) &&
               (NOFLY & HOLD) == 0 && !EndsStatus(0, NOFLY);
    // Only shortavoid shortens the record of failed attempts' expiry base; nothing on the bot changes, the hold never
    // sets it, it ends no status
    if (name == "shortavoid")
        return untouched && ShortAvoid(SHORTAVOID) && ShortAvoid(HOLD | SHORTAVOID) && !ShortAvoid(0) &&
               !ShortAvoid(STATES & ~SHORTAVOID) && !ShortAvoid(HOLD) && (SHORTAVOID & HOLD) == 0 &&
               !EndsStatus(0, SHORTAVOID) && SHORT_AVOID_MS == 20000;
    // Only walkflush writes a walk's MeshMiss rows where it is ordered and where it ends; nothing on the bot changes,
    // the hold never sets it, it ends no status
    if (name == "walkflush")
        return untouched && FlushesWalks(WALKFLUSH) && FlushesWalks(HOLD | WALKFLUSH) && !FlushesWalks(0) &&
               !FlushesWalks(STATES & ~WALKFLUSH) && !FlushesWalks(HOLD) && (WALKFLUSH & HOLD) == 0 &&
               !EndsStatus(0, WALKFLUSH) && StartsFights(WALKFLUSH) && RidesFree(WALKFLUSH) == false;
    // Only freeride prices the rides of a route request at no time; nothing on the bot changes, the hold never sets
    // it, it ends no status, the other route rows stay as they are
    if (name == "freeride")
        return untouched && RidesFree(FREERIDE) && RidesFree(HOLD | FREERIDE) && !RidesFree(0) &&
               !RidesFree(STATES & ~FREERIDE) && !RidesFree(HOLD) && TaxiAllowed(FREERIDE) &&
               OwnFlyingAllowed(FREERIDE) && (FREERIDE & HOLD) == 0 && !EndsStatus(0, FREERIDE);
    // Only joinwait holds a join up; nothing on the bot changes, the hold never sets it, it ends no status
    if (name == "joinwait")
        return untouched && JoinHeldUp(JOINWAIT) && JoinHeldUp(HOLD | JOINWAIT) && !JoinHeldUp(0) &&
               !JoinHeldUp(STATES & ~JOINWAIT) && !JoinHeldUp(HOLD) && !JoinsForced(JOINWAIT) && !(JOINWAIT & HOLD) &&
               !EndsStatus(0, JOINWAIT);
    // Only straight walks a trip directly at any distance; nothing on the bot changes, the hold never sets it, it ends
    // no status, the rides keep their price
    if (name == "straight")
        return untouched && WalksStraight(STRAIGHT) && WalksStraight(HOLD | STRAIGHT) && !WalksStraight(0) &&
               !WalksStraight(STATES & ~STRAIGHT) && !WalksStraight(HOLD) && !RidesFree(STRAIGHT) &&
               !WalksFree(STRAIGHT) && !(STRAIGHT & HOLD) && !EndsStatus(0, STRAIGHT);
    // Only objectives forces an outdoor PvP area; nothing on the bot changes, the hold never sets it, it ends no status
    if (name == "objectives")
        return untouched && ObjectivesForced(OBJECTIVES) && ObjectivesForced(HOLD | OBJECTIVES) &&
               !ObjectivesForced(0) && !ObjectivesForced(STATES & ~OBJECTIVES) && !ObjectivesForced(HOLD) &&
               !JoinsForced(OBJECTIVES) && !(OBJECTIVES & HOLD) && !EndsStatus(0, OBJECTIVES);
    // Only freewalk ends a walk leg by a teleport; nothing on the bot changes, the hold never sets it, it ends no
    // status, the rides keep their price
    if (name == "freewalk")
        return untouched && WalksFree(FREEWALK) && WalksFree(HOLD | FREEWALK) && !WalksFree(0) &&
               !WalksFree(STATES & ~FREEWALK) && !WalksFree(HOLD) && !RidesFree(FREEWALK) && (FREEWALK & HOLD) == 0 &&
               !EndsStatus(0, FREEWALK);
    // Only often makes the `often` trigger fire at every check; nothing on the bot changes, the hold never sets it, it
    // ends no status
    if (name == "often")
        return untouched && OftenFires(OFTEN) && OftenFires(HOLD | OFTEN) && !OftenFires(0) &&
               !OftenFires(STATES & ~OFTEN) && !OftenFires(HOLD) && (OFTEN & HOLD) == 0 && !EndsStatus(0, OFTEN);
    // Only noprofession drops the profession and tool offers; nothing on the bot changes, the hold never sets it, it
    // ends no status
    if (name == "noprofession")
        return untouched && !ProfessionErrandsOffered(NOPROFESSION) && !ProfessionErrandsOffered(HOLD | NOPROFESSION) &&
               ProfessionErrandsOffered(0) && ProfessionErrandsOffered(STATES & ~NOPROFESSION) &&
               ProfessionErrandsOffered(HOLD) && (NOPROFESSION & HOLD) == 0 && !EndsStatus(0, NOPROFESSION);
    // Only leavehold holds the leaving's judgement of a rise (awareness AW55); nothing on the bot changes, the hold
    // never sets it, it ends no status
    if (name == "leavehold")
        return untouched && !LeaveJudged(LEAVEHOLD) && !LeaveJudged(HOLD | LEAVEHOLD) && LeaveJudged(0) &&
               LeaveJudged(STATES & ~LEAVEHOLD) && LeaveJudged(HOLD) && (LEAVEHOLD & HOLD) == 0 &&
               !EndsStatus(0, LEAVEHOLD);
    // Only noretreat keeps the bot from its retreat (awareness AW17); nothing on the bot changes, the hold never sets
    // it, it ends no status
    if (name == "noretreat")
        return untouched && !Retreats(NORETREAT) && !Retreats(HOLD | NORETREAT) && Retreats(0) &&
               Retreats(STATES & ~NORETREAT) && Retreats(HOLD) && (NORETREAT & HOLD) == 0 && !EndsStatus(0, NORETREAT);
    // Only asplayer has the bot followed as a player (pathing PA170); nothing on the bot changes, the hold never sets
    // it, it ends no status
    if (name == "asplayer")
        return untouched && FollowedAsPlayer(ASPLAYER) && FollowedAsPlayer(HOLD | ASPLAYER) && !FollowedAsPlayer(0) &&
               !FollowedAsPlayer(STATES & ~ASPLAYER) && !FollowedAsPlayer(HOLD) && (ASPLAYER & HOLD) == 0 &&
               !EndsStatus(0, ASPLAYER);
    // Only redirect lets the scripted mover run (awareness-2 AS1); nothing on the bot changes, the hold never sets it,
    // it ends no status
    if (name == "redirect")
        return untouched && Redirects(REDIRECT) && Redirects(HOLD | REDIRECT) && !Redirects(0) &&
               !Redirects(STATES & ~REDIRECT) && !Redirects(HOLD) && (REDIRECT & HOLD) == 0 && !EndsStatus(0, REDIRECT);
    // Only steer lets the steering layer's test source add entries (awareness-2 AS5b); nothing on the bot changes, the
    // hold never sets it, it ends no status
    if (name == "steer")
        return untouched && Steers(STEER) && Steers(HOLD | STEER) && !Steers(0) && !Steers(STATES & ~STEER) &&
               !Steers(HOLD) && (STEER & HOLD) == 0 && !EndsStatus(0, STEER);
    // Only noauction drops the auctioneer stops; nothing on the bot changes, the hold never sets it, it ends no status
    if (name == "noauction")
        return untouched && !AuctionStopsOffered(NOAUCTION) && !AuctionStopsOffered(HOLD | NOAUCTION) &&
               AuctionStopsOffered(0) && AuctionStopsOffered(STATES & ~NOAUCTION) && AuctionStopsOffered(HOLD) &&
               (NOAUCTION & HOLD) == 0 && !EndsStatus(0, NOAUCTION);
    // Only holder makes the bot a holder of auction stock; nothing on the bot changes, the hold never sets it, it ends
    // no status
    if (name == "holder")
        return untouched && HolderForced(HOLDER) && HolderForced(HOLD | HOLDER) && !HolderForced(0) &&
               !HolderForced(STATES & ~HOLDER) && !HolderForced(HOLD) && (HOLDER & HOLD) == 0 && !EndsStatus(0, HOLDER);
    // Only bidleast, bidworth and bidend force a kind of bidder, each its own; nothing on the bot changes, the hold
    // never sets them, they end no status
    Set const bidders = BIDLEAST | BIDWORTH | BIDEND;
    if (name == "bidleast" || name == "bidworth" || name == "bidend")
    {
        int const kind = row.bit == BIDLEAST ? 0 : row.bit == BIDWORTH ? 1 : 2;
        return untouched && BidderForced(row.bit) == kind && BidderForced(HOLD | row.bit) == kind &&
               BidderForced(0) == BIDDER_NONE && BidderForced(STATES & ~bidders) == BIDDER_NONE &&
               BidderForced(HOLD) == BIDDER_NONE && (row.bit & HOLD) == 0 && !FlipperForced(row.bit) &&
               !EndsStatus(0, row.bit);
    }
    // Only flipper makes the bot a flipper; nothing on the bot changes, the hold never sets it, it ends no status
    if (name == "flipper")
        return untouched && FlipperForced(FLIPPER) && FlipperForced(HOLD | FLIPPER) && !FlipperForced(0) &&
               !FlipperForced(STATES & ~FLIPPER) && !FlipperForced(HOLD) && (FLIPPER & HOLD) == 0 &&
               BidderForced(FLIPPER) == BIDDER_NONE && !EndsStatus(0, FLIPPER);
    // Only ghoststall stands a ghost's walks of the dead (awareness AW33b); nothing on the bot changes, the hold never
    // sets it, it ends no status
    if (name == "ghoststall")
        return untouched && GhostWalksStand(GHOSTSTALL) && GhostWalksStand(HOLD | GHOSTSTALL) && !GhostWalksStand(0) &&
               !GhostWalksStand(STATES & ~GHOSTSTALL) && !GhostWalksStand(HOLD) && (GHOSTSTALL & HOLD) == 0 &&
               !EndsStatus(0, GHOSTSTALL);
    // Only nodraw puts the bot in the questing draw's control group (questing-4 QU49): nothing on the bot changes, the
    // hold never sets it, it ends no status
    if (name == "nodraw")
        return untouched && DrawHeld(NODRAW) && DrawHeld(HOLD | NODRAW) && !DrawHeld(0) &&
               !DrawHeld(STATES & ~NODRAW) && !DrawHeld(HOLD) && (NODRAW & HOLD) == 0 && !EndsStatus(0, NODRAW);
    // Only nozonedraw holds the zone balance's draws from the bot's far taste (CN19a): nothing on the bot changes, the
    // hold never sets it, it ends no status
    if (name == "nozonedraw")
        return untouched && ZoneDrawHeld(NOZONEDRAW) && ZoneDrawHeld(HOLD | NOZONEDRAW) && !ZoneDrawHeld(0) &&
               !ZoneDrawHeld(STATES & ~NOZONEDRAW) && !ZoneDrawHeld(HOLD) && !DrawHeld(NOZONEDRAW) &&
               !ZoneDrawHeld(NODRAW) && !(NOZONEDRAW & HOLD) && !EndsStatus(0, NOZONEDRAW);
    // Only nofar keeps the planner's far option from the bot (events WHE3d): nothing on the bot changes, the hold never
    // sets it, it ends no status
    if (name == "nofar")
        return untouched && FarHeld(NOFAR) && FarHeld(HOLD | NOFAR) && !FarHeld(0) && !FarHeld(STATES & ~NOFAR) &&
               !FarHeld(HOLD) && !(NOFAR & HOLD) && !EndsStatus(0, NOFAR);
    // Only the two rows replace what the server lets the bot know of the encounters, none before all (pve-development
    // WPE22): nothing on the bot changes, the hold never sets them, they end no status
    if (name == "knowsall")
        return untouched && KnowsEncounters(KNOWSALL) == true && KnowsEncounters(HOLD | KNOWSALL) == true &&
               !KnowsEncounters(0) && !KnowsEncounters(STATES & ~(KNOWSALL | KNOWSNONE)) && !KnowsEncounters(HOLD) &&
               !(KNOWSALL & HOLD) && !EndsStatus(0, KNOWSALL);
    if (name == "knowsnone")
        return untouched && KnowsEncounters(KNOWSNONE) == false && KnowsEncounters(KNOWSALL | KNOWSNONE) == false &&
               !(KNOWSNONE & HOLD) && !EndsStatus(0, KNOWSNONE);
    // Only simbuffs gives the bot the simulated flask and food effects (pve-development WPE34): nothing on the bot
    // changes, the hold never sets it, it ends no status
    if (name == "simbuffs")
        return untouched && BuffsSimulated(SIMBUFFS) && BuffsSimulated(HOLD | SIMBUFFS) && !BuffsSimulated(0) &&
               !BuffsSimulated(STATES & ~SIMBUFFS) && !BuffsSimulated(HOLD) && !(SIMBUFFS & HOLD) &&
               !EndsStatus(0, SIMBUFFS);
    // A bot forms questing groups while free forming is on, an isolated one only under qgroups (groups and guilds
    // WS13c, WS.31, WS.45; consolidation-3 CN19b): nothing on the bot changes, the hold never sets it, ends no status
    if (name == "qgroups")
        return untouched && FormsQuestGroups(0, true) && !FormsQuestGroups(0, false) &&
               FormsQuestGroups(QGROUPS, true) && FormsQuestGroups(QGROUPS, false) &&
               FormsQuestGroups(ISOLATED | QGROUPS, false) && FormsQuestGroups(NOFIGHT | NODAMAGE, true) &&
               FormsQuestGroups(HOLD, true) && !FormsQuestGroups(ISOLATED, true) &&
               !FormsQuestGroups(STATES & ~QGROUPS, true) && (QGROUPS & HOLD) == 0 && !EndsStatus(0, QGROUPS);
    // questonly is the questing test's setting for one bot (consolidation-3 CN37): the reader is true for the setting
    // alone and for the row alone; nothing on the bot changes, the hold never sets it, it ends no status
    if (name == "questonly")
        return untouched && QuestingOnly(0, true) && QuestingOnly(QUESTONLY, false) && !QuestingOnly(0, false) &&
               !QuestingOnly(STATES & ~QUESTONLY, false) && !QuestingOnly(HOLD, false) && (QUESTONLY & HOLD) == 0 &&
               !EndsStatus(0, QUESTONLY);
    // Only isolated sets a test bot apart from free play (consolidation-3 CN19b): a bot under any other row, a trace
    // switch given by hand too, forms, asks and reads offers like a free one; nothing on the bot changes, the hold
    // never sets it, it ends no status
    if (name == "isolated")
        return untouched && !FormsQuestGroups(ISOLATED, true) && !MayAskDungeon(ISOLATED) &&
               !ReadsOffer(ISOLATED, 0, 0) && ReadsOffer(ISOLATED, 3, 3) && FormsQuestGroups(CASTTRACE, true) &&
               MayAskDungeon(CASTTRACE) && ReadsOffer(CASTTRACE, 0, 0) && (ISOLATED & HOLD) == 0 &&
               !EndsStatus(0, ISOLATED);
    // Only noleave keeps a questing member from the one rule's review (groups and guilds WS17c): nothing on the bot
    // changes, the hold never sets it, it ends no status
    if (name == "noleave")
        return untouched && KeepsQuestGroup(NOLEAVE) && KeepsQuestGroup(HOLD | NOLEAVE) && !KeepsQuestGroup(0) &&
               !KeepsQuestGroup(STATES & ~NOLEAVE) && !KeepsQuestGroup(HOLD) && (NOLEAVE & HOLD) == 0 &&
               !EndsStatus(0, NOLEAVE);
    // Only nearspent reads a member's group's near route as spent (groups and guilds WS18h-c): nothing on the bot
    // changes, the hold never sets it, it ends no status
    if (name == "nearspent")
        return untouched && NearSpent(NEARSPENT) && NearSpent(HOLD | NEARSPENT) && !NearSpent(0) &&
               !NearSpent(STATES & ~NEARSPENT) && !NearSpent(HOLD) && (NEARSPENT & HOLD) == 0 &&
               !EndsStatus(0, NEARSPENT);
    // Only firstfight prices the bot's fight at the first fight's default (awareness-3 AT61b) and leaves item use's
    // big cooldown rule no hard fight remembered (combat-foundation CF.209): nothing on the bot changes, the hold
    // never sets it, it ends no status
    if (name == "firstfight")
        return untouched && FirstFight(FIRSTFIGHT) && FirstFight(HOLD | FIRSTFIGHT) && !FirstFight(0) &&
               !FirstFight(STATES & ~FIRSTFIGHT) && !FirstFight(HOLD) && (FIRSTFIGHT & HOLD) == 0 &&
               !EndsStatus(0, FIRSTFIGHT);
    // Only fullability makes one bot fully able (class-combat-5 KG6): without the row the answer is as before;
    // nothing on the bot changes, the hold never sets it, it ends no status
    if (name == "fullability")
        return untouched && FullAbility(FULLABILITY) && FullAbility(HOLD | FULLABILITY) && !FullAbility(0) &&
               !FullAbility(STATES & ~FULLABILITY) && !FullAbility(HOLD) && (FULLABILITY & HOLD) == 0 &&
               !EndsStatus(0, FULLABILITY);
    // Only noway keeps a flight from its look round (awareness-8 BA1b); nothing on the bot changes, the hold never sets
    // it, it ends no status
    if (name == "noway")
        return untouched && !LooksForWay(NOWAY) && !LooksForWay(HOLD | NOWAY) && LooksForWay(0) &&
               LooksForWay(STATES & ~NOWAY) && LooksForWay(HOLD) && (NOWAY & HOLD) == 0 && !EndsStatus(0, NOWAY);
    // Only standshot keeps a melee bot standing before a shooter (awareness-8 BA3); nothing on the bot changes, the
    // hold never sets it, it ends no status
    if (name == "standshot")
        return untouched && !AnswersShot(STANDSHOT) && !AnswersShot(HOLD | STANDSHOT) && AnswersShot(0) &&
               AnswersShot(STATES & ~STANDSHOT) && AnswersShot(HOLD) && (STANDSHOT & HOLD) == 0 &&
               !EndsStatus(0, STANDSHOT);
    // Only followwait keeps a party member waiting behind its leader (awareness-9 BE1c); nothing on the bot changes,
    // the hold never sets it, it ends no status
    if (name == "followwait")
        return untouched && !WalksOnAfter(FOLLOWWAIT) && !WalksOnAfter(HOLD | FOLLOWWAIT) && WalksOnAfter(0) &&
               WalksOnAfter(STATES & ~FOLLOWWAIT) && WalksOnAfter(HOLD) && (FOLLOWWAIT & HOLD) == 0 &&
               !EndsStatus(0, FOLLOWWAIT);
    // Only fiftyway keeps a flight from a free way shorter than 50 yd (awareness-9 BE10); nothing on the bot changes,
    // the hold never sets it, it ends no status
    if (name == "fiftyway")
        return untouched && !TakesShortWay(FIFTYWAY) && !TakesShortWay(HOLD | FIFTYWAY) && TakesShortWay(0) &&
               TakesShortWay(STATES & ~FIFTYWAY) && TakesShortWay(HOLD) && (FIFTYWAY & HOLD) == 0 &&
               !EndsStatus(0, FIFTYWAY) && LooksForWay(FIFTYWAY);
    // Only pullwait holds the pull's wait (combat-foundation CF19a): nothing on the bot changes, the hold never sets
    // it, it ends no status
    if (name == "pullwait")
        return untouched && PullWaitForced(PULLWAIT) && PullWaitForced(HOLD | PULLWAIT) && !PullWaitForced(0) &&
               !PullWaitForced(STATES & ~PULLWAIT) && !PullWaitForced(HOLD) && (PULLWAIT & HOLD) == 0 &&
               !EndsStatus(0, PULLWAIT);
    // Only notaunt keeps the bot's Taunt rows off (combat-foundation CF.259): nothing on the bot changes, the hold
    // never sets it, it ends no status
    if (name == "notaunt")
        return untouched && !Taunts(NOTAUNT) && !Taunts(HOLD | NOTAUNT) && Taunts(0) && Taunts(STATES & ~NOTAUNT) &&
               Taunts(HOLD) && (NOTAUNT & HOLD) == 0 && !EndsStatus(0, NOTAUNT);
    // A bot asks for dungeon parties, an isolated one only under asks (test-tools-4 TV.8): nothing on the bot
    // changes, the hold never sets it, it ends no status
    if (name == "asks")
        return untouched && MayAskDungeon(ASKS) && MayAskDungeon(0) && MayAskDungeon(ISOLATED | ASKS) &&
               MayAskDungeon(HOLD) && !MayAskDungeon(HOLD | ISOLATED) && !MayAskDungeon(STATES & ~ASKS) &&
               (ASKS & HOLD) == 0 && !EndsStatus(0, ASKS);
    // Only earnhour closes the income hour at each money change (economy EC4b): nothing on the bot changes, the hold
    // never sets it, it ends no status
    if (name == "earnhour")
        return untouched && ClosesEarnHour(EARNHOUR) && ClosesEarnHour(HOLD | EARNHOUR) && !ClosesEarnHour(0) &&
               !ClosesEarnHour(STATES & ~EARNHOUR) && !ClosesEarnHour(HOLD) && (EARNHOUR & HOLD) == 0 &&
               !EndsStatus(0, EARNHOUR);
    // Only shortbound shortens the no-option bound and its fallback's clocks (planner-4 PW1b): nothing on the bot
    // changes, the hold never sets it, it ends no status
    if (name == "shortbound")
        return untouched && BoundShortened(SHORTBOUND) && BoundShortened(HOLD | SHORTBOUND) && !BoundShortened(0) &&
               !BoundShortened(STATES & ~SHORTBOUND) && !BoundShortened(HOLD) && (SHORTBOUND & HOLD) == 0 &&
               !EndsStatus(0, SHORTBOUND) && SHORT_BOUND_ANSWERS < 5 && SHORT_BOUND_ASK_MS < SHORT_BOUND_FALLBACK_MS;
    // Only quickorder quickens the bot's field orders (questing-4 QU55): nothing on the bot changes, the hold never
    // sets it, it ends no status
    if (name == "quickorder")
        return untouched && OrdersQuickened(QUICKORDER) && OrdersQuickened(HOLD | QUICKORDER) && !OrdersQuickened(0) &&
               !OrdersQuickened(STATES & ~QUICKORDER) && !OrdersQuickened(HOLD) && (QUICKORDER & HOLD) == 0 &&
               !EndsStatus(0, QUICKORDER);
    // Only joins makes every offer the bot may take a forced Join; nothing on the bot changes, the hold never sets it,
    // it ends no status
    if (name == "joins")
        return untouched && JoinsForced(JOINS) && JoinsForced(HOLD | JOINS) && !JoinsForced(0) &&
               !JoinsForced(STATES & ~JOINS) && !JoinsForced(HOLD) && (JOINS & HOLD) == 0 && !EndsStatus(0, JOINS);
    // Only nogrind (and nofight) hold the grind pick (questing-3 QT48, QT.47): nogrind starts no other gate's fight
    // refusal, nothing on the bot changes, the hold never sets it, it ends no status
    if (name == "nogrind")
        return untouched && !GrindPicks(NOGRIND) && !GrindPicks(HOLD | NOGRIND) && !GrindPicks(NOFIGHT) &&
               GrindPicks(0) && GrindPicks(HOLD) && GrindPicks(STATES & ~(NOGRIND | NOFIGHT)) &&
               StartsFights(NOGRIND) && (NOGRIND & HOLD) == 0 && !EndsStatus(0, NOGRIND);
    // Only nomeet refuses the way to the party's meeting place (groups and guilds WS12d); nothing on the bot changes,
    // the hold never sets it, it ends no status
    if (name == "nomeet")
        return untouched && MeetRefused(NOMEET) && MeetRefused(HOLD | NOMEET) && !MeetRefused(0) &&
               !MeetRefused(STATES & ~NOMEET) && !MeetRefused(HOLD) && (NOMEET & HOLD) == 0 && !EndsStatus(0, NOMEET);
    // Only slowplan makes the bot's planner jobs late (planner-pool); nothing on the bot changes, the hold never sets
    // it, and it ends no status
    if (name == "slowplan")
        return untouched && PlansSlowed(SLOWPLAN) && PlansSlowed(HOLD | SLOWPLAN) && !PlansSlowed(0) &&
               !PlansSlowed(STATES & ~SLOWPLAN) && !PlansSlowed(HOLD) && (SLOWPLAN & HOLD) == 0 &&
               GateOf(SLOWPLAN).planner && !EndsStatus(0, SLOWPLAN);
    // Only casttrace traces the combat engine and the recovery's branches (AU25); nothing on the bot changes, the hold
    // never sets it, it ends no status
    if (name == "casttrace")
        return !applied.god && !applied.botImmune && !applied.petImmune && applied.traced && !units.traced &&
               CombatTraced(CASTTRACE) && CombatTraced(HOLD | CASTTRACE) && !CombatTraced(0) &&
               !CombatTraced(STATES & ~CASTTRACE) && !CombatTraced(HOLD) && CastsOnItsOwn(CASTTRACE) &&
               RecoverTraced(CASTTRACE) && RecoverTraced(HOLD | CASTTRACE) && !RecoverTraced(0) &&
               !RecoverTraced(STATES & ~CASTTRACE) && !RecoverTraced(HOLD) && (CASTTRACE & HOLD) == 0 &&
               !EndsStatus(0, CASTTRACE);
    // Only agedeath ages a death (by 65 minutes, also a day-old one); nothing on the bot changes, the hold never sets
    // it, it ends no status
    if (name == "agedeath")
        return untouched && DeathAgeSeconds(30, AGEDEATH) == 30 + 65 * 60 &&
               DeathAgeSeconds(86400, HOLD | AGEDEATH) == 86400 + AGED_DEATH_SECONDS && DeathAgeSeconds(30, 0) == 30 &&
               DeathAgeSeconds(30, STATES & ~AGEDEATH) == 30 && DeathAgeSeconds(30, HOLD) == 30 &&
               (AGEDEATH & HOLD) == 0 && !EndsStatus(0, AGEDEATH);
    // Only nomount keeps the bot on foot; nothing on the bot changes, the hold never sets it, it ends no status
    if (name == "nomount")
        return !applied.god && !applied.botImmune && !applied.petImmune && applied.applies == 0 &&
               !MountsOnItsOwn(NOMOUNT) && !MountsOnItsOwn(HOLD | NOMOUNT) && MountsOnItsOwn(0) &&
               MountsOnItsOwn(HOLD | NOFIGHT | NODAMAGE | NODESTROY) && (NOMOUNT & HOLD) == 0 &&
               !EndsStatus(0, NOMOUNT);
    // Only takequest lets the dungeon take list pass noquest (dungeons WD27-ii): nothing on the bot changes, the hold
    // never sets it, it ends no status, every other quest choice stays held
    if (name == "takequest")
        return untouched && DungeonTakeAllowed(HOLD | TAKEQUEST) && !DungeonTakeAllowed(HOLD) &&
               !QuestChoicesAllowed(HOLD | TAKEQUEST) && (TAKEQUEST & HOLD) == 0 && !EndsStatus(0, TAKEQUEST);
    return false;
}

void TestTable()
{
    for (Row const& row : ROWS)
        Check(RowWorks(row), std::string("row ") + row.name + " (" + KindName(row.kind) + "): " +
                                 (row.kind == Kind::Hold ? "its gate reads it" : "its reader and apply then undo"));
    Check(HOLD == (PLANNER | STATUS | ERRAND | HEARTH | NOQUEST) && HOLD == CHOICES, "hold: the five hold rows");
    Check(Parse("planner,status,errand,hearth,noquest").set == HOLD &&
              Format(HOLD) == "planner,status,errand,hearth,noquest",
          "hold: parses and formats as the five hold rows");
    {
        Order questOrder;
        questOrder.quest = 7;
        Check(HasTrip(questOrder) && TakeNow(questOrder, false) && !TakeNow(questOrder, true),
              "quest order: counts as a trip (waits out of combat)");
        Order errandOrder;
        errandOrder.errand = 0;  // for what is due
        Order released = Release(0);
        Merge(released, std::move(errandOrder));
        Check(HasTrip(released) && NeedsNewRpg(released) && !TakeNow(released, true) && released.errand == 0,
              "errand order: a trip, also for what is due, and kept when merged onto a release");
        Order statusOrder;
        statusOrder.status = "grind";
        statusOrder.entry = 3;
        Order flushOrder;
        flushOrder.flush = true;
        Check(HasTrip(statusOrder) && !TakeNow(statusOrder, true) && !HasTrip(flushOrder) && TakeNow(flushOrder, true),
              "status order: counts as a trip; a flush does not and is taken in combat");
        Order passiveOrder;
        passiveOrder.on = PASSIVE;
        Order aboardOrder;
        aboardOrder.on = PASSIVE;
        aboardOrder.aboard = 9;
        Check(!NeedsNewRpg(passiveOrder) && NeedsNewRpg(questOrder) && NeedsNewRpg(statusOrder) &&
                  NeedsNewRpg(flushOrder) && NeedsNewRpg(aboardOrder),
              "new rpg: only a pure constraint change applies without it (a party member's passive, CFM5)");
        Merge(flushOrder, std::move(statusOrder));
        Check(flushOrder.flush && flushOrder.status == "grind" && flushOrder.entry == 3,
              "status order merged onto a flush: both stay");
        Order sightOrder;
        sightOrder.sight = 8670;
        sightOrder.sightObject = true;
        Check(!HasTrip(sightOrder) && TakeNow(sightOrder, true) && !NeedsNewRpg(sightOrder),
              "sight probe (PA206): no trip, taken in a fight, needs no new rpg strategy");
        Merge(flushOrder, std::move(sightOrder));
        Check(flushOrder.sight == 8670 && flushOrder.sightObject && flushOrder.status == "grind",
              "sight probe merged onto a trip: both stay");
        Order talkOrder;
        talkOrder.talkFlight = 11800;
        Check(!HasTrip(talkOrder) && TakeNow(talkOrder, false) && !TakeNow(talkOrder, true),
              "talk flight (PF9a): no trip, waits for the fight's end");
        Merge(flushOrder, std::move(talkOrder));
        Check(flushOrder.talkFlight == 11800 && flushOrder.sight == 8670, "talk flight merged: both stay");
        Order placedAt = aboardOrder;
        placedAt.aboardAt = 1;
        Order plain;
        plain.aboard = 7;
        Merge(placedAt, std::move(plain));
        Order named;
        named.aboard = 8;
        named.aboardAt = 2;
        Order later = aboardOrder;
        Merge(later, std::move(named));
        Check(placedAt.aboard == 7 && !placedAt.aboardAt && later.aboard == 8 && later.aboardAt == 2,
              "aboard merged: the later placement replaces the earlier with its offset or without one (PA76)");
    }
    Parsed const unknown = Parse("nofight,ghost");
    Check(unknown.set == 0 && unknown.bad == "ghost", "parse: an unknown name is refused with the word");
    Check(Parse("Hearth").set == 0 && Parse("Hearth").bad == "Hearth" && Parse("all").set == 0,
          "parse: names are exact (no case folding, no 'all')");
    Check(Parse("nofight nodamage").set == (NOFIGHT | NODAMAGE) &&
              Parse(" nofight, nodamage ").set == (NOFIGHT | NODAMAGE),
          "parse: commas or spaces between names");
    Check(Parse("").set == 0 && Parse("").bad.empty(), "parse: an empty list is no names, not an unknown one");
    {
        Order first;
        first.on = TACTICS;
        first.tactics = 5;
        first.tune = 1;
        Order other;
        other.on = NOFIGHT;
        Merge(first, std::move(other));
        Order later;
        later.on = TACTICS;
        later.tactics = 9;
        later.tune = 2;
        later.skill = 60;
        Order swapped = first;
        Merge(swapped, std::move(later));
        Check(first.tactics == 5 && first.tune == 1 && (first.on & TACTICS) && swapped.tactics == 9 &&
                  swapped.tune == 2 && swapped.skill == 60,
              "tactics: a pending order keeps its set through another row's order, a later set wins (CF.335)");
    }
    Check(Format(0) == "none" && Format(NOFIGHT | HEARTH) == "hearth,nofight", "format: none and table order");
    Check(Names() ==
              "planner, status, errand, hearth, noquest, nofight, nodamage, flyfail, flyabort, nodestroy, notaxi, "
              "nomount, flee, nouse, nospend, realmaster, onsight, nofly, nocast, novendor, noplan, freeride, "
              "shortgiveup, walkflush, casttrace, anypath, shortavoid, agedeath, passive, nofactory, "
              "freewalk, often, noprofession, ghoststall, slowplan, noauction, joins, nomeet, leavehold, nogrind, "
              "holder, bidleast, bidworth, bidend, flipper, noretreat, asplayer, redirect, nodraw, quickorder, "
              "clientlog, steer, slow, qgroups, takequest, noleave, nearspent, firstfight, pullwait, notaunt, "
              "asks, earnhour, tactics, shortbound, nozonedraw, isolated, questonly, nofar, straight, "
              "objectives, joinwait, knowsall, knowsnone, simbuffs, fullability, noway, "
              "standshot, followwait, fiftyway",
          "names: every row for refusals");
    // The offer rule (test-tools-4 TV.8): a free bot reads the offers with no crew, an isolated bot its crew's
    Check(ReadsOffer(0, 0, 0) && ReadsOffer(HOLD, 0, 0), "offers: a free bot reads an offer with no crew");
    Check(!ReadsOffer(0, 0, 3), "offers: a free bot does not read a crew's offer");
    Check(ReadsOffer(ISOLATED, 3, 3), "offers: an isolated bot reads its own crew's offer");
    Check(!ReadsOffer(ISOLATED, 3, 4), "offers: an isolated bot does not read another crew's offer");
    Check(!ReadsOffer(ISOLATED, 3, 0), "offers: an isolated bot with a crew does not read an offer with no crew");
    Check(!ReadsOffer(ISOLATED, 0, 0), "offers: an isolated bot without a crew reads no offer");
    Check(!ReadsOffer(ISOLATED | ASKS, 0, 0) && ReadsOffer(ISOLATED | ASKS, 3, 3),
          "offers: asks changes nothing about offers");
    Check(
        Parse("flyfail").set == FLYFAIL && Format(FLYFAIL | NOFIGHT) == "nofight,flyfail" && (FLY_FAILS & CHOICES) == 0,
        "fly rows: state rows (hold never sets them), parsed and formatted");
    Check(Parse("fightready").set == 0 && Parse("joinroll").bad == "joinroll" && Parse("flee").set == FLEE &&
              Format(FLEE | FLYFAIL) == "flyfail,flee" && (FLEE & (CHOICES | FLY_FAILS | NODESTROY)) == 0,
          "fight rows: fightready and joinroll are gone (WP23), flee is a state row of its own");
    Check(Parse("nodestroy").set == NODESTROY && Format(NODESTROY | NOFIGHT) == "nofight,nodestroy",
          "nodestroy: a state row, parsed and formatted");
    Check(Parse("notaxi").set == NOTAXI && Format(NOTAXI | NOFIGHT) == "nofight,notaxi",
          "notaxi: a state row, parsed and formatted");
    Check(Parse("nofly,notaxi").set == (NOFLY | NOTAXI) && Format(NOFLY | NOTAXI) == "notaxi,nofly" &&
              (NOFLY & (CHOICES | NOTAXI | FLY_FAILS)) == 0,
          "nofly: a state row of its own beside notaxi, parsed and formatted");
    Check(Parse("freeride,nofight").set == (FREERIDE | NOFIGHT) && Format(FREERIDE | NOFLY) == "nofly,freeride" &&
              (FREERIDE & (CHOICES | NOTAXI | NOFLY | FLY_FAILS)) == 0,
          "freeride: a state row of its own beside the route rows, parsed and formatted");
    Check(Parse("walkflush,nofight").set == (WALKFLUSH | NOFIGHT) &&
              Format(WALKFLUSH | FREERIDE) == "freeride,walkflush" && (WALKFLUSH & (CHOICES | FREERIDE)) == 0,
          "walkflush: a state row of its own, parsed and formatted");
    Check(Parse("nouse,nospend").set == (NOUSE | NOSPEND) &&
              Format(NOUSE | NOSPEND | NOFIGHT) == "nofight,nouse,nospend" &&
              ((NOUSE | NOSPEND) & (CHOICES | FLY_FAILS | NODESTROY | FLEE)) == 0,
          "item use rows: nouse and nospend are state rows, parsed and formatted");
    Check(GiverSought(true, false, 0) && GiverSought(false, true, 0) && GiverSought(true, false, NOQUEST) &&
              GiverSought(true, true, NOQUEST) && !GiverSought(false, true, NOQUEST) && !GiverSought(false, false, 0) &&
              GiverSought(false, true, HOLD & ~NOQUEST),
          "noquest: the giver search seeks a giver for a turn-in, never for an accept the bot may not make");
    Check(StartItemQuestTaken(true, 0) && !StartItemQuestTaken(false, 0) && !StartItemQuestTaken(true, NOQUEST) &&
              !StartItemQuestTaken(true, HOLD) && StartItemQuestTaken(true, HOLD & ~NOQUEST),
          "noquest: a quest a bag item starts (the accept's source other) is not taken while the bot may accept none");
    Check(DungeonTakeAllowed(0) && !DungeonTakeAllowed(NOQUEST) && !DungeonTakeAllowed(HOLD) &&
              DungeonTakeAllowed(HOLD | TAKEQUEST) && DungeonTakeAllowed(NOQUEST | TAKEQUEST) &&
              !QuestChoicesAllowed(HOLD | TAKEQUEST) && !StartItemQuestTaken(true, HOLD | TAKEQUEST) &&
              !GiverSought(false, true, HOLD | TAKEQUEST) && (TAKEQUEST & HOLD) == 0 &&
              Format(TAKEQUEST) == "takequest" && Parse("noquest,takequest").set == (NOQUEST | TAKEQUEST) &&
              !EndsStatus(0, TAKEQUEST),
          "takequest: only the dungeon take list passes noquest; every other quest choice stays held");
}

void TestHeldIdle()
{
    ModelBot bot;
    Check(bot.Update() == Step::Goal, "free: the idle bot takes a planner goal");
    Check(bot.Update(false) == Step::Pick, "free: no goal, the weighted pick");
    bot.status = Status::Wander;
    bot.Post(On(HOLD));
    Check(bot.Update() == Step::Order && bot.status == Status::Idle && bot.constraintRows == 1,
          "hold: ends the current status, one Constraint row");
    bool still = true;
    for (int i = 0; i < 100; ++i)
        still = still && bot.Update() == Step::Nothing && bot.Update(false) == Step::Nothing;
    Check(still, "held: idle updates pick no goal and no status");
    Check((bot.set & ERRAND) && !HearthAllowed(bot.set), "held: the errand row on, no inn, no hearth");
    ModelBot idle;
    idle.Post(On(HOLD));
    idle.Update();
    Check(idle.constraintRows == 1, "hold on an idle bot: its Constraint row is written all the same");
}

void TestOrderWhileHeld()
{
    char const* const ends[] = {"arrived", "abort", "stop"};
    for (char const* end : ends)
    {
        ModelBot bot;
        bot.Post(On(HOLD));
        bot.Update();
        bot.Post(Go("goldshire"));
        Check(bot.Update() == Step::Order && bot.status == Status::Travel,
              "held: an order is taken at the next update, no release first");
        Check(bot.Update() == Step::Busy, "held: the trip runs");
        bot.Post(On(HOLD));  // a repeated hold on the trip does not end it
        bot.Update();
        Check(bot.status == Status::Travel, "held: a repeated hold keeps the order's trip");
        if (std::string(end) == "stop")
        {
            bot.Post(Stop());
            bot.Update();
        }
        else
            bot.status = Status::Idle;  // Travel arrived / abort:<reason> end in RpgStatus::End
        Check(bot.status == Status::Idle && bot.set == HOLD && bot.Update() == Step::Nothing &&
                  bot.Update(false) == Step::Nothing,
              std::string("held again after ") + end);
    }
}

void TestRelease()
{
    ModelBot bot;
    bot.Post(On(HOLD | NOFIGHT));
    bot.Update();
    bot.Post(Release(HEARTH));  // `route release <bot> hearth`
    bot.Update();
    Check(bot.Update() == Step::Goal && bot.Update(false) == Step::Pick, "partial release: planner and status free");
    Check(!(bot.set & ERRAND) && !HearthAllowed(bot.set), "partial release: hearth stays off");
    bot.Post(Release(0));
    bot.Update();
    Check(bot.set == NOFIGHT && HearthAllowed(bot.set), "full release: no choice row kept");
    Check(bot.units.botImmune && !StartsFights(bot.set), "release: a state row stays (nofight)");
    ModelBot ready;
    ready.Post(On(HOLD | FLEE | NODESTROY));
    ready.Update();
    ready.Post(Release(0));
    ready.Update();
    Check(ready.set == (FLEE | NODESTROY), "release: flee and nodestroy stay");
    ModelBot moving;
    moving.status = Status::Travel;
    moving.Post(Release(0));
    moving.Update();
    Check(moving.status == Status::Travel, "release: does not end the current trip");
    Check(FreesErrands(HOLD, PLANNER | STATUS | HEARTH) && FreesErrands(ERRAND | NOFIGHT, NOFIGHT),
          "release: clearing the errand row frees the errand checks");
    Check(!FreesErrands(HOLD, HOLD) && !FreesErrands(0, 0) && !FreesErrands(HOLD & ~ERRAND, 0) &&
              !FreesErrands(0, ERRAND),
          "release: the errand checks stay as they are unless the errand row turns off");
    // ApplyTravelOrder's own errand-check forget (the order's before and after sets) is the same predicate
    int errandCases = 0;
    bool errandSame = true;
    constexpr Set SUBSETS[] = {0,       ERRAND,           PLANNER,           ERRAND | PLANNER,
                               NOFIGHT, ERRAND | NOFIGHT, PLANNER | NOFIGHT, ERRAND | PLANNER | NOFIGHT};
    for (Set const before : SUBSETS)
        for (Set const on : SUBSETS)
            for (Set const off : SUBSETS)
            {
                Set const after = Next(before, on, off);
                errandSame = errandSame && FreesErrands(before, after) == ((before & ERRAND) && !(after & ERRAND));
                errandSame = errandSame && !FreesErrands(before, Next(before, 0, 0)) && Next(before, 0, 0) == before;
                ++errandCases;
            }
    Check(errandSame && errandCases == 512, "release: FreesErrands equals the errand row turning from held to free");
    // A release (professions WR30): some hold row turns off. The planner goals end there (goal-apply selftest)
    Check(Releases(HOLD, Next(HOLD, 0, HOLD)) && Releases(HOLD, NOQUEST) && Releases(PLANNER | NOFIGHT, NOFIGHT),
          "release: a hold row turning off is a release, also with rows kept");
    Check(!Releases(0, Next(0, 0, HOLD)) && !Releases(HOLD, HOLD) && !Releases(NOFIGHT | NODAMAGE, 0) &&
              !Releases(0, HOLD),
          "release: no hold row turning off (a free bot, a hold, a state row) is none");
}

void TestStates()
{
    ModelBot bot;
    bot.status = Status::Wander;
    bot.Post(On(NOFIGHT | NODAMAGE));
    bot.Update();
    Check(bot.status == Status::Wander && bot.units.botImmune && bot.units.god,
          "state rows: applied, the current status runs on");
    Check(bot.Update() == Step::Busy, "state rows: no hold, the bot plays on");
    bot.Post(Off(NODAMAGE));
    bot.Update();
    Check(bot.units.botImmune && !bot.units.god && bot.status == Status::Wander, "state off: only its row undone");
    ModelUnits later;
    later.hasPet = false;
    ChangeStates(MODEL_OPS, later, 0, NOFIGHT);
    later.hasPet = true;  // summoned after the constraint was set
    KeepStates(MODEL_OPS, later, NOFIGHT);
    Check(later.botImmune && later.petImmune && !later.god, "keep: a pet summoned later gets nofight");
    ModelUnits none;
    KeepStates(MODEL_OPS, none, HOLD);
    Check(none.applies == 0, "keep: no state row set, nothing applied");
}

void TestMerge()
{
    ModelBot bot;
    bot.Post(On(HOLD));
    bot.Post(Go("goldshire"));
    Check(bot.pending && bot.pending->on == HOLD && bot.pending->place == "goldshire",
          "merge: hold then go keeps both");
    bot.Update();
    Check(bot.set == HOLD && bot.status == Status::Travel, "merge: held and travelling after one update");
    ModelBot other;
    other.Post(Go("goldshire"));
    other.Post(On(HOLD));
    Check(other.pending->place == "goldshire" && other.pending->on == HOLD, "merge: go then hold keeps both");
    other.Post(Stop());
    Check(other.pending->stop && other.pending->on == HOLD, "merge: a later stop replaces the trip, keeps the hold");
    other.Post(Go("stormwind"));
    Check(!other.pending->stop && other.pending->place == "stormwind", "merge: a later go replaces the stop");
    ModelBot bits;
    bits.Post(On(NOFIGHT | HEARTH));
    bits.Post(Off(NOFIGHT));
    Check(bits.pending->on == HEARTH && bits.pending->off == NOFIGHT, "merge: a later off wins for its bit only");
    bits.Post(On(NOFIGHT));
    Check(bits.pending->on == (HEARTH | NOFIGHT) && bits.pending->off == 0, "merge: a later on wins back");
    bits.Post(Aboard(20808));
    bits.Update();
    Check(bits.set == (HEARTH | NOFIGHT) && bits.aboard == 20808, "merge: constraints and aboard in one take");
    // Questing-3 QT25b: `route remember` after a release in one take; the order applies it after the release
    ModelBot remembering;
    remembering.Post(Off(HOLD));
    Order memory;
    memory.rememberNode = 11990;
    memory.remember = "dry";
    remembering.Post(std::move(memory));
    remembering.Post(On(NOFIGHT));
    Check(remembering.pending->off == HOLD && remembering.pending->rememberNode == 11990 &&
              remembering.pending->remember == "dry" && remembering.pending->on == NOFIGHT,
          "merge: a release, a memory and a later constraint stay one order");
    Order forget;
    forget.forget = true;
    remembering.Post(std::move(forget));
    remembering.Post(On(HEARTH));
    Check(remembering.pending->forget && !remembering.pending->rememberNode,
          "merge: a forget stays through later orders and drops a memory posted before it (mutant: Merge without "
          "`forget`)");
    // Planner PN48: a field order posted after a constraint in one take keeps its allowance
    ModelBot field;
    field.Post(Off(HOLD));
    Order ordered = Go("field");
    ordered.field = true;
    ordered.minutes = 10.0f;
    ordered.detour = 184.0f;
    field.Post(std::move(ordered));
    Check(field.pending->field && field.pending->minutes == 10.0f && field.pending->detour == 184.0f,
          "merge: a field order after a constraint keeps its stay and its allowance");
}

void TestTakeAtNextUpdate()
{
    ModelBot bot;
    bot.status = Status::Wander;
    bot.inCombat = true;
    bot.Post(On(HOLD));
    Check(bot.Update() == Step::Order && bot.set == HOLD && bot.status == Status::Idle,
          "hold: applied at the next update, also in combat");
    bot.Post(On(NOFIGHT));
    Check(bot.Update() == Step::Order && bot.units.botImmune, "nofight: applied in combat (it ends the fight)");
    bot.Post(Go("goldshire"));
    Check(bot.Update() == Step::Nothing && bot.pending, "trip: waits while the bot fights");
    bot.inCombat = false;
    Check(bot.Update() == Step::Order && bot.status == Status::Travel, "trip: taken at the first update out of combat");
    ModelBot merged;
    merged.inCombat = true;
    merged.Post(On(HOLD));
    merged.Post(Go("goldshire"));
    Check(merged.Update() != Step::Order && merged.pending, "hold with a trip: both wait for the end of combat");
    merged.inCombat = false;
    Check(merged.Update() == Step::Order && merged.set == HOLD && merged.status == Status::Travel,
          "hold with a trip: both at the first update out of combat");
    ModelBot boarding;
    boarding.inCombat = true;
    boarding.Post(Aboard(20808));
    Check(boarding.Update() != Step::Order && boarding.pending && !boarding.aboard,
          "aboard: waits while the bot fights");
}

// The set is two 64-bit words: a high bit of either goes through every step that carries a set as a low one does. Each
// step's type is checked too, and that a Set does not convert to an integer
void TestWidth()
{
    static_assert(!std::is_convertible_v<Set, std::uint64_t> && !std::is_convertible_v<Set, std::uint32_t> &&
                      std::is_same_v<decltype(Row::bit), Set> && std::is_same_v<decltype(Parsed::set), Set> &&
                      std::is_same_v<decltype(CHOICES), Set const> && std::is_same_v<decltype(STATES), Set const> &&
                      std::is_same_v<decltype(HOLD), Set const> && std::is_same_v<decltype(FREEWALK), Set const>,
                  "the table, a parse and the row groups hold a Set");
    static_assert(std::is_same_v<decltype(&Next), Set (*)(Set, Set, Set)> &&
                      std::is_same_v<decltype(&Format), std::string (*)(Set)> &&
                      std::is_same_v<decltype(&EndsStatus), bool (*)(Set, Set)> &&
                      std::is_same_v<decltype(&Releases), bool (*)(Set, Set)> &&
                      std::is_same_v<decltype(&FreesErrands), bool (*)(Set, Set)> &&
                      std::is_same_v<decltype(&GateOf), IdleGate (*)(Set)> &&
                      std::is_same_v<decltype(StateOps<ModelUnits>::bit), Set>,
                  "every step that carries a set takes a Set");
    constexpr Set HIGH = Bit(62);  // the state row tactics (CF21c): no hold row
    constexpr Set TOP = Bit(63);   // the state row shortbound (planner-4 PW1b): no hold row
    constexpr Set WIDE = Bit(64);  // the state row nozonedraw, the first of the high word
    static_assert(HIGH == TACTICS && !(HIGH & CHOICES) && TOP == SHORTBOUND && (TOP & STATES) && !(TOP & CHOICES),
                  "bit 62 is the state row tactics, bit 63 the state row shortbound");
    Check(Next(0, HIGH | TOP, 0) == (HIGH | TOP) && Next(HIGH | TOP | NOFIGHT, 0, HIGH) == (TOP | NOFIGHT) &&
              Next(FREEWALK, HIGH, FREEWALK) == HIGH,
          "width: Next sets and clears bits 62 and 63 beside bit 31 and a low one");
    Check(!EndsStatus(0, HIGH | TOP) && EndsStatus(HIGH, HIGH | HEARTH) && !Releases(HIGH | TOP, 0) &&
              Releases(HIGH | ERRAND, HIGH) && FreesErrands(TOP | ERRAND, TOP) && GateOf(HIGH | TOP).planner,
          "width: a high bit is no hold row (no status end, no release); hold rows beside it read as before");
    Check(
        Format(HIGH | TOP | NOFIGHT | FREEWALK) == "nofight,freewalk,tactics,shortbound" && Format(TOP) == "shortbound",
        "width: Format names the rows up to bit 63");
    Order merged = On(HIGH | NOFIGHT);
    Merge(merged, Off(NOFIGHT));
    Check(merged.on == HIGH && merged.off == NOFIGHT, "width: Merge keeps an earlier high on bit");
    Merge(merged, Off(HIGH));
    Merge(merged, On(TOP));
    Check(merged.on == TOP && merged.off == (HIGH | NOFIGHT), "width: Merge's later off and on win for high bits");
    ModelBot bot;
    bot.Post(On(HOLD | HIGH | TOP));
    bot.Update();
    Check(bot.set == (HOLD | HIGH | TOP) && bot.status == Status::Idle, "width: the model bot keeps bits 62 and 63");
    bot.Post(Release(0));
    bot.Update();
    Check(bot.set == (HIGH | TOP), "width: a release clears the hold rows and keeps the high bits");
    bot.Post(Off(TOP));
    bot.Update();
    Check(bot.set == HIGH, "width: an off order clears bit 63 alone");
    static_assert(WIDE == NOZONEDRAW && (WIDE & STATES) && !(WIDE & CHOICES) && !(WIDE & Bit(0)) &&
                      Count(WIDE | TOP) == 2 && Bit(127) != Bit(63),
                  "the two words are separate bits");
    Check(Next(0, WIDE | TOP, 0) == (WIDE | TOP) && Next(WIDE | TOP, 0, TOP) == WIDE && !EndsStatus(0, WIDE),
          "width: Next sets and clears bits of both words");
    Check(Format(WIDE | TOP) == "shortbound,nozonedraw" && Parse("nozonedraw,noquest").set == (WIDE | NOQUEST),
          "width: Format and Parse reach the high word");
    Order high = On(WIDE | NOFIGHT);
    Merge(high, Off(NOFIGHT));
    Check(high.on == WIDE && high.off == NOFIGHT, "width: Merge keeps an earlier high word bit");
    ModelBot wide;
    wide.Post(On(HOLD | WIDE));
    wide.Update();
    wide.Post(Release(0));
    wide.Update();
    Check(wide.set == WIDE, "width: a release clears the hold rows and keeps the high word");
    std::string free;
    for (int b = 0; b < SET_BITS; ++b)
        if (!((CHOICES | STATES) & Bit(b)))
            free += (free.empty() ? "" : " ") + std::to_string(b);
    std::printf("free bits: %d of %d (%s)\n", FREE_BITS, SET_BITS, free.c_str());
    Check(FREE_BITS == SET_BITS - static_cast<int>(std::size(ROWS)) && FREE_BITS > 0,
          "width: the free bits are the rows' rest");
}
}  // namespace

int main()
{
    TestTable();
    TestHeldIdle();
    TestOrderWhileHeld();
    TestRelease();
    TestStates();
    TestMerge();
    TestTakeAtNextUpdate();
    TestWidth();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
