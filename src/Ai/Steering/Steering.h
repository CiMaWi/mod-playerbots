/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_STEERING_H
#define PLAYERBOTS_STEERING_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "BlockedWayTypes.h"
#include "FightCoverRules.h"
#include "MoveSplineInitArgs.h"
#include "ObjectGuid.h"
#include "PathStretches.h"
#include "Position.h"
#include "SteeringRanks.h"
#include "SteeringRules.h"
#include "WayRoundTypes.h"

class Action;
class ChatHandler;
class Multiplier;
class Player;
class Spell;
class PlayerbotAI;
class SpellInfo;
class Unit;
class WorldObject;
struct Position;

namespace NamedPlaceRules
{
enum class Holding : std::uint8_t;
}
namespace TravelLegs
{
struct LandingCircle;
}

// The steering layer's game side (awareness-2 AS5b; INTERFACE.md §3, §5, §7, §10, §13). Sources add ranked entries
// with a lapse on the bot's map thread; while any source has entries, the layer steps on its own clock from the early
// block of PlayerbotAI::UpdateAI (BotWork::Steer): its own near picture, the rule (SteeringRules::Decide), then a bare
// straight order when the decision changes or the order under way is nearly used up. It never takes the update.
// Death, a teleport and a change of map empty the list. A bot that never steers has no store. The watch (AS16, §19.6),
// the layer's third state: a raw order that moves the bot outside a fight arms it (and makes the store); while armed
// and no source has entries, it reads the near picture every WATCH_MS and keeps which creatures have the bot's
// attention. It issues no order and refuses none. AZ20b: a bot that only stands is watched too, every STAND_WATCH_MS
// (WatchStand). The store itself is in SteeringStore.h.
namespace Steering
{
struct FlightWay;

constexpr float NEAR_YARDS = 50.0f;  // the near picture's radius (§3)

// Replaces the source's entries; each ends lapseMs from now (capped at LAPSE_CAP_MS); the next step comes at the next
// update. On the bot's map thread
void Set(PlayerbotAI* botAI, Source source, SteeringRules::Entry const* entries, std::size_t count,
         std::uint32_t lapseMs);
// Removes the source's entries. The world log's `Steer` rows (AS5c): `begin <sources>` at the first step, `state
// <word>` on a change of the step's state, `end cleared|lapsed|died|moved` when it hands the bot back (amount: the ms
// since begin; id: the quick back and forth since begin), and `wobble ...` (SteeringRules::WobbleText) when the moves
// go A, B, A
void Clear(PlayerbotAI* botAI, Source source);
// The report of the last step; nullptr for a bot that never steered
SteeringRules::Report const* Read(PlayerbotAI const* botAI);
// Whether any source has entries
bool Active(PlayerbotAI const* botAI);
// Whether the bot's body is under the surface of water
bool UnderSurface(Player const* bot);
// Whether the bot's yards to a unit at that height are those in space (WM12b): it is in a box, and either it or the
// unit is under the surface, so the water rule moves it there. On land a reach is flat and the height shortens it
bool MeasuresInSpace(Player const* bot, float unitZ);
// Whether the bot is in water for the engine (water-movement WM13): it touches it. A creature that cannot enter water
// cannot attack it from here on, well before it swims
bool TouchesWater(Player const* bot);
// Whether a bot at that place of the mesh may swim: the water's surface there, over water at least as deep as a bot
// that swims goes on swimming in (Acore::SwimState), a little less than where it begins to
bool SwimsAt(Player const* bot, float x, float y, float z);
// Whether the flight (Source::Flight) keeps out of water that is deep enough to swim in, as out of a wall. It holds
// until the flight says otherwise or the layer hands the bot back
void KeepDry(PlayerbotAI* botAI, bool dry);
// Whether the bot is under the surface where no water box is known: the layer and the fight layer order nothing there.
// In a box the water rule steers it (SteeringRules::WaterDecides)
bool UnderUncharted(Player const* bot);
// The way to air of a bot in a water box (water-movement WM11b): straight up where that line is open water, else the
// boxes' stored way. It searches nothing. None off the boxes and where their water leads to no air
struct AirYards
{
    float yards = 0.0f;
    bool straight = false;
};
std::optional<AirYards> YardsToAir(Player* bot);
// The breath's wish onto the layer, Source::Breath: near air until it is dropped or not renewed for LAPSE_CAP_MS. False
// where the boxes know no way to air: the layer holds no such wish then, and the breath moves the bot itself
bool WishAir(PlayerbotAI* botAI);
void DropAir(PlayerbotAI* botAI);
// Whether one of the two flights holds the bot
bool HeldByFlight(PlayerbotAI const* botAI);
// The words of the sources with entries, each once; empty when not Active (`watch why`)
std::string Sources(PlayerbotAI const* botAI);
// The last step's state word (the `Steer` rows' `state <word>`) while a source has entries; nullptr otherwise (the
// scene's frames, awareness-3 AT3a)
char const* LayerState(PlayerbotAI const* botAI);
// The layer's last step while any source had entries: its state word, when it came (getMSTime; 0 and nullptr for a
// bot that never steered), the walk's hold then and when the walk's last detour began (0: none). Read-only, O(1)
struct LastStep
{
    char const* state = nullptr;
    std::uint32_t atMs = 0;
    SteeringRules::WalkHold hold = SteeringRules::WalkHold::None;
    std::uint32_t walkBeginMs = 0;
};
LastStep LastStepOf(PlayerbotAI const* botAI);
// The creatures with the bot's attention at the watch's last step (AS16, AS.31; SteeringRules::HasAttention); nullptr
// while the watch is not armed or a source has entries. A creature newly in it woke the AI (BotEvents::Steer)
SteeringRules::AttentionList const* Attention(PlayerbotAI const* botAI);
// Whether the layer steers for the walk source (AS18b, §19.7): the walks' guards pause meanwhile (a trip's walk clock
// and its order, GoTo's local clock, the quest executor's and the gather walk's stall tests). O(list)
bool Walks(PlayerbotAI const* botAI);
// AV6b (awareness-supervised INTERFACE.md §4): the creature the walk source runs past now, 0: none; `ahead` gets the
// rest of the bot's route, its place first. O(the route)
std::uint64_t RunsPast(PlayerbotAI* botAI, std::vector<WayRoundRules::Spot>& ahead);
// AV7c (awareness-supervised INTERFACE.md §5): begins the pull of a creature whose plan holds now, under the walk
// source: to where it notices the bot, and back to where it is fought. True also while the pull of it runs. The bot's
// map thread
bool BeginPull(PlayerbotAI* botAI, std::uint64_t target);
// AV5c (awareness-supervised INTERFACE.md §6): the notice circles of the creatures around the bot now that it does not
// take, for where a flight lands: the walk's own (ReadCircles, MarkCircles) without the players and the notes of a
// blocked way. One picture made anew and its judgements. The bot's map thread
std::vector<TravelLegs::LandingCircle> LandingCircles(PlayerbotAI* botAI);
// Whether a pull runs: whoever would walk or attack leaves the bot to it. O(1)
bool Pulls(PlayerbotAI const* botAI);
// Whether the fight's way to this unit's reach is closed: the last step stood outside that reach, without progress for
// SteeringRules::NO_PROGRESS_MS. False when the fight's reach is another unit's (a healer's patient). O(entries)
bool WayClosed(PlayerbotAI const* botAI, std::uint64_t unit);
// The creature the walk attacks (AS18c, §19.7): named only while the walk's attack call runs, which the quest
// executor's attack action reads before its status's held target; 0 otherwise
std::uint64_t AttackOnWay(PlayerbotAI const* botAI);
// The bot's last order belongs to a walk whose owner asks WalkBlocked: a walk with a record (WalkWatch::Ordered), the
// loot walk, a dungeon run's driver (DcWayPull::Heard). Called right after the order. `goal`: the raw guid of the
// creature it goes to, whose attack orders are the walk's too. A walk that is not noted here is let go at once where no
// way leads round (SteeringRules::LetsGo). Returns the order's launch, 0 without one. On the bot's map thread
std::uint32_t HearsBlocked(PlayerbotAI* botAI, std::uint64_t goal = 0);
// Whether the layer took over the order of this launch, or one to this goal, and found no way round (AS18c, danger
// `way_blocked`) within SteeringRules::BLOCKED_HOLD_MS: true once, and the hold that kept the bot ends. `shut` gets the
// creatures and where they stood. Another walk's give-up is left for that walk
bool WalkBlocked(PlayerbotAI* botAI, std::uint32_t launch, std::uint64_t goal = 0,
                 std::vector<BlockedWay::Spot>* shut = nullptr);
// Whether the layer holds the bot at such a give-up of the walk that attacks this unit; takes nothing. The combat
// engine lets the unit go then, for its walk's owner runs outside a fight only. O(1)
bool AttackBlocked(PlayerbotAI const* botAI, std::uint64_t unit);
// The AI's turn around the give-up the layer holds the bot at: its number before the turn (0: none), given back after
// it. A give-up the turn did not take has no reader left, and the layer's next step lets the bot go
// (SteeringRules::EndTurn). O(1)
std::uint32_t AwaitedGiveUp(PlayerbotAI const* botAI);
void EndTurn(PlayerbotAI* botAI, std::uint32_t asked);
// Awareness-7 AZ13: the creature the walk's last `walk` row names, after a give-up the one that shut it, one the bot
// does not see now too (WalkBlocked's `shut` leaves those out); 0: none, or the ground. O(1)
std::uint64_t WalkCreature(PlayerbotAI const* botAI);
// Planner PQ9: how the layer holds up the walk that ends at `end`: it waits for the way now, or attacked a creature for
// it since `sinceMs` (getMSTime); `searching`: the wait is for a way search cut short, no answer yet. O(list)
struct WayHeld
{
    bool waits = false;
    bool searching = false;
    bool fought = false;
};
WayHeld WayHeldOf(PlayerbotAI const* botAI, Position const& end, std::uint32_t sinceMs);
// The caller of the walk that ends at `end`, or that said it walks there (WalkGoesTo), gives it up: the layer stops the
// bot and lets it go. Another walk goes on
void LeaveWalk(PlayerbotAI* botAI, Position const& end);
// Awareness AT2a: the walk's attack found its creature refused (`decision walk refused <word>`, once per creature, word
// and minute); `why` is a literal. AT62: a creature out of sight (`los`, `sight`) stays chosen instead (`walk chosen
// no_sight`)
void NoteRefusedAttack(PlayerbotAI* botAI, Unit const* target, char const* why);
// AT61b: a walk ordered a carried piece of its way (the travel walk, GoTo's approach): the order's point and the walk's
// own end, which the walk's route goes on to (SteeringRules::OrderEndOf). After the order was given, on the bot's map
// thread. AV4e: `place` is where the caller walks to, which WalkGoesTo compares with
void NoteWalkEnd(PlayerbotAI* botAI, float orderX, float orderY, float endX, float endY, float endZ,
                 Position const& place);
// AV4e (awareness-supervised INTERFACE.md §1, *Whose end it is*): the trip and GoTo say at each tick where they walk.
// While the walk source holds a walk one of them noted, another place gives the bot back at once (`walk back
// other_end`), with the walk's state and a give-up nobody took. On the bot's map thread
void WalkGoesTo(PlayerbotAI* botAI, Position const& place);
// AU1: whoever orders a walk may name the creature it walks to fight. The walk neither goes round, waits for nor holds
// off that creature (it is one of TargetsOf's slots), and never opens that fight itself: the caller pulls. The stamp
// lapses SteeringRules::WALK_GOAL_MS after the last note, at a fight's begin and at the creature's death, so a
// caller renews it each tick it walks and never clears it. On the bot's map thread
void NoteWalkGoal(PlayerbotAI* botAI, ObjectGuid goal);
// WP67a: whether the walk leaves a waypoint out because of a player it keeps away from: the place lies in that player's
// reach, or behind the bot on the way it went round of. Its trip goes on to the next one. O(units of the near picture)
bool GoneRound(PlayerbotAI* botAI, float x, float y);
// PI1: a creature beside the goal, by the same rules but without a stamp: one that blocked the walk, whose fight the
// caller takes or which it passes by its own choice. It stays named until it is dead or gone (up to
// SteeringRules::WALK_BESIDE_MAX at once, the oldest goes)
void NoteWalkBeside(PlayerbotAI* botAI, ObjectGuid unit);
// For a caller whose goal has changed while the creatures it named still live
void ForgetWalkBeside(PlayerbotAI* botAI);

// The refusal (§7): every low-level movement order of the bot's AI asks this first and is not given when it says true.
// True while the layer is active; counted. A refused move returns as a move that failed, a refused stop or turn is
// skipped. Movement the engine forces (knockback, charge, fear, root, a fall) and teleports never ask. Without entries
// it arms the watch (AS16) on a move outside a fight, alive and afoot, and says false; armed, its cost is one flag test
// `name`: the action that walks (Raw::Order's is in the stance's `end order` row)
bool Refuses(PlayerbotAI* botAI, Raw raw = Raw::Move, std::string_view name = {});
// The same for a move that may still come to nothing (one already under way, a wait for the last one) and that the door
// records when it is given (BotMotion::NoteLaunch): only then has it the bot for the fight's step (FP3)
bool RefusesOrder(PlayerbotAI* botAI, Raw raw, std::string_view name = {});
// The same where only the player is at hand; a player no bot AI drives is never refused
bool Refuses(Player* bot, Raw raw = Raw::Move);
// Positioning §1.8: a person, an objective or a task wants something else of the bot: its stance against enemy players
// ends at the next step. Refuses notes each Raw::Order it lets through; an order that does not walk (attack, cast) is
// noted by its action. Without a stance's store nothing is noted
void NoteOrder(PlayerbotAI* botAI, std::string_view name);
// Positioning VP17: the bot is behind cover from a cast, so nothing walks it back into sight, or (VP19) it let go of a
// target that circles: the reach actions and ArenaTactics do not run. One bit, of the layer's last step
bool StandHolds(PlayerbotAI* botAI);
// Positioning VP19: the bot let go of this target, which led it round something out of its healer's sight: the target
// choice counts it as one it cannot act on, unless it is in reach
bool CannotReach(PlayerbotAI* botAI, ObjectGuid target);
// Positioning §1.11 (VP16b): whoever gives the bot a place as its task (a flag, a base) hands it in, and the bot stands
// within `radius` of it with the place in sight, of such stands one that sees `watch` (the approach) before one that
// does not, and beside an enemy it perceives one with cover close by. With or without a fight: a fight's own walks go
// first, afterwards it goes back. Who goes, how many and how long stay the owner's.
// - On the bot's own map thread only (its AI's step, its actions, triggers and values): no lock, nothing is posted.
//   Code on another thread hands in nothing.
// - The first owner wins: HoldPlace answers false while another's place is in force, and for a bot that is dead or not
//   in the world. The same place again changes nothing, so an owner may call it at each of its steps. One within
//   NamedPlaceRules::SLIDE_YARDS of the old is the old one moved; one farther off begins anew: the bot stops and
//   searches again, so an owner hands in no point that jumps from step to step.
// - LeavePlace ends it at once: the bot stops and is the AI's again. Without it the place ends with the bot's death,
//   another map or instance, and the bot's logout: hand it in again after a death.
// - The owner walks the bot while PlaceHeld says Away, to the place itself. Such walks (Raw::Order) go through
//   and pause the place, so it orders none at Coming or There. Coming turns to Away after NamedPlaceRules::COMING_MS
//   outside a fight, and stays so until the bot is There or fights
enum class NamedBy : std::uint8_t
{
    Task,   // the bot's task: a battleground's flag or base
    Guard,  // somebody to guard (VP23)
    Count
};
struct NamedPlace
{
    Position spot;        // on the ground
    float radius = 0.0f;  // never farther from it than this; at least NamedPlaceRules::LEAST_YARDS
    bool hasWatch = false;
    Position watch;  // a point on the way in, on the ground
};
bool HoldPlace(PlayerbotAI* botAI, NamedBy owner, NamedPlace const& place);
void LeavePlace(PlayerbotAI* botAI, NamedBy owner);
// Whether the bot is at this owner's place (NamedPlaceRules::Holding): None, Away (the owner walks it nearer), Coming,
// There. A few comparisons, no ray: for each AI step
NamedPlaceRules::Holding PlaceHeld(PlayerbotAI* botAI, NamedBy owner);
// ... and the cast gate refuses a cast that a move breaks: while the bot walks out of sight, and one that would run
// past the moment a hide is planned for. FightMoveRefused leaves no hold for either
bool StandWaits(PlayerbotAI* botAI, SpellInfo const* info);
// Positioning §1.11, for who wants to rest: the nearest place within HiddenWish::walk that no enemy player the bot
// perceives sees, the 5 nearest within 60 yd, outside where it still suspects a hidden one. An answer and no stance:
// the caller walks there itself. Ask again at each AI step with the same wish until it is not Pending (still
// searching), some 3 calls an enemy; for a walk of 24 yd 3 for the floor and some 6 an enemy. It ends with the answer:
// keep the place, the next call begins a new search. So does a bot that moves 4 yd meanwhile. On the bot's map thread
struct HiddenWish
{
    float walk = FightCoverRules::SEARCH_WALK_YARDS;  // the longest walk, at most FightCoverRules::HIDDEN_WALK_MOST
    bool healers = true;  // false: a place that only enemy healers see will do (ShownHealer; unknown ones count)
    // The units to hide from instead of the enemy players, creatures too; 0: none (awareness-8 BA3b). They shoot the
    // bot, so a higher one is searched as fast as a level one (FightCover::Begin's `slices`)
    std::array<std::uint64_t, 5> from{};
    bool operator==(HiddenWish const&) const = default;
};
enum class Asked : std::uint8_t
{
    Pending,
    None,
    Found
};
Asked HiddenPlace(PlayerbotAI* botAI, Position& place, HiddenWish const& wish = {});
// Whether a place HiddenPlace gave, or the one the bot stands on, still serves, by the same enemies and shut ground;
// the walk does not count. At most 5 rays every FightCoverRules::CHECK_MS, the answer kept between: ask at each AI step
FightCoverRules::Held HiddenHolds(PlayerbotAI* botAI, Position const& place, HiddenWish const& wish = {});
// awareness-8 BA3b: the layer walks the bot to the place HiddenPlace just found for this wish and keeps it there
// (Source::Hide); every raw order of the AI is refused meanwhile. False: no such place. It lapses HIDE_LAPSE_MS after
// the last StaysHidden, which tells whether the place still serves; LeaveHide ends it. On the bot's map thread
bool GoHide(PlayerbotAI* botAI, HiddenWish const& wish);
bool Hides(PlayerbotAI const* botAI);
bool StaysHidden(PlayerbotAI* botAI);
bool AtHide(PlayerbotAI* botAI);  // it stands at the place, a cell's width allowed
void LeaveHide(PlayerbotAI* botAI);
// A spell's movement carries the bot (AT.8): the engine's controlled slot is busy (a charge, an intercept, a leap, a
// jump, a knockback, a fear, a distract). The layer gives no order and no stop then, and no flight is taken
bool Carried(Player* bot);

// A recovery began (AS15, AS.56, INTERFACE.md §19.5; Awareness's store holds it): the watch arms with no move, and
// when a creature's default keep-out covers the bot now or within the horizon (SteeringRules::AnyRecoveryNear) the
// bot stands and the source Recover sets its stay. The layer renews the stay while a creature is near and the bot
// still recovers, and withdraws it otherwise. Call it before a source's Clear that would empty the list (EndFlight)
void Recover(PlayerbotAI* botAI);
// WP67a: a bot that rests to full asks this at each step of its rest, for an ordinary rest has no watch: when a player
// it keeps away from is near, the source Recover leads it off as it leads a recovery, and the rest goes on there. A
// creature is the stand's watch's (WatchStand). A bot held up too long rests where it is (SteeringRules::HoldsUp)
void GuardRest(PlayerbotAI* botAI);
// AZ20b: arms the watch of a bot that only stands or rests, outside a fight: when a creature it would leave as `strong`
// comes within reach (SteeringRules::StrongNear) the source Recover leads it off until that is out of reach. A walk of
// its own ends that at once (EndsStandStay). Not for a bot with a person, in an instance, a match or its own capital,
// at a transport, at a named place, in the air, or one creatures ignore. Every check of the AI asks; O(1), and while
// the bot stands one near picture a second
void WatchStand(PlayerbotAI* botAI);
// WP67b: whether the bot goes past the players it keeps away from. `waits`: it has nothing to do but what they cover,
// so this counts against its patience as a walk they hold up does (one count over all of them, SteeringRules::HoldsUp).
// Ask it only while such a player is near
bool HeldByThreat(PlayerbotAI* botAI, bool waits);
// How far outside a unit's reach the bot's walk keeps: the margin and its pet's distance
float KeepOutYards(Player const* bot);

// A bare move of the bot along the mesh to a point the ground was asked for, any generator under it cleared and a
// seated bot up: one straight spline, or with `turns` a running bot's turn spread over its first yards (PlanTurn,
// INTERFACE.md §7), each piece asked with the ground. The spline's points, 2 for a straight one; 0: the engine refused
// it
std::size_t LaunchMove(Player* bot, float x, float y, float z, bool turns);

// The corners of a way the layer does not hold (the follower's walk on the mesh search's points, AV9c) rounded by the
// same planner (RoundCorners, INTERFACE.md §7), each piece asked with the ground; a running bot's first turn too.
// A corner a stretch of the way touches stays sharp; the stretches then name the same places in the rounded way
Movement::PointsArray RoundedWay(Player* bot, Movement::PointsArray const& way,
                                 Acore::PathStretches::Stretches& stretches);

// The fight source (CF13c, PHASES-D-E.md FP1 to FP5): the rows an action switches on (FP2)
enum class FightRow : std::uint8_t
{
    Danger,
    Reach,
    Place,
    Back
};
// A fight began (PlayerbotAI::ChangeEngineOnCombat): while it lasts the layer steps and computes Fight's entries anew
// at each step (FightPlaceRules::Entries), also while a cast runs and the AI sleeps. FightDanger is on from the start,
// the other rows off until an action switches them on. Fight holds entries only while one of its rows is on: its
// drops of the creatures in the fight alone steer nothing. With no entries the fight stays armed (no target, a path,
// another order has the bot), so no begin or end row comes between
void BeginFight(PlayerbotAI* botAI);
// The fight ended (the engine left combat, or the bot died): Fight's entries go and its order under way stops at the
// next step. A flight leaves the fight armed: Fight has no entries while it runs and takes over after it
void EndFight(PlayerbotAI* botAI);
// FP2: an action switches its row on, for the anchor (`anchorId`: the target, a healer's patient; 0 keeps the last)
// within `reach` yd of its centre, or off (a veto). A row switched on stays on until the bot's selected target changes
// or the fight ends. False when no fight is armed, or when the reach row is on for another anchor with a reach of the
// other kind (AU13, melee against ranged: FightPlaceRules::Allow): the action orders its own move as before. CF.122: a
// reach the melee reach action names is `melee`; with the bot `beyond` it the cast gate refuses the casts a move
// breaks at once (FightWalkFirst)
bool FightAllow(PlayerbotAI* botAI, FightRow row, bool on, std::uint64_t anchorId = 0, float reach = 0.0f,
                bool melee = false, bool beyond = false);
// AX16 (FP4): who moves the bot for this row by the last step (FightPlaceRules::MoverOf); the layer before a step ran.
// `anchorId`: the reach row's. O(entries)
FightPlaceRules::Mover FightMover(PlayerbotAI* botAI, FightRow row, std::uint64_t anchorId = 0);
// FP4: the last step with the reach row on for `anchorId` left the approach to the action's path
bool FightWantsPath(PlayerbotAI* botAI, std::uint64_t anchorId);
// AX16: a point that satisfies the place or the back row, for a path: the place's centre, or a point beyond the enemy's
// reach (RingPick). Its height is the bot's, and the target's for a place in water (WM12b). `reachable`: a path leads
// there and it sees `target`, 0 for any. False: none, or sought less than ROW_WAY_MS ago
bool FightRowPoint(PlayerbotAI* botAI, FightRow row,
                   std::function<bool(SteeringRules::Point3 at, std::uint64_t target)> const& reachable);
// AX16: a path to such a point would come into the reach of a creature that is not in the fight (WayWakes). O(units x
// points)
bool FightWayWakes(PlayerbotAI* botAI, Movement::PointsArray const& path);
// FP4 (CF13f): the action orders that path now (`on`: its move is no other code's), or has ordered it (`moved`):
// the move it started is Fight's own while it runs to its end, so the step does not count it as another code's (FP3)
// `forRow`: it leads to a point of FightRowPoint, so the layer's rows wait until it ends
void FightPathMoving(PlayerbotAI* botAI, bool on, bool moved = false, bool forRow = false);
// FP4 (CF13f): SeesToAct with a memo: asked of the engine at most every SIGHT_RECHECK_MS for each of the last two
// units asked (the reach triggers and actions: an enemy, a patient). True with no layer
bool Sees(PlayerbotAI* botAI, Unit* unit);
// The floor walked straight from a place, up to `yards` (SteeringRules::GroundAgain): the one way the layer and the
// search for places ask it
SteeringRules::GroundAnswer GroundFrom(Player* bot, float x, float y, float z, float angle, float yards);
// VP3: whether the bot acts on the unit by a cast, which trees and lamps (M2 models) do not stop: on a friend, and a
// ranged bot (a healer is one) on everything. A melee bot's blow at an enemy needs the full sight
bool ActsByCast(Player* bot, Unit const* unit);
// VP3: whether the bot can act on the unit from where it stands, by sight alone: the one question of the choice, the
// attack door, the reach and the cast. One ray, no memo (Sees has one). It says nothing about stealth: a caller that
// picks an enemy asks CanSeeOrDetect as well
bool SeesToAct(Player* bot, Unit const* unit);
// CF.330: the bot would see the target from a path point: the map's sight from the point at the bot's eye height to
// the target's eye, all checks. `castSight`: as a cast's check (M2 doodads ignored; ActsByCast says when), else the
// full sight
bool SeesFromPoint(Player* bot, float x, float y, float z, WorldObject const* target, bool castSight);
// AU12a: the bot sees a place from where it stands: from its eye to its eye height over the ground there, all checks
bool SeesPoint(Player* bot, float x, float y, float z);
// VP4: the enemy the bot steps back from, nullptr for none (a melee bot or a tank, no target and no attacker): the one
// answer for the "too close" triggers, the flee action and the layer's back row (FightPlaceRules::BackPick). Asked anew
// at most once per step of the layer, so a trigger may read it at each check
Unit* BackEnemy(PlayerbotAI* botAI);
// VP4: whether a leap away from the target (Blink, Disengage) that lands at x, y serves: always while the enemy the bot
// steps back from is the target, while the bot flees, or while it is held (the leap frees it); else
// FightPlaceRules::LeapServes, so a chaser at the bot does not send it out of its own reach of a far target
bool LeapServes(Player* bot, Unit const* target, float x, float y);
// AU60a: FightBack's two facts of the engine. The unit casts now (a cast or a channel; a caster that casts stands, F7);
// the cast check refused an interrupt of the bot's for the spell's least range (NoteTooClose, from the cast check),
// and that is no older than FightPlaceRules::TOO_CLOSE_MS
bool EnemyCasts(Unit const* unit);
void NoteTooClose(PlayerbotAI* botAI);
bool NeedsDistance(PlayerbotAI* botAI, std::uint32_t nowMs);
// An enemy player that a root holds within FightPlaceRules::HELD_YARDS: a step from him is worth it out of his reach
// too (open-world fights VW.22)
bool HeldNear(Player* bot, Unit* enemy);
// AU60d: a cast of any player's is over, or its channel begins (OnPlayerSpellCast, the caster's map thread): the
// outcome of a bot's step from a held or slower enemy (`Steer` rows `kite`)
void NoteCastDone(Player* caster, Spell* spell);
// FP2: the row is on (the engine asks the action that switched it on about a veto at each check)
bool FightRowOn(PlayerbotAI* botAI, FightRow row);
// CF.120: the extra role's node that granted the reach row (its `node`-th role node) is no longer due: reach and
// anchor return to the role's, the row stays on; `Steer` row `reach role`, id the node
void FightRoleReach(PlayerbotAI* botAI, std::uint32_t node);
// CF.121: a combat-engine multiplier switched a granted row off; `Steer` row `row veto <multiplier>`, id the row
void FightRowVetoed(PlayerbotAI* botAI, FightRow row, Multiplier* by);
// FP5: a row was refused only because the bot moves; in its role's reach the bot stands for REFUSED_HOLD_MS. AU12b: not
// while the layer steps out of a danger or for a row only a gap between two casts can serve
// (FightPlaceRules::StepGoesFirst)
// VP21: round an obstacle it leaves no hold either; the bot stops for `info` once the chaser is far enough
// pvp-2 VZ4a: the walk on free feet ends for `info`, and the bot is held for it (FightStandRules::LeavesNoHold)
void FightMoveRefused(PlayerbotAI* botAI, SpellInfo const* info);
// pvp-2 VZ4a: the engine had this action next, no multiplier against it, and it was not possible. While the bot walks
// on free feet, and only its moving is in the way of a cast, the walk ends for it; else nothing
void CastWishRefused(PlayerbotAI* botAI, Action* action);
// pvp-2 VZ17a: the bot walks on free feet, and that walk ends for a control's cast bar too (key feet.bar). O(1)
bool WalkEndsForControl(PlayerbotAI* botAI);
// ... this spell has a cast the bot's moving breaks, and nothing else is in the way of it. Runs a cast check
bool CastsOnceItStands(PlayerbotAI* botAI, std::uint32_t spellId, Unit* target);
// pvp-2 VZ7: a melee enemy attacks the bot, each who does is slowed, held or out of his reach now, and the walk on free
// feet would take this attack, has a place and no patient about to die keeps the bot from it. Asks nothing of the
// bot's feet, so a held bot gets its answer. Casts rays
bool WalkHasPlace(PlayerbotAI* botAI);
// ... its cast check leaves the bot's moving out now
bool AsksAsStanding(PlayerbotAI const* botAI);
// ... and until the bot has stopped and turned for it nothing ranked below it goes out: that one's global cooldown
// would hold the cast back again, for good (FightStandRules::KeepsCastsBack)
bool StopsForCast(PlayerbotAI const* botAI);
// ... a cast waits only for the bot's turn to its target
void NoteCastTurns(PlayerbotAI* botAI);
// AU12b, awareness-8 BA6: the layer's order takes such a step now, so a new attack neither stops nor turns the bot:
// with its casts refused, a caster's filler begins its swing and stood it still for FOREIGN_STOP_MS (run
// 1797948566039). O(list)
bool StepsBetweenCasts(PlayerbotAI* botAI);
// CF.122: the bot walks to a melee reach it stands beyond: the cast gate refuses a spell a move breaks as while it
// moves. One bit
bool FightWalkFirst(PlayerbotAI* botAI);
// Awareness-8 BA10: a lead of the fight is due (FightShiftRules::LeadDue) and the bot fights hand to hand: the cast
// gate refuses a spell on an enemy that a move breaks. O(1)
bool LeadDue(PlayerbotAI* botAI, SpellInfo const* info);
// FP5's hold predicate for a spell (FightHold, CastingNow and the cast gate share it): a cast of `castMs` that a move
// breaks, or a channel that a move breaks
bool MoveBreaks(SpellInfo const* info, std::int32_t castMs);
// CF.103: the fight's own order moves the bot now, for its place or for a lead (AU12a). O(list)
bool FightMoves(PlayerbotAI* botAI);
// CN28f3: whether the point lies in a harmful area the layer knows, its margin included. O(areas)
bool InKnownArea(PlayerbotAI const* botAI, float x, float y);
// WP63: the flight from enemy players (FleeAttackersAction) has its entries on the layer. O(list)
bool FleesPlayers(PlayerbotAI const* botAI);
// WP63: that flight's way round, which the layer walks to its end or until the bot lost it (its AI is woken then);
// beside the flight's entries, whose homes and trail it puts on the leg under way. A clear of the source ends it
void SetFlightWay(PlayerbotAI* botAI, FlightWay const& way);
bool RunsFlightWay(PlayerbotAI const* botAI);
// The step, from the early block while BotWork::Steer is set; it never takes the update
void Update(PlayerbotAI* botAI, Player* bot);
// A teleport empties the list (PlayerbotAI::HandleTeleportAck: the world thread's loop, never while maps update)
void Teleported(PlayerbotAI* botAI);

// `playerbots aw steer <bot> [print [<tag>] | clear | set [free] [once <ms>] <item> ..]` (tests, constraint steer): the
// test source's entries (free: without passive, the bot's own AI goes on beside them); a print (also with no verb) of
// the list, the report and the counters
bool HandleCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest);
}  // namespace Steering

#endif
