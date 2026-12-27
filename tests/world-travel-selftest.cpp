/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the honest world travel rules (src/Ai/World/Rpg/WorldTravelRules.h): the sight rule for
// teleports, the busy test, the corpse-run limit, the Stuck cause classification with its precedence, the position
// packing of the Stuck event and the avoided-spot memo.
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "WorldTravelRules.h"

using WorldTravel::SightPoint;
using WorldTravel::StuckCause;
using WorldTravel::StuckInput;

namespace
{
constexpr uint32_t MAP_KALIMDOR = 1;
constexpr uint32_t MAP_EASTERN = 0;
constexpr float RADIUS = 300.0f;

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

void CheckSight()
{
    SightPoint const from{MAP_KALIMDOR, 1000.0f, 1000.0f, 50.0f};
    SightPoint const to{MAP_KALIMDOR, 5000.0f, 5000.0f, 10.0f};

    Check(WorldTravel::SeesTeleport({MAP_KALIMDOR, 1100.0f, 1000.0f, 50.0f}, from, to, RADIUS), "viewer near the bot");
    Check(WorldTravel::SeesTeleport({MAP_KALIMDOR, 5000.0f, 5299.0f, 10.0f}, from, to, RADIUS),
          "viewer near the destination");
    Check(!WorldTravel::SeesTeleport({MAP_KALIMDOR, 3000.0f, 3000.0f, 0.0f}, from, to, RADIUS), "viewer between, far");
    Check(!WorldTravel::SeesTeleport({MAP_KALIMDOR, 1301.0f, 1000.0f, 50.0f}, from, to, RADIUS),
          "viewer just outside the radius");
    Check(!WorldTravel::SeesTeleport({MAP_KALIMDOR, 1300.0f, 1000.0f, 50.0f}, from, to, RADIUS),
          "boundary: exactly at the radius is outside");
    Check(WorldTravel::SeesTeleport({MAP_KALIMDOR, 1299.0f, 1000.0f, 50.0f}, from, to, RADIUS),
          "boundary: just inside the radius");
    Check(!WorldTravel::SeesTeleport({MAP_EASTERN, 1000.0f, 1000.0f, 50.0f}, from, to, RADIUS),
          "same coordinates on another map");
    Check(!WorldTravel::SeesTeleport({MAP_KALIMDOR, 1000.0f, 1000.0f, 50.0f}, from, to, 0.0f), "radius 0 sees nothing");
    Check(WorldTravel::SeesTeleport({MAP_KALIMDOR, 1000.0f, 1000.0f, 250.0f}, from, to, RADIUS),
          "height counts: 200 yd above");
    Check(!WorldTravel::SeesTeleport({MAP_KALIMDOR, 1000.0f, 1000.0f, 400.0f}, from, to, RADIUS),
          "height counts: 350 yd above");

    // Cross-map teleport: a viewer on the destination map near the landing spot sees it
    SightPoint const otherMapTo{MAP_EASTERN, -8900.0f, 500.0f, 95.0f};
    Check(WorldTravel::SeesTeleport({MAP_EASTERN, -8850.0f, 500.0f, 95.0f}, from, otherMapTo, RADIUS),
          "viewer on the destination's map");
    Check(!WorldTravel::SeesTeleport({MAP_KALIMDOR, -8850.0f, 500.0f, 95.0f}, from, otherMapTo, RADIUS),
          "viewer on the bot's map at the destination's coordinates");

    Check(WorldTravel::IsViewer(false, false), "player is a viewer");
    Check(!WorldTravel::IsViewer(true, false), "invisible GM is not a viewer");
    Check(WorldTravel::IsViewer(true, true), "visible GM is a viewer");
}

void CheckBusy()
{
    using WorldTravel::BusyInput;
    BusyInput base;
    base.Honest = true;
    Check(!WorldTravel::IsBusy(base), "persistent, nothing in progress: free");

    auto const busyWith = [&base](bool BusyInput::* field)
    {
        BusyInput in = base;
        in.*field = true;
        return WorldTravel::IsBusy(in);
    };
    Check(busyWith(&BusyInput::RealMaster), "persistent with a real master is busy");
    Check(busyWith(&BusyInput::HasGoal), "persistent with a goal is busy");
    Check(busyWith(&BusyInput::InCombat), "persistent in combat is busy");
    Check(busyWith(&BusyInput::Dead), "persistent dead is busy");
    Check(busyWith(&BusyInput::Grouped), "persistent in a group is busy");
    Check(busyWith(&BusyInput::InInstance), "persistent in an instance is busy");
    Check(busyWith(&BusyInput::MidActivity), "persistent on a flight, route or errands is busy");

    BusyInput legacy;
    legacy.RealMaster = true;
    legacy.HasGoal = true;
    legacy.InCombat = true;
    legacy.MidActivity = true;
    Check(!WorldTravel::IsBusy(legacy), "other setups: never busy");
}

void CheckStuck()
{
    auto classify = [](StuckInput const& input) { return WorldTravel::ClassifyStuck(input); };

    StuckInput path;
    path.PathComputed = true;
    Check(classify(path) == StuckCause::NoProgress, "path exists: no progress");

    StuckInput noPath = path;
    noPath.NoPath = true;
    Check(classify(noPath) == StuckCause::NoPath, "no path");

    StuckInput offMesh = path;
    offMesh.DestinationOffMesh = true;
    Check(classify(offMesh) == StuckCause::UnreachablePoi, "destination off the mesh: unreachable POI");
    offMesh.NoPath = true;
    Check(classify(offMesh) == StuckCause::UnreachablePoi, "off the mesh before no path");

    StuckInput door = noPath;
    door.NearDoorOrElevator = true;
    Check(classify(door) == StuckCause::DoorOrElevator, "door before path");

    StuckInput fell = door;
    fell.FallingOrSwimming = true;
    Check(classify(fell) == StuckCause::FellOrSwimming, "falling or water before door");

    StuckInput transport = fell;
    transport.OnTransport = true;
    Check(classify(transport) == StuckCause::OnTransport, "transport before falling");

    StuckInput otherMap = transport;
    otherMap.OtherMap = true;
    Check(classify(otherMap) == StuckCause::Other, "destination on another map: other");

    Check(classify(StuckInput{}) == StuckCause::Other, "no path asked: other");

    // The bot's own spot off the mesh (WT10e-2): before doors and the path result, after transport and water
    StuckInput botOff = door;
    botOff.StartOffMesh = true;
    Check(classify(botOff) == StuckCause::OffMesh, "bot off the mesh before door and path");
    StuckInput offNoPathAsked;
    offNoPathAsked.StartOffMesh = true;
    Check(classify(offNoPathAsked) == StuckCause::OffMesh, "bot off the mesh needs no path");
    StuckInput offInWater = botOff;
    offInWater.FallingOrSwimming = true;
    Check(classify(offInWater) == StuckCause::FellOrSwimming, "falling or water before off the mesh");
    StuckInput offOtherMap = botOff;
    offOtherMap.OtherMap = true;
    Check(classify(offOtherMap) == StuckCause::Other, "another map before off the mesh");
    Check(std::string(WorldTravel::StuckCauseWord(StuckCause::OffMesh)) == "off_mesh", "word off_mesh");

    Check(std::string(WorldTravel::StuckCauseWord(StuckCause::NoPath)) == "no_path", "word no_path");
    Check(std::string(WorldTravel::StuckCauseWord(StuckCause::NoProgress)) == "no_progress", "word no_progress");
    Check(std::string(WorldTravel::StuckCauseWord(StuckCause::FellOrSwimming)) == "fell_or_swimming",
          "word fell_or_swimming");
    Check(std::string(WorldTravel::StuckCauseWord(StuckCause::OnTransport)) == "on_transport", "word on_transport");
    Check(std::string(WorldTravel::StuckCauseWord(StuckCause::DoorOrElevator)) == "door_or_elevator",
          "word door_or_elevator");
    Check(std::string(WorldTravel::StuckCauseWord(StuckCause::UnreachablePoi)) == "unreachable_poi",
          "word unreachable_poi");
    Check(std::string(WorldTravel::StuckCauseWord(StuckCause::Other)) == "other", "word other");
}

void CheckOffMeshRecovery()
{
    using WorldTravel::OffMeshNext;
    using WorldTravel::OffMeshRecovery;
    Check(OffMeshNext(true, false, true, true) == OffMeshRecovery::Jump, "off mesh: a jump comes first, seen or not");
    Check(OffMeshNext(false, true, true, true) == OffMeshRecovery::Hearth, "off mesh: then a cast hearthstone");
    Check(OffMeshNext(false, false, true, false) == OffMeshRecovery::Snap,
          "off mesh: no jump, no hearth, a poly near, unseen: snap");
    Check(OffMeshNext(false, false, true, true) == OffMeshRecovery::Seen, "off mesh: a real player sees it: no snap");
    Check(OffMeshNext(false, false, false, false) == OffMeshRecovery::NoPoly,
          "off mesh: no poly within 30 yd: nothing");
    using WorldTravel::JumpTriedFrom;
    WorldTravel::RescueJump const last{{0, 100.0f, 100.0f, 20.0f}, 7};
    Check(JumpTriedFrom(last, {0, 101.0f, 100.0f, 20.0f}),
          "off mesh: a jump that left the bot there is not asked again");
    Check(!JumpTriedFrom(last, {0, 100.0f, 104.0f, 16.0f}) && !JumpTriedFrom(last, {1, 100.0f, 100.0f, 20.0f}) &&
              !JumpTriedFrom({}, {0, 0.0f, 0.0f, 0.0f}),
          "off mesh: a jump is asked at every other place");
    Check(std::string(WorldTravel::OffMeshRecoveryWord(OffMeshRecovery::Jump)) == "jump" &&
              std::string(WorldTravel::OffMeshRecoveryWord(OffMeshRecovery::Hearth)) == "hearth" &&
              std::string(WorldTravel::OffMeshRecoveryWord(OffMeshRecovery::Snap)) == "snap" &&
              std::string(WorldTravel::OffMeshRecoveryWord(OffMeshRecovery::Seen)) == "seen" &&
              std::string(WorldTravel::OffMeshRecoveryWord(OffMeshRecovery::NoPoly)) == "no_poly",
          "off mesh: recovery words");
    Check(WorldTravel::OFF_MESH_SNAP_YARDS == 30.0f && WorldTravel::OFF_MESH_CHECK_ATTEMPT < 5,
          "off mesh: 30 yd snap, checked before the stuck give-up");
}

// Where the short move ends (pathing-2 PB13b): each floor's yards from the bot and whether it joins the graph
void CheckJoinedFloor()
{
    using WorldTravel::FloorPlace;
    using WorldTravel::JoinedFloor;
    auto const pick = [](std::vector<float> const& yards, std::vector<bool> const& joined, int* asked = nullptr)
    {
        std::vector<FloorPlace> floors;
        for (std::size_t i = 0; i < yards.size(); ++i)
            floors.push_back({static_cast<float>(i), 0.0f, 0.0f, yards[i]});
        std::optional<std::size_t> const at = JoinedFloor(floors,
                                                          [&](FloorPlace const& floor)
                                                          {
                                                              if (asked)
                                                                  ++*asked;
                                                              return joined[static_cast<std::size_t>(floor.x)];
                                                          });
        return at ? static_cast<int>(*at) : -1;
    };
    Check(pick({0.2f, 4.7f}, {false, true}) == 1, "joined floor: an unjoined piece under the bot, a joined one 4.7 yd");
    Check(pick({0.2f, 1.5f, 13.1f}, {false, false, true}) == 2, "joined floor: past every nearer unjoined piece");
    Check(pick({0.2f, 1.5f}, {false, true}) == 1, "joined floor: a joined piece beside the bot's own is a move");
    Check(pick({6.0f, 9.0f}, {true, true}) == 0, "joined floor: no polygon under the bot: the nearest joined one");
    Check(pick({0.2f, 5.0f}, {true, true}) == -1, "joined floor: a bot on joined floor is not moved");
    Check(pick({0.2f, 5.0f}, {false, false}) == -1 && pick({}, {}) == -1, "joined floor: none joined, no move");
    int asked = 0;
    std::vector<float> const many(100, 5.0f);
    Check(pick(many, std::vector<bool>(100, false), &asked) == -1 &&
              asked == static_cast<int>(WorldTravel::OFF_MESH_FLOORS),
          "joined floor: a bounded number of pieces is asked");
}

// The spot of a recovery that left the bot in place goes to the record of failed attempts (its rules and the
// back-off's numbers: failed-attempts-selftest)
void CheckOffMeshStays()
{
    using WorldTravel::OffMeshRecovery;
    using WorldTravel::OffMeshStays;
    Check(OffMeshStays(OffMeshRecovery::Seen) && OffMeshStays(OffMeshRecovery::NoPoly) &&
              OffMeshStays(OffMeshRecovery::Hearth) && !OffMeshStays(OffMeshRecovery::Snap) &&
              !OffMeshStays(OffMeshRecovery::Jump),
          "off mesh: every recovery that did not move the bot (a started hearth too) notes its spot, a snap or jump "
          "none");
    Check(!WorldTravel::EndWritesStuckRow("off_mesh") && WorldTravel::EndWritesStuckRow("no_path") &&
              WorldTravel::EndWritesStuckRow("stalled"),
          "off mesh: the give-up is the one writer of its Stuck row");
}

void CheckHearthRefusal()
{
    using WorldTravel::HearthRefusalWord;
    using WorldTravel::HearthState;
    auto word = [](HearthState const& state) { return std::string(HearthRefusalWord(state)); };
    HearthState fine;
    Check(word(fine) == "cast_failed", "hearth refused: nothing visible left is the core's cast check");
    HearthState mounted;
    mounted.mounted = true;
    Check(word(mounted) == "mounted", "hearth refused: mounted");
    HearthState flying = mounted;
    flying.flying = true;
    Check(word(flying) == "flying", "hearth refused: flying before mounted (no dismount in the air)");
    HearthState form;
    form.flightForm = true;
    Check(word(form) == "flight_form", "hearth refused: flight form");
    HearthState moving;
    moving.moving = true;
    Check(word(moving) == "moving", "hearth refused: moving");
    HearthState cooling;
    cooling.cooldown = true;
    Check(word(cooling) == "cooldown", "hearth refused: cooldown");
    HearthState combat = mounted;
    combat.inCombat = true;
    Check(word(combat) == "combat", "hearth refused: combat before mounted");
    HearthState bg;
    bg.battleground = true;
    Check(word(bg) == "battleground", "hearth refused: battleground");
    HearthState noStone = combat;
    noStone.stone = false;
    Check(word(noStone) == "no_stone", "hearth refused: no stone before combat");
    HearthState dead = noStone;
    dead.alive = false;
    Check(word(dead) == "dead", "hearth refused: dead first");
}

void CheckInnFilter()
{
    using WorldTravel::InnSpawnUsable;
    using WorldTravel::PhaseRowHidesSpawn;
    // Initiate Brenners (30308, phase 1) in The Shadow Vault (area 4477): Phase Shift I (30181, phase 2) is cast on
    // everyone until quest 12896/12897 is rewarded (quest_start 0, no aura condition, autocast)
    bool const brennersPhased = PhaseRowHidesSpawn(true, 0, 0, 2, 1);
    Check(brennersPhased && !InnSpawnUsable(1, false, brennersPhased), "inn filter: Initiate Brenners is phased out");
    // Lodge-Matron Embla (30005): faction template 2109's enemy mask holds every player
    Check(!InnSpawnUsable(1, true, false), "inn filter: Lodge-Matron Embla is hostile");
    // Marissa Everwatch (28791), The Argent Stand: phase 1, no phase row
    Check(InnSpawnUsable(1, false, false), "inn filter: Marissa Everwatch is kept");
    Check(!PhaseRowHidesSpawn(true, 13266, 0, 2, 1),
          "inn filter: a phase during a quest hides no spawn for a fresh bot");
    Check(!PhaseRowHidesSpawn(true, 0, 12345, 2, 1), "inn filter: a phase that needs an aura hides nothing");
    Check(!PhaseRowHidesSpawn(false, 0, 0, 2, 1), "inn filter: a row that is only allowed, not cast, hides nothing");
    Check(!PhaseRowHidesSpawn(true, 0, 0, 3, 1), "inn filter: a phase that holds phase 1 hides nothing");
    Check(PhaseRowHidesSpawn(true, 0, -500, 2, 1), "inn filter: a phase cast without some aura still hides");
    Check(!InnSpawnUsable(2, false, false), "inn filter: a spawn outside the normal phase is left out");
    Check(InnSpawnUsable(3, false, false), "inn filter: a spawn in phases 1 and 2 is kept");
}

// The expiry's doubling (the record of failed attempts reads it: failed-attempts-selftest)
void CheckAvoidRepeat()
{
    constexpr uint32_t AVOID_MS = 600000;
    Check(WorldTravel::StuckAvoidMs(AVOID_MS, 1) == 2 * AVOID_MS, "one repeat doubles the time");
    Check(WorldTravel::StuckAvoidMs(AVOID_MS, 9) == 8 * AVOID_MS, "time capped at three doublings");
    Check(WorldTravel::StuckAvoidMs(UINT32_MAX / 2, 3) == UINT32_MAX, "time saturates instead of wrapping");
}

void CheckGhost()
{
    uint32_t const search = WorldTravel::GHOST_HEALER_RETRY_MS;
    Check(WorldTravel::RetryDue(false, 0, search), "the first healer search is due at once");
    Check(!WorldTravel::RetryDue(true, search - 1, search), "the next one waits for the interval");
    Check(WorldTravel::RetryDue(true, search, search), "and is due after it");
}

void CheckGhostWay()
{
    using WorldTravel::GhostReason;
    using WorldTravel::GhostWay;
    using WorldTravel::GhostWayResult;

    GhostWayResult const walk{GhostWay::HealerWalk, GhostReason::NoPath};
    uint32_t const repeat = WorldTravel::GHOST_ROW_REPEAT_MS;
    Check(WorldTravel::GhostRowDue({}, 0, walk), "the first step is a row");
    Check(!WorldTravel::GhostRowDue(walk, 1000, walk), "the same inputs again: no second row");
    Check(!WorldTravel::GhostRowDue(walk, repeat - 1, walk), "none before the repeat time");
    Check(WorldTravel::GhostRowDue(walk, repeat, walk), "one at the repeat time");
    Check(WorldTravel::GhostRowDue(walk, 1000, {GhostWay::HealerWait, GhostReason::NoHealer}), "a new step: a row");
    Check(WorldTravel::GhostRowDue(walk, 1000, {GhostWay::HealerWalk, GhostReason::RunsExhausted}),
          "a new reason: a row");
    Check(!WorldTravel::GhostRowDue({}, 0, {}), "no step, no row");
    Check(std::string(WorldTravel::GhostWayWord(GhostWay::HealerWait)) == "healer_wait" &&
              std::string(WorldTravel::GhostWayWord(GhostWay::CorpseWalk)) == "corpse_walk" &&
              std::string(WorldTravel::GhostReasonWord(GhostReason::RunsExhausted)) == "corpse_runs_exhausted" &&
              std::string(WorldTravel::GhostReasonWord(GhostReason::WaitEnded)) == "wait_ended",
          "the step and reason words");
}
}  // namespace

namespace
{
void CheckHearthAndInns()
{
    Check(!WorldTravel::TeleportRebinds(true, true), "an honest bot's hearth teleport keeps its bind");
    Check(WorldTravel::TeleportRebinds(false, true), "an arena or old-setup bot still rebinds");
    Check(!WorldTravel::TeleportRebinds(true, false) && !WorldTravel::TeleportRebinds(false, false),
          "no hearth request, no rebind");

    Check(!WorldTravel::BindIsFar(true, 1000.0f), "a bind 1000 yd away is not far");
    Check(WorldTravel::BindIsFar(true, 1000.5f), "a bind past 1000 yd is far");
    Check(WorldTravel::BindIsFar(false, 0.0f), "a bind on another map is far");

    using WorldTravel::InnCandidate;
    float const reach = WorldTravel::INN_MAX_WALK_SECONDS * 7.0f;
    Check(WorldTravel::PickInn({}, reach) == -1, "no inns on the map, no errand");
    Check(WorldTravel::PickInn({{100.0f, false}, {200.0f, false}}, reach) == -1, "no fitting inn, no errand");
    Check(WorldTravel::PickInn({{100.0f, false}, {900.0f, true}, {400.0f, true}}, reach) == 2,
          "the nearest fitting inn, not the nearest inn");
    Check(WorldTravel::PickInn({{reach + 1.0f, true}}, reach) == -1,
          "a fitting inn past 10 walking minutes is no errand");
    Check(WorldTravel::PickInn({{reach, true}}, reach) == 0, "and one at exactly 10 minutes is");
    Check(WorldTravel::PickInn({{50.0f, true}, {50.0f, true}}, reach) == 0, "ties go to the first");
}
}  // namespace

void CheckInnBind()
{
    using WorldTravel::InnNext;
    using WorldTravel::InnStep;
    Check(InnNext(30.0f, false, 0, false) == InnStep::Walk, "inn: far away walks on");
    Check(InnNext(8.0f, false, 0, false) == InnStep::Walk, "inn: 8 yd is still too far to talk to the innkeeper");
    Check(InnNext(3.0f, false, 0, false) == InnStep::Bind, "inn: close enough binds");
    Check(InnNext(3.0f, false, 2, false) == InnStep::Bind, "inn: the third try is still allowed");
    Check(InnNext(3.0f, false, 3, false) == InnStep::Fail, "inn: three failed binds end the errand");
    Check(InnNext(8.0f, true, 0, false) == InnStep::Bind, "inn: stuck but in reach tries the bind");
    Check(InnNext(30.0f, true, 0, false) == InnStep::Fail, "inn: stuck out of reach ends the errand");
    // WT63e-b: after a bind out of the innkeeper's sight (cast result 47 at the spot in front of him: Tarren Mill,
    // Frosthold) the bot walks up to the innkeeper; the yards are then his, within the same three tries
    Check(InnNext(4.0f, false, 1, true) == InnStep::Walk && InnNext(4.0f, false, 1, false) == InnStep::Bind,
          "inn: after a bind out of sight the walk goes on up to the innkeeper (mutant: the retry where it stands)");
    Check(InnNext(WorldTravel::INN_KEEPER_YARDS, false, 1, true) == InnStep::Bind &&
              WorldTravel::INN_KEEPER_YARDS < WorldTravel::INN_BIND_YARDS,
          "inn: beside the innkeeper the bind is tried again");
    Check(InnNext(1.0f, false, 3, true) == InnStep::Fail && InnNext(8.0f, true, 1, true) == InnStep::Bind &&
              InnNext(30.0f, true, 1, true) == InnStep::Fail,
          "inn: the walk to the innkeeper keeps the three tries and the stuck ends");
    Check(std::string(WorldTravel::InnAvoidWord("innkeeper out of sight")) == "not_in_sight" &&
              std::string(WorldTravel::InnAvoidWord("no innkeeper in reach")) == "no_innkeeper" &&
              std::string(WorldTravel::InnAvoidWord("innkeeper not interactable")) == "not_interactable" &&
              std::string(WorldTravel::InnAvoidWord("the bind did not take")) == "not_bound",
          "inn: the avoid row's word says why the bot could not bind");
    // WT63d-b: a bind is judged by where the bind point lies after the cast, and an unbound end is no arrival
    Check(WorldTravel::BindTook(true, 0.5f) && WorldTravel::BindTook(true, WorldTravel::INN_REACH_YARDS) &&
              !WorldTravel::BindTook(true, 1400.0f) && !WorldTravel::BindTook(false, 0.0f),
          "inn: a bind took only when the bind point lies at the bot on its map");
    WorldTravel::InnEnd const bound = WorldTravel::InnEndOf(true, InnStep::Bind);
    WorldTravel::InnEnd const notBound = WorldTravel::InnEndOf(false, InnStep::Bind);
    WorldTravel::InnEnd const outOfReach = WorldTravel::InnEndOf(false, InnStep::Fail);
    Check(bound.outcome == StatusEnd::Outcome::Arrived && !bound.avoid, "inn: a bind that took arrives");
    Check(notBound.outcome == StatusEnd::Outcome::Abandoned && notBound.avoid,
          "inn: a bind tried at the inn that did not take gives the trip up and avoids the spot (mutant: arrived)");
    Check(outOfReach.outcome == StatusEnd::Outcome::Stuck && !outOfReach.avoid,
          "inn: stuck out of reach ends stuck and blames no spot");
}

int main()
{
    CheckInnBind();
    CheckHearthAndInns();
    CheckSight();
    CheckBusy();
    CheckStuck();
    CheckOffMeshRecovery();
    CheckJoinedFloor();
    CheckOffMeshStays();
    CheckHearthRefusal();
    CheckInnFilter();
    CheckAvoidRepeat();
    CheckGhost();
    CheckGhostWay();

    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
