/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AWARENESS_H
#define _PLAYERBOT_AWARENESS_H

#include <G3D/Vector3.h>

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "AwarenessRules.h"
#include "DangerRules.h"
#include "EncounterHelpers.h"
#include "RestClock.h"
#include "RouteTypes.h"
#include "SharedDefines.h"

class ChatHandler;
class Corpse;
class Creature;
class Player;
class PlayerbotAI;
class Spell;
struct CreatureTemplate;
class Unit;
struct GraveyardStruct;
struct Position;

// The bot's picture of the units around it, filled from one grid visit (AwarenessRules.h holds the types and rules).
// Every call runs on the bot's own map thread, or on the world thread between map updates (console commands)
namespace Awareness
{
// AS28 (S1, AS.43): how a creature fights, as a player who knows the zone has learned it: whether the engine keeps it
// at a spell's range (its SmartAI script's main or combat-move spell, else a combat distance; a C++-scripted creature
// by its mana) and that range as its strike reach. Learned once per kind (LoadCasting, before any map runs); a lookup
struct Casting
{
    bool casts = false;
    float reachYards = 0.0f;  // 0 for one that closes to melee
};
void LoadCasting();
Casting CastingOf(Creature const* creature);

// The creature moves on a path (Motion::Path: a waypoint path, an escort, a formation), a pause on it included. O(1)
bool OnPath(Creature const* creature);

// The engine's part of one creature's call without its sight (AnswersCall): whether `callee` would assist `caller`
// against the bot, a hidden bot asked as seen. A pet and a charmed creature call nobody. The bot's map thread
bool Answers(Player const* bot, Creature const* caller, Creature const* callee);

// The enemies of one fight that get a FightEnemy row (AW5); more are not written
constexpr std::size_t FIGHT_ENEMIES_KEPT = 32;
// The joiners a taken pick keeps for its target (AW54, the FightEnemy row's "named at the pull"); more go unmarked
constexpr std::size_t NAMED_KEPT = 16;

// The safe-point search's walkable tests, kept while the centre stays (AW7): the centre, the radius and per candidate
// the result and the ground's height
struct WalkCache
{
    std::uint32_t mapId = 0;
    std::uint32_t instanceId = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float radius = -1.0f;
    std::array<AwarenessRules::Walk, AwarenessRules::CANDIDATES_MAX> walk{};
    std::array<float, AwarenessRules::CANDIDATES_MAX> ground{};
};

// AW8: the memo of one return from death (INTERFACE.md §3.4): the death it belongs to (AwarenessRules::DeathKey), when
// it began, the unclear clock, the healer's way once chosen and why, whether its grave had no healer (AW30b), the
// rule's last step with the facts the Rise row reads, the progress test of its walks and its healer searches (AW33b),
// the ground of its grave and the grave of its bound (AW38a). Cleared at the rise and at a new death; not a memory of
// a place (AW.1)
struct DeadMemo
{
    std::uint32_t death = 0;
    std::uint32_t startMs = 0;         // the first ask of this death: the bound's clock without corpse or death edge
    std::uint32_t unclearStartMs = 0;  // 0: no look without a clear point since the last one with
    bool healerChosen = false;
    AwarenessRules::DeadReason healerReason = AwarenessRules::DeadReason::None;
    bool graveWithoutHealer = false;  // a search at the grave found no healer (GraveFacts::searched)
    AwarenessRules::DeadStep last;
    std::uint32_t lastMs = 0;  // 0: no step yet
    AwarenessRules::DeadFacts facts;
    AwarenessRules::WalkWatch walk;  // AW33b: the walk under way and its window (WalkStalled)
    // PB15a: the way of the walk's last order and the target it was ordered to (NoteWalkWay; empty: none)
    std::vector<AwarenessRules::WayPoint> way;
    float wayX = 0.0f;
    float wayY = 0.0f;
    bool healerSearched = false;    // a search ran within GRAVE_SEARCH_YARDS of the grave's point
    std::int8_t healerFound = -1;   // what the last search at the grave found: -1 none yet, 0 no healer, 1 a healer
    std::uint32_t groundGrave = 0;  // AW38a: the grave whose ground graveGround holds (0: none judged yet)
    AwarenessRules::Ground graveGround = AwarenessRules::Ground::Quiet;
    bool boundGraveChosen = false;  // AW38a: the bound's grave was chosen (boundGrave; 0: the game's)
    std::uint32_t boundGrave = 0;
    // AW50a: the walk-start rows (the last start's step and target; the yards of the starts since the first Wait step)
    // and this tick's refused walk (its gate, read by the row the refusal leads to)
    AwarenessRules::DeadStep walkStep;
    bool walkStarted = false;
    float walkX = 0.0f;
    float walkY = 0.0f;
    bool waited = false;
    float walked = 0.0f;
    AwarenessRules::WalkGate gate = AwarenessRules::WalkGate::None;
    // AW50: the death's last refused walk (the revive row's gate) and how its search ended (the PathGenerator type, 0
    // when the refusal searched nothing), the kept waiting point and when
    // it was chosen (AwarenessRules::KeepPoint), the bound's steps taken where no way was left (boundTaken), the look
    // around of line 8 made (AwarenessRules::LooksAround)
    AwarenessRules::WalkGate lastGate = AwarenessRules::WalkGate::None;
    std::uint32_t gatePathType = 0;
    AwarenessRules::SafePoint point;
    std::uint32_t pointMs = 0;
    bool boundTaken = false;
    bool lookedAround = false;
};

// AW50a: a walk-start row is due (AwarenessRules::WalkStartDue) and the death's walked yards with it
struct WalkStart
{
    bool due = false;
    float walked = 0.0f;
};

// AW38b: a leaving under way (INTERFACE.md §3.6): begun by a Leave of a bot that is not sick, or because of a player
// (BeginPlayerLeaving), ended by its Done and by a death. The walk's place is searched once per walk (FindLeavePlace);
// the counts are the step's (LeaveStepFacts)
struct Leaving
{
    bool active = false;
    AwarenessRules::LeaveCause cause = AwarenessRules::LeaveCause::Ground;
    // World PvP WP61: it rose near a player it keeps away from; it walks first and recovers after (RecoverFactsOf)
    bool fromRise = false;
    // When and where from: the rise, or the moment and the place the bot gave up
    std::uint32_t startMs = 0;
    std::uint32_t originMap = 0;
    float originX = 0.0f;
    float originY = 0.0f;
    bool searched = false;
    bool placeFound = false;
    std::uint32_t placeMap = 0;
    float placeX = 0.0f;
    float placeY = 0.0f;
    float placeZ = 0.0f;
    bool walkBegun = false;
    // World PvP WP68: the place of the walk before this one, when the bot is under way because of a player and was not
    // clear at its end, and the walks that failed
    bool walkedBefore = false;
    float beforeX = 0.0f;
    float beforeY = 0.0f;
    std::uint32_t walksFailed = 0;
    std::uint32_t hearthTries = 0;
    std::uint32_t waitStartMs = 0;
    AwarenessRules::LeaveAct lastAct = AwarenessRules::LeaveAct::Yield;
};

// The bot's picture and its age; PlayerbotAI::awareness, created on the first Look or the record's first note of the
// bot (NoteAttack, OnFightOpen, OnRise, OnDeath)
struct Store
{
    AwarenessRules::Picture picture;
    bool built = false;
    std::uint32_t fillUs = 0;       // the last fill's duration
    std::uint16_t deadSkipped = 0;  // dead units within the range at the last fill, not in the picture
    // AW5, the record. The bot's own attack call (NoteAttack): its target, read and cleared at the fight's edges
    std::uint64_t notedTarget = 0;
    AwarenessRules::Caller notedCaller = AwarenessRules::Caller::Other;
    // The enemies of the bot's last fight with a FightEnemy row, kept until the next fight opens (a death reads them)
    std::array<std::uint64_t, FIGHT_ENEMIES_KEPT> fightEnemies{};
    std::uint8_t fightEnemyCount = 0;
    std::uint32_t fightStartMs = 0;
    std::uint32_t fightCloseMs = 0;  // the fight's close (OnDeath reads the set only for a while after it)
    // The bot's last rise (OnRise): when and where; AW9: the deaths in a row beside it (INTERFACE.md §3.5) and the
    // last death edge's stamp (OnDeath, wall seconds; 0 after the rise), the death a return belongs to
    bool rose = false;
    std::uint32_t roseMs = 0;
    std::uint32_t roseMap = 0;
    float roseX = 0.0f;
    float roseY = 0.0f;
    std::uint32_t row = 0;
    std::uint32_t died = 0;
    // AW55: the last death's place outside a battleground (OnDeath), kept over the rise: the row's anchor and the
    // careful stretch's (CareStretch). Reset by a new login only, never saved (AW.1: no memory of places)
    bool deathPlaced = false;
    std::uint32_t deathMap = 0;
    float deathX = 0.0f;
    float deathY = 0.0f;
    // AW7: created by the first FindSafePoint
    std::unique_ptr<WalkCache> walks;
    // AW8: the return from death under way
    DeadMemo dead;
    // AW37b: the last route the trigger `way danger` judged (DangerRules::WayDue)
    DangerRules::JudgedPair judged;
    // AW38b: a rise not judged by the leaving yet (LeaveDue): set by the rise, ended by the judgement and by a death
    bool leaveDue = false;
    Leaving leaving;
    // The trip id of a leaving's walk a death cut: ended at the next rise's judgement (0: none)
    std::uint32_t droppedWalk = 0;
    // AS33 (AS32 fault 4): the trip id of a leaving's walk that ended `done` while the walk goes on (ASL1): a death on
    // it still drops it (AwarenessRules::TripDeathDrops); ended by the next death (0: none)
    std::uint32_t leaveTrip = 0;
    // AW33b: the self-rise rule's last ask (one per tick), the first ask of a body whose death has no edge's stamp,
    // and the self-resurrection it ordered (the Rise row's `self`); all ended by the rise and by the next death
    std::uint32_t selfRiseAskMs = 0;
    std::uint32_t selfRiseStartMs = 0;
    std::uint32_t selfRiseOrderedMs = 0;
    AwarenessRules::SelfRiseFacts selfRiseFacts;
    AwarenessRules::SelfRiseAct selfRiseAct = AwarenessRules::SelfRiseAct::Wait;
    // AW54 (§3.9): the learned worth's sums, from the prior at each login (AW.40: a new store, no table)
    AwarenessRules::Worth worth;
    // AT61 (§3.13 rule 2): the fights won against one creature and their seconds, from the login on
    AwarenessRules::FightTime fightTime;
    // The open fight as the worth reads it (OnFightOpen to OnFightClose): the enemies as each entered, priced at the
    // close (AT4a; the same index as fightEnemies), whether all were creatures, whether anyone stood beside the bot,
    // its health at the start and the lowest an update saw
    bool fightOpen = false;
    std::array<AwarenessRules::PricedUnit, FIGHT_ENEMIES_KEPT> fightPriced{};
    bool fightCreaturesOnly = true;
    bool fightBeside = false;
    // AU51b (§3.9): the units that fought beside the bot (FightInputOf's members with `fights`), each at its worth and
    // health as it first fought, the first fightMemberCount, and their guids; what the lesson credits (LessonShare)
    std::array<AwarenessRules::FightMember, AwarenessRules::FIGHT_MEMBERS_MAX> fightMembers{};
    std::array<std::uint64_t, AwarenessRules::FIGHT_MEMBERS_MAX> fightMemberGuids{};
    std::uint8_t fightMemberCount = 0;
    // AS.59: the side's health (the bot and the fight's pet) at the start and its lowest; the fight's pet, fixed at the
    // open (0: none), and its share of the side's maximum health then; the bot's own start and lowest, for the row
    float fightStartPct = 100.0f;
    float fightLowestPct = 100.0f;
    std::uint64_t fightPetGuid = 0;
    float fightPetShare = 0.0f;
    float fightOwnStartPct = 100.0f;
    float fightOwnLowestPct = 100.0f;
    // AU23b: the gear's factor at the open; the durability a death takes must not reach the fight's lesson
    double fightGear = 1.0;
    // AW57 (§3.10 part 1): the fight judgement's last answer (stay at the open, before the first), the bot's health it
    // was judged at, and the combat references counted at the last tick (a join past the kept enemies raises it)
    AwarenessRules::FightAnswer fightAnswer;
    AwarenessRules::FinishWait finishWait;  // AT5a: the fight's finishing wait, the bound's clock
    float fightJudgedPct = 100.0f;
    std::uint32_t fightRefs = 0;
    // AW17 (§3.10 parts 4, 5): the flight under way (its take to its end; the step runs while it holds, on the bot's
    // map thread), whether this fight had one (FightInput::fled: set at the take, from `fleeing` at the next open), its
    // clock, the two moments for AW58 (cleared at the end), the pets and guardians it holds passive, and what the end
    // row reads: the map, the yards walked from the last place, the health at the take and the lowest since. AU3c: the
    // fight's first take, what its lesson reads: the side's health then and the leave's `theirs` (reset at an open that
    // is not a flight's)
    bool fleeing = false;
    bool fled = false;
    float fightTakePct = -1.0f;
    std::uint32_t fightStill = 0;
    AwarenessRules::FlightClock flight;
    AwarenessRules::FleeMoments moments;
    std::vector<EncounterHelpers::SavedMinionStance> stances;
    std::uint32_t fleeMapId = 0;
    float fleeLastX = 0.0f;
    float fleeLastY = 0.0f;
    float fleeWalked = 0.0f;
    std::uint32_t fleeStartHealth = 0;
    std::uint32_t fleeLowestHealth = 0;
    // AW18 (AW.52): the take's place (on fleeMapId), the careful stretch's place after a flight the bot survives (AS13)
    float takeX = 0.0f;
    float takeY = 0.0f;
    // LT1b: the way the bot came (KeepTrail); AS11b: the flight's direction
    AwarenessRules::Trail trail;
    // AS11b (INTERFACE.md §19.2): the flight on the steering layer: its chasers (read again at each step), the trail as
    // kept at the take and the step on it, the target to give back at `ground`, the last renewal of the entries, and
    // the watch of AS.26 (steps the layer was pressed; of them, steps the bot still gained on the nearest home)
    AwarenessRules::FlightChasers flightChasers;
    AwarenessRules::Trail flightTrail;
    std::uint8_t flightTrailStep = 0;
    std::uint64_t flightTarget = 0;
    std::uint32_t flightSetMs = 0;
    // AS27b: the flight's last step (OnFlightTick runs on its own clock at the bot's update)
    std::uint32_t flightTickMs = 0;
    // AS29 (AS.42): the last step at which a creature fought the bot, and the chasers the entries were last written
    // from, so the quiet second before a reset keeps them
    std::uint32_t flightFoughtMs = 0;
    AwarenessRules::FlightChasers flightEntryChasers;
    float flightHomeYards = 0.0f;
    std::uint32_t flightPressed = 0;
    std::uint32_t flightPressedAway = 0;
    // AS12b (AS.27, AS.28): the flight's ready tools, read at the take, after each cast of the bot (its last spell's id
    // and second) and on a change of the chasers, never per tick; the forecast at each step reads this list
    AwarenessRules::FlightTools flightTools;
    // AS31: the bot's own casts since the take, by spell (OnSpellCast); the end writes them
    AwarenessRules::FlightCasts flightCasts;
    std::uint32_t flightCastId = 0;
    std::int64_t flightCastTime = 0;
    // AS13 (AS.29): the layer found no ground at the flight's last step (the stretch does not open after it); the
    // careful stretch a survived flight opened and the one danger raised in it (AwarenessRules::AfterFlight)
    bool flightNoGround = false;
    // AS27b (AS.41, F1 settled 2, 3): the fresh creatures the flight's decided steps entered (pulls, each once, with
    // its head start; the forecast counts those AwarenessRules::PullsLive keeps), how many (at most the list), the
    // nearest the bot came to one's centre (below 0: none), and what the ticks watch (turns, the slow)
    AwarenessRules::FlightChasers flightPulls;
    std::uint32_t flightPulled = 0;
    float flightNearest = -1.0f;
    AwarenessRules::FlightWatch flightWatch;
    // AS29b (AS.46, S3): the flight's cause was the engine rule's leave (it never turns), when it last asked the turn,
    // and the turn's last answer (its end row's ours and weight)
    bool flightUnfightable = false;
    std::uint32_t flightTurnAskMs = 0;
    AwarenessRules::TargetAnswer flightTurn;
    AwarenessRules::FlightStretch stretch;
    // AS15 (AS.30, AS.58): the one recovery after a survived flight end or a rise (begun, or due at the combat flag's
    // fall), stepped at the bot's update (OnFlightTick)
    AwarenessRules::Recovery recovery;
    // AU.26: the walk clocks' and the quest order's one fact, a recovery or a rest to full (NoteRest)
    TravelProgress::RestClock rest;
    bool restingToFull = false;
    bool recoverArm = false;  // a rise's recovery: the layer's watch arms at the next update (RecoveryTick)
    // AS13 (AS.37): the last order's danger event, one per order (AwarenessRules::RaiseForOrder)
    AwarenessRules::OrderDanger orderDanger;
    // The pick's wait (and the quest executor's hold, AW54d): its clock on the map it began on, its point while the
    // last answer was `wait`, whether this wait's `wait` and `crowded` rows were written, the executor's look (its
    // ms stamp) HoldOff last answered, and who answered last (AwarenessRules::RowAfter: GRIND_WAIT, else the order's
    // HoldOwner; the grind walks only to its own point, GrindWalks)
    AwarenessRules::WaitClock waitClock;
    std::uint32_t waitMapId = 0;
    std::uint32_t waitInstanceId = 0;
    bool waiting = false;
    float waitX = 0.0f;
    float waitY = 0.0f;
    float waitZ = 0.0f;
    bool waitRowed = false;
    bool crowdedRowed = false;
    std::uint32_t holdLook = 0;
    std::uint32_t waitOwner = AwarenessRules::GRIND_WAIT;
    // The last taken pick's target and the joiners `target` named for it; the fight that opens on that target marks
    // them in its FightEnemy rows
    std::uint64_t namedTarget = 0;
    std::array<std::uint64_t, NAMED_KEPT> namedJoiners{};
    std::uint8_t namedCount = 0;
    bool fightNamed = false;
};

// What is around the bot now, both sides; rebuilt first when it is older than its age (AwarenessRules::IsFresh)
AwarenessRules::Picture const& Look(PlayerbotAI* botAI);

// The bot's stored picture on an open-world map while it is fresh by its own age, for the target searches (AU62b, VW3):
// nullptr when there is none, it is stale or the map is an instance, and the caller's own search answers. In a fight with
// players it is rebuilt first when stale (at most once a second): several rules ask then, and nothing else fills it
AwarenessRules::Picture const* OpenWorldPicture(PlayerbotAI* botAI);

// Whom the unit fights as the bot can tell (FightLinkRules.h), asked of the unit now; 0 for nobody
std::uint64_t FightsWhom(Player* bot, Unit* unit);

// The scene's picture (awareness-3 AT3a, PLAN §3.6): a fresh fill of what is around `subject` into `into` (its
// picture), through the same visit, reach, band and sight as Look, but never the subject's own store, its age or its
// counters, so a watched bot knows nothing more than an unwatched one. botAI may be null (a player, AT3b): the self's
// item level and worth keep their defaults. On the subject's map thread; an empty picture outside the world
void Snapshot(PlayerbotAI* botAI, Player* subject, Store& into);

// Who would join if the bot attacked this creature of its picture: the neighbours the engine would call when the
// target enters the fight (AwarenessRules::WouldAssistByPlace, then the engine's CanAssistTo and the target's line
// of sight to each), and AT6a the members of the target's formation its rule calls, whatever their side and place
// (AwarenessRules::JoinFormation; marked in `formation`). Slots of the picture; empty when the target is not a
// creature in it. No grid visit
AwarenessRules::UnitList JoinersOf(PlayerbotAI* botAI, std::uint64_t targetGuid);

// Who reaches this point of the bot's map (AwarenessRules::JudgePoint, INTERFACE.md §3.2) on a picture at most
// FRESH_IN_FIGHT_MS old whoever asks. No row, no side effect; a bot that is not in the world answers not in view
AwarenessRules::PointAnswer JudgePoint(PlayerbotAI* botAI, Position const& position);

// `sides` (AwarenessRules::JudgeSides, INTERFACE.md §3.8) about the unit of this guid, 0 or the bot's own guid naming
// the bot: whether its side holds the fight it stands in, from the links of a picture at most FRESH_IN_FIGHT_MS old. A
// unit not in the picture, or a bot that is not in the world, holds with theirs 0. On the bot's map thread or the world
// thread between map updates; no row, no side effect
AwarenessRules::SidesAnswer JudgeSides(PlayerbotAI* botAI, std::uint64_t unitGuid);

// `target` (AwarenessRules::JudgeTarget, INTERFACE.md §3.8): whether the bot takes the unit of this guid, on a picture
// at most FRESH_IN_FIGHT_MS old with the engine's joiners on that same picture (JoinersIn: none for a player or a
// pet). `joins` are slots of that picture, valid until the next Look. A unit not in the picture, or a bot that is not
// in the world, is left as unknown. The threads as JudgeSides; no row, no side effect; safe per candidate in one tick.
// AW55: in the careful stretch after a death (CareStretch) the judgement is careful
AwarenessRules::TargetAnswer JudgeTarget(PlayerbotAI* botAI, std::uint64_t targetGuid);

// AW55 (INTERFACE.md §3.9 part 5): the bot is in the careful stretch now (AwarenessRules::InCareStretch of the store's
// newest start, at the bot's place: a rise with the last death's place, or AS13's survived flight with its end and its
// take's place): `target`'s careful mode for the pick and the single judgement alike. O(1): store fields and one
// distance; false without a store or out of the world
bool CareStretch(PlayerbotAI* botAI);

// AS13 (AS.29, INTERFACE.md §19.4): what a caller reads after a flight: the careful stretch (CareStretch) and the
// danger awareness raised, its cause or none, with its getMSTime stamp. The danger is kept until the bot is ROW_YARDS
// from where it stood at the raise or ROW_SECONDS have passed (AwarenessRules::DangerAt): any number of readers, in
// any order; the read clears nothing. A caller ends its order on a danger raised while that order ran, and one an
// order already ended on is none here (AS33, AwarenessRules::OrderDangerAt). O(1)
struct AfterFlight
{
    bool careful = false;
    bool flight = false;  // AS13 (AS.38): within a survived flight's time, anywhere (AfterSurvivedFlight; not a rise)
    AwarenessRules::DangerCause danger = AwarenessRules::DangerCause::None;
    std::uint32_t dangerMs = 0;
};
AfterFlight ReadAfterFlight(PlayerbotAI* botAI);

// AS13 (AS.37, INTERFACE.md §19.4): an order's failure raises its danger, `cause` wait_out (HoldOff's crowded raises
// it) or no_target (the quest executor's quiet end with every candidate left), inside a careful stretch or not, one
// event per order (`order`: its start stamp; AwarenessRules::RaiseForOrder). A `fled_twice` raised while the order ran
// is its event. The first raise writes the `Retreat danger` row (id the cause, amount the seconds the order ran).
// Returns the order's event, on which the caller ends its order `danger`; `cause` itself, unrecorded, for a bot with
// no store. O(1), the bot's map thread
AwarenessRules::DangerCause RaiseOrderDanger(PlayerbotAI* botAI, AwarenessRules::DangerCause cause,
                                             std::uint32_t order);
// AS33 (AS32 fault 3): the caller ended its order `danger`: the event it ended on is spent and ends no other order
// (AwarenessRules::SpendOrderDanger). O(1)
void SpendOrderDanger(PlayerbotAI* botAI);

// AS18c (AS.33): the walk's danger outside an order (a trip's leg, the gather walk, a quest status without an order):
// its `Retreat danger` row, id `way_blocked`, at every walk that takes it (Steering::TakeBlocked). O(1)
void RaiseWalkDanger(PlayerbotAI* botAI);

// Where within `radius` of `centre` nobody reaches, at a place the bot can walk to (AwarenessRules::FindSafePoint,
// INTERFACE.md §3.3): the candidates on their rings, the walkable test from the centre (ground within WALK_Z_YARDS of
// the centre's height, no water, a complete path at most WALK_DETOUR times the straight line plus WALK_DETOUR_YARDS),
// its results kept while the centre stays; `from` is the bot's place. No row, no side effect
AwarenessRules::SafePoint FindSafePoint(PlayerbotAI* botAI, Position const& centre, float radius);

// A candidate of a pick (AW54): the unit's guid and the caller's class for it (0 best)
struct TargetOffer
{
    std::uint64_t guid = 0;
    std::uint8_t tier = 0;
};

// A pick's live answer: the rules' (its `index` names the offer), whether the `wait` or `crowded` row is due (the
// first of its kind since the wait's clock last changed), and the smallest fight judged with its reason (unknown when
// none was known)
struct TargetPick
{
    AwarenessRules::PickAnswer answer;
    bool careful = false;  // AW55: judged in the careful stretch (CareStretch)
    bool rowDue = false;
    std::uint32_t smallest = 0;
    AwarenessRules::TargetReason smallestReason = AwarenessRules::TargetReason::Unknown;
};

// `target`'s pick (AwarenessRules::PickTarget, INTERFACE.md §3.9 part 4) over the first PICK_CANDIDATES offers, judged
// on one picture with the engine's joiners on it. `waits`: a `wait` at a clear point (FindSafePoint around where the
// wait began, RISE_YARDS) under the store's clock; a caller that does not wait gets `take` or `crowded`, and its take
// ends a wait the store holds (AW54d: the quest executor's seek is its take), else the clock stays as it is. A take
// keeps its target's joiners for the FightEnemy rows. The threads as JudgeTarget; no row
TargetPick PickTarget(PlayerbotAI* botAI, TargetOffer const* offers, std::size_t count, bool waits);

// The point of the wait the grind's last pick answered, while its clock runs on the bot's map (the grind's walk); a
// hold's wait never (AwarenessRules::GrindWalks)
bool WaitPoint(PlayerbotAI* botAI, Position& point);

// AW54d (AW.42 (b), INTERFACE.md §3.9 part 4): the quest executor's hold off (AwarenessRules::HoldAnswer) on the
// store's wait clock, the pick's. `left`: the order's latest look left a creature and none is held
// (AwarenessRules::LeftInLatestLook); `look`: that look's ms stamp; `order`: the order's start stamp (the wait's
// owner, AwarenessRules::HoldOwner). `wait`: `point` is the clear point within
// RISE_YARDS of where the wait began, the bot walks there and looks on; `crowded` (the clock at TARGET_WAIT_SECONDS, or
// no clear point): awareness raises the order's `wait_out` (RaiseOrderDanger, AS.37) and the order ends; `none`: the
// order goes on, a running wait ended. A look already answered gets its point again while the clock is open, without a
// search. Rows `decision target wait|crowded order` (value: the seconds the clock ran, ref the worth), once per clock
// and order (AwarenessRules::RowAfter: also on a clock the order did not start); PerfMonitor row "awareness hold". The
// bot's map thread
AwarenessRules::HoldAct HoldOff(PlayerbotAI* botAI, bool left, std::uint32_t look, std::uint32_t order,
                                Position& point);

// The worth the bot fights with in hundredths (the `target` rows' ref): learned (its start before the store exists),
// times its gear's factor (AU23b). The map thread of the bot
std::uint32_t WorthHundredths(PlayerbotAI* botAI);

// AT61 (§3.13 rule 2): the bot's own seconds for a fight against one creature (AwarenessRules::FightSecondsOf); their
// start before the store exists
float FightSeconds(PlayerbotAI* botAI);

// A creature template's rank as awareness's table reads it: its rank, a dungeon boss's flag as Boss (groups and guilds
// WS3a: the planner's quest gather rates a quest's kill targets by it). Any thread: the template is read only
AwarenessRules::Rank RankOf(CreatureTemplate const* creatureTemplate);

// AW8: what this dead bot does next (AwarenessRules::NextOfDead): fills the facts once (own place and the search
// around the corpse only within GHOST_LOOK_YARDS of it), asks the rule and keeps the step in the return's memo (its
// `last`); a step of the healer's way sets healerChosen. `corpse` is the bot's corpse on its map or null. Map thread
DeadMemo const& NextOfDead(PlayerbotAI* botAI, Corpse const* corpse);
// The walk the last step named could not start: the same facts with corpseWalkFailed, asked once more
DeadMemo const& NextOfDeadWalkFailed(PlayerbotAI* botAI);
// AW50a: the walk of the last step goes to x, y this tick, `yards` from the ghost (planar); `stepChanged` is the step
// against the last tick's. Due marks the start in the memo and adds its yards to `walked` after the first Wait step
WalkStart NoteWalkOrder(PlayerbotAI* botAI, bool stepChanged, float x, float y, float yards);
// AW50a: why the walk of the last step was refused this tick (cleared by the next NextOfDead), with the type of the
// path search that refused it (0: none ran)
void NoteWalkRefused(PlayerbotAI* botAI, AwarenessRules::WalkGate gate, std::uint32_t pathType);
// AW33b: a tick of the walk the last step named, to the target at x, y (the walk to the corpse, a point or the leader,
// or to the grave): true when the ghost came less than WALK_PROGRESS_YARDS nearer over the last WALK_PROGRESS_SECONDS
// (AwarenessRules::WatchWalk, WalkStalled), which the caller reports as the walk's failure
bool WalkStalled(PlayerbotAI* botAI, AwarenessRules::WalkKind kind, float x, float y);
// PB15a: the way a walk of the dead was just ordered along, to the target (x, y): WalkStalled judges the walk by the
// yards left on it. An empty way (an order that searched none) leaves the last one standing
void NoteWalkWay(PlayerbotAI* botAI, std::span<G3D::Vector3 const> way, float x, float y);
// AW33b: the self-rise rule (AwarenessRules::SelfRiseStep) for a body that holds a self-resurrection: its place on its
// own picture, the battleground, a player's bot and the seconds since the death; asked once per tick (`self resurrect`
// and `auto release` both read it), the body's seconds into bodySeconds when given. Map thread
AwarenessRules::SelfRiseAct SelfRise(PlayerbotAI* botAI, std::uint32_t* bodySeconds = nullptr);
// AW33b: the bot sends the self-resurrection the rule ordered (its Rise row's word is `self`)
void OrderSelfRise(PlayerbotAI* botAI);
// AW9: the grave's facts the spirit healer action finds for a step of the healer's way or of the bound
struct GraveFacts
{
    bool known = false;          // the game's grave for where the ghost stands
    bool atGrave = false;        // on its map within reach of it
    bool atGravePoint = false;   // AW33b: within GRAVE_SEARCH_YARDS of its point (planar), where the revive happens
    bool healerInRange = false;  // a living spirit healer found near it (searched at most every GHOST_HEALER_RETRY_MS)
    bool looked = false;         // a search for the healer ran this tick (AW33b: the healer_wait row's `found`)
    bool searched = false;       // that search ran this tick within GRAVE_SEARCH_YARDS of the grave's point (AW30b)
    bool walkFailed = false;     // the walk to it could not start
    bool seen = false;           // a real player would see the teleport to it
};
// The last step's facts with the grave's, asked once more (the healer's way and the bound name their step by them); a
// search at the grave that found no healer sets the memo's graveWithoutHealer for this death
DeadMemo const& NextOfDeadAtGrave(PlayerbotAI* botAI, GraveFacts const& grave);
// The return's memo of this bot, null before its first ask
DeadMemo const* LastOfDead(PlayerbotAI* botAI);
// AW38a: the grave of a persistent ghost's healer's way and of its bound. Before the bound the game's, the grave its
// zone links nearest to where the ghost stands (where the release sent it, WU34); past the bound, chosen once for the
// death, the nearest grave of the ghost's map its side may use (LoadGraveSides) whose ground is not deadly as the
// revive leaves the bot (GraveGround), else the game's. Null without one. Map thread, after this death's NextOfDead
GraveyardStruct const* GraveOf(PlayerbotAI* botAI);
// AW38a: the grave's ground for the bot as the spirit healer's revive leaves it (DangerRules::JudgeGround at 50 %
// health, sick where the bot pays for the revive at a level the sickness reaches), kept for the death per grave;
// quiet without a grave
AwarenessRules::Ground GraveGround(PlayerbotAI* botAI, GraveyardStruct const* grave);
// AW38a: which side may use each grave (graveyard_zone: faction 0 both, else the faction's side), one query before the
// world runs; read lock-free afterwards
void LoadGraveSides();
// A real player's order (the chat command `revive`): this death takes the healer's way
void ChooseHealer(PlayerbotAI* botAI);
// The deaths in a row of the bot's last death (INTERFACE.md §3.5), 1 at least
std::uint32_t DeathsInRow(PlayerbotAI* botAI);
// GC6: the seconds since the death the bot lies dead from; 0 for a bot without a store or a death stamp
std::uint32_t SecondsSinceDeath(PlayerbotAI* botAI);
// AW9, AS15 (INTERFACE.md §3.6, §19.5): the facts a trigger may read in constant time: the recovery runs (after a
// flight's end or a rise), the sickness aura of a bot that rose since its login; false for a bot without a store, dead,
// in a battleground or led by a real player
bool RecoverFactsOf(PlayerbotAI* botAI, AwarenessRules::RecoverFacts& facts);
// `playerbots aw look <bot> [target=<entry|guid:<counter>|name>]`: the picture, one unit per line; with a target
// also the line of who would join it
bool HandleLookCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest);
// `playerbots aw check <bot> [enemies=<n>] [entries=<e1,e2..> spawns=<n>] [target=.. joins=<n>] ...`: a test's
// verdict line (the words: Awareness.cpp, CheckUsage)
bool HandleCheckCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest);
// `playerbots aw judge <bot> point <x> <y> <z> | from <unit> <how> [expect=<word,..>]`: the point judgement as a line;
// with expect= a test's verdict line (FIXTURE check), the words clear, reached, inview, outview, takeable, untakeable,
// supported (support above weight), unsupported (support 0). `sides <unit>` (holds, outweighed) and `target <unit>`
// (take, leave, none, strong, many, unknown, joins0) ask JudgeSides and JudgeTarget about a unit named first by name;
// `fight` (AW57) reads the open fight's stored judgement (stay, leave, none; the scope words judged, player, helped,
// instance, fled)
bool HandleJudgeCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest);
// `playerbots aw safe <bot> <radius> [expect=<word,..>]`: the safe-point search around the bot; the words found, none,
// clear, reached
bool HandleSafeCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest);
// `playerbots aw stats`: the counters since the server started
bool HandleStatsCommand(ChatHandler* handler);
// Known danger (AW36b, INTERFACE.md §4.3): the ground at a place for a bot of this level and side, by the world data
// alone (DangerRules::JudgeGround over the layers within reach of the height). Lock-free, from any thread; a map the
// table does not cover, a cell without rows and a height no layer reaches are quiet
DangerRules::Ground GroundAt(std::uint32_t mapId, float x, float y, float z, std::uint8_t level, TeamId side,
                             DangerRules::Condition condition = DangerRules::HEALTHY);
// The facts GroundAt judges: those of the layers within reach of the height, merged
DangerRules::CellFacts GroundFactsAt(std::uint32_t mapId, float x, float y, float z, TeamId side);
// `playerbots aw danger [<player>] | <map> <x> <y> <z> <alliance|horde> <level>`: the cell, height and side, the
// layers read, the facts, both thresholds, the answer healthy and as the player is (sick, for a place), and the mean
// cost of GroundAt over DANGER_TIMED_CALLS calls. Naming a player is for game masters: it shows where that player is.
// `<bot> check [expect=<same|near|apart|close|away|path|full|dead,..>]` (scenario aw-danger) judges the place by the
// bot's picture too (DangerRules::FactsOfPicture) and, with expect=, replies a FIXTURE check line
bool HandleDangerCommand(ChatHandler* handler, std::string_view rest);
// A way's danger (AW37a, INTERFACE.md §4.5): the walk links of a route's legs (DangerRules::WalkLinksOf over the
// travel graph) judged over the published store (DangerRules::WayDanger) with the ground of its start and goal for a
// healthy bot of this side and level. Lock-free, from any thread; before the fold no link counts and only the ends do
DangerRules::DangerPart WayOf(std::span<TravelRoute::Leg const> legs, TravelRoute::Point const& start,
                              TravelRoute::Point const& goal, TeamId side, std::uint8_t level);
// AW38c (INTERFACE.md §3.6), the bot's own map thread: the way on foot that the search answers now, from the bot to the
// place, is quiet (DangerRules::QuietWay). False at the first line that fails: a store with folded links, the term on
// and the graph ready; the bot's ground quiet (one lookup, no search otherwise); one search on foot (no stone, taxi,
// transport, own flying or flight maps; the bot's record and the stuck edges); an answer of walk legs only; a quiet
// way. PerfMonitor row "awareness quiet walk", one sample per search. It knows no sick bot: the safe areas ask it
bool QuietWalk(PlayerbotAI* botAI, TravelRoute::Point const& goal);
// `playerbots aw way <bot> <map> <x> <y> <z> [expect=<clear|least|routed|safe|nosafe|quietwalk|noquietwalk,..>]`:
// the way the search answers for the bot now (its snapshot and record, as its trip would ask), WayOf and JudgeWay for
// the bot's own trip and for an order, and the answer on foot (`walk quiet|unquiet|none`, QuietWalk's; the words
// quietwalk and noquietwalk: quiet, and unquiet or none); the legs and their deadly links (yards and deadly yards) in
// Playerbots.log. With expect= a FIXTURE check line. No reply word is "refused" or "error": the scenario runner fails
// a bot on them
bool HandleWayCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest);
// The trigger `way danger` (AW37b, INTERFACE.md §4.8): the bot's held trip has a route applied that was not judged
// yet (DangerRules::WayDue). Two integer compares while no new route came; it makes no store
bool WayJudgeDue(PlayerbotAI* botAI);
// Its action: keeps the pair, then (the term on) judges the way of the trip's legs for the bot's side and level. A
// refused way writes its goal to the record (DangerRules::RECORD_WORD), the `way` row and ends the status
// (abort:danger); a least deadly one writes the row. A GM's order (`route go`: its place is named) is spared
void JudgeTripWay(PlayerbotAI* botAI);
// The trigger `leaving` (AW38b, INTERFACE.md §3.6): a rise the leaving has not judged yet, or a leaving under way. Two
// flags of the store, set by OnRise and JudgeLeave, ended by the judgement, the leaving's Done and the next death
bool LeaveDue(PlayerbotAI* botAI);
// The leaving's walk is under way: its trip's goal word is `leave` (RpgStatus::TripGoal) and AW37b's refusal spares it
bool LeaveWalks(PlayerbotAI* botAI);
// World PvP WP68: a leaving is under way, or the judgement of a rise is still to come (also one a test holds)
bool Leaves(PlayerbotAI const* botAI);
// ... and it walks away from a player: it rests to full only after that (the trigger `rest to full`)
bool WalksFromPlayer(PlayerbotAI* botAI);
// Begins the leaving of a bot that gave a place up because of a player (WorldPvp::GiveUpPlace, which ended its
// status). `fromRise` (WP61): it has just risen, and its recovery waits until the leaving is over (EndLeaving)
void BeginPlayerLeaving(PlayerbotAI* botAI, std::uint32_t mapId, float x, float y, bool fromRise);
// The leaving is over: one from a rise hands the bot to its recovery, if that still runs
void EndLeaving(PlayerbotAI* botAI);
// The leaving's place, once per walk: the nearest node of the travel graph (planar, within LEAVE_SEARCH_YARDS) that is
// LEAVE_AWAY_YARDS or more from the rise, is no transport stop and whose ground is not deadly for the bot healthy.
// Because of a player: from the place given up, and of those the best by WorldPvp::JudgeRetreat; a later walk goes as
// far again
void FindLeavePlace(PlayerbotAI* botAI);
// Its action, on the bot's first tick alive in the non-combat engine (the core casts the sickness after the rise
// hook): AwarenessRules::LeaveAtRise of the ground where the bot stands (judged for it healthy or sick), the row and
// the bot. A Leave does AwarenessRules::LeaveEffectsOf in order: the held trip's goal to the record
// (DangerRules::RECORD_WORD), the `leave` row, and for a bot that is not sick the end of its status with the outcome
// danger (RpgStatus::Start of `rest`; the trip's abort abort:danger). A sick bot's status is the sickness rule's
void JudgeLeave(PlayerbotAI* botAI);
// `playerbots aw ways <alliance|horde> <level> | all`: from each capital of the side to every hub of the zones a bot
// of that level plays, for a bot of the capital's race with the flight points the factory gives its level: the hubs
// with no safe way (each deadly link with its yards, deadly yards and deciding facts), the zones cut off (one of the
// level's own bracket with the level from which it opens) and the routes the term changed (a second pass under
// DangerRules::Unpriced); `all` asks both sides at the levels 5 to 80 in steps of 5. Synchronous on the world thread;
// every line in Playerbots.log
bool HandleWaysCommand(ChatHandler* handler, std::string_view rest);
// `playerbots aw term off|on`: the search's danger term off (a store without links) or on again; on at every start.
// A lab's switch: off writes the warning `danger term off` to Server.log
bool HandleTermCommand(ChatHandler* handler, std::string_view rest);
// The record (AW5): world log rows FightScene, FightEnemy and DeathScene, read off the picture; bots only, while the
// world log wants the type. The bot's own attack on a target it picked (AttackAction::Attack, the action's name)
void NoteAttack(PlayerbotAI* botAI, std::uint64_t targetGuid, std::string_view action);
// The walk's attack names its joiners (AU5a): the take's target and the joiners the engine would call on the current
// picture, kept as the pick keeps them for the fight that opens on the target. Called before the attack; no row
void NoteNamed(PlayerbotAI* botAI, std::uint64_t targetGuid);
// The fight tally opened a fight (the core's enter edge): FightScene and a FightEnemy for each unit in the fight
void OnFightOpen(PlayerbotAI* botAI);
// AU3d (AU.12): how much of the span from `since` to `now` (the executor's last tick, 0 = none) the bot was in a fight,
// as the fight tally opened and closed it; 0 without a tally (the bot's own combat flag then). O(1)
std::uint32_t FightedMs(PlayerbotAI* botAI, std::uint32_t since, std::uint32_t now);
// AU.26: a recovery and a rest to full are not walking time. The rest to full tells its state at each evaluation
// (NoteRestToFull); NoteRest reads it with the recovery into the bot's rest clock. O(1)
void NoteRestToFull(PlayerbotAI* botAI, bool resting);
void NoteRest(PlayerbotAI* botAI);
// A recovery or rest to full runs now and still pauses a walk (RestClock::Pauses); the time they have paused so far
// (RestClock::PausedMs)
bool RestPauses(PlayerbotAI* botAI, std::uint32_t now);
std::uint32_t RestedMs(PlayerbotAI* botAI, std::uint32_t now);
// The fight tally closed it (the leave edge): the note goes, and the worth learns from it (AW54, §3.9 part 1)
void OnFightClose(PlayerbotAI* botAI);
// At the start of an engine tick of an open fight: a FightEnemy for each unit that entered since the last tick; a
// change of the units fighting the bot, a join (AW57) or a drop (AW17: `fewer`), asks the fight judgement
void OnFightTick(PlayerbotAI* botAI);
// AW57: the scheduler saw a hit on the bot in an open fight. A count of combat references other than the last tick's
// runs OnFightTick's check (a joiner's first blow is its join, not a fall); else the fight judgement asks again once
// the bot's health fell by FIGHT_JUDGE_STEP since the last judgement. Map thread
void OnFightHurt(PlayerbotAI* botAI);
// AW57 (§3.10 part 1): the open fight's current judgement, read in constant time (asked at the open, at each change of
// the units fighting the bot and at each fall of FIGHT_JUDGE_STEP, never per tick); null outside a fight. The trigger
// `fight lost` reads it (AW17)
AwarenessRules::FightAnswer const* FightJudgement(PlayerbotAI* botAI);
// The judgement's leave not yet taken (the trigger `fight lost`, and the engine rule's hold `leaving`, CF9e): its
// verdict is leave, no flight is under way, the bot may retreat, has no client master and lives. O(1)
bool LeaveWaits(PlayerbotAI* botAI);
// AW17 (§3.10 part 4): whether a flight is under way, in constant time (the retreat's multiplier)
bool Fleeing(PlayerbotAI const* botAI);
// AS12a: the flight's two moments of its last step (the triggers `fleeing` and `fleeing in reach`); all false outside
// a flight. O(1)
AwarenessRules::FleeMoments Moments(PlayerbotAI const* botAI);
// AW17, AS11b, the take (the action `retreat`, once per fight): the chasers read and the forecast asked (AS.27); a
// flight the bot would not live through is not taken (the answer turns stay; a `Retreat refused` row). Taken: the bot
// stops its attack and its casts; its target is the nearest chaser in strike reach while there is one, set without an
// attack (AS12b, AS.36 tentative), else none; its pets and guardians with pet controls are held passive, the flight's
// entries go onto the steering layer (Source::Flight) and the fight is marked fled and judged again (`stay`, scope
// Fled); a `Retreat take` row. False: no open fight, or one fled. Cause Unfightable (the engine rule's leave, CF9e:
// attackers the bot cannot fight) is not held back by a flight this fight had, nor by the forecast
enum class FlightCause : std::uint8_t
{
    Lost,        // the fight judgement's leave
    Unfightable  // the engine rule's leave unfightable
};
bool TakeFlight(PlayerbotAI* botAI, FlightCause cause = FlightCause::Lost);
// LT1b: the bot's place onto its trail (AwarenessRules::KeepOnTrail) at each AI update of a living bot that does not
// flee, fly or ride a transport, from the first after its login (it makes the bot's store, AU12b). O(1)
void KeepTrail(PlayerbotAI* botAI);
// AW17, AS11b, the flight's step, at the update of a fleeing bot every FLIGHT_TICK_MS (AS27b; before the reaction, the
// AI's delays and its engine), a dead one too: the chasers
// read again and the forecast asked (AwarenessRules::FlightNext: died, reset, turned, ground, bound), else the entries
// renewed on a change or before they lapse; the flight orders no move of its own. An end clears the source, writes its
// `Retreat` row and gives the held stances back; `ground` gives the target back. O(the bot's combat references)
void OnFlightTick(PlayerbotAI* botAI);

// AS31: the engine's spell hook (the caster's map thread): a fleeing bot's own cast, an item by its spell, is noted
// for the flight's `Retreat tool` rows. Triggered casts and auto repeats are not the bot's choice and are left out
void OnSpellCast(Spell const* spell, Unit* caster);
// The test walk's order (AW.47; AwarenessRetreat.cpp): MovementAction::MoveTo to the point, forced, the last move's
// memory cleared so a walk that stopped short can be ordered again; false when MoveTo refused it (rooted, stunned).
// The test walk `aw walk` and the redirect take it
bool FleeWalk(PlayerbotAI* botAI, std::uint32_t mapId, float x, float y, float z);
// A bot came back to life here (the Resurrect hook; `how` is the Resurrect row's word): the Rise row (AW8), the
// return's memo cleared, the store's rise (AW9: for every bot, whether or not a row is wanted)
void OnRise(Player* bot, std::string_view how);
// A bot died, at the death's edge (AW31: the world log's OnPlayerJustDied, once per death): the row of deaths and the
// death's stamp (AW9, every death), DeathScene with the killer the kill hooks named (null: the environment, none
// named, or gone by the edge) and its entry as the row's ref
void OnDeath(Player* bot, Unit* killer, std::uint32_t killerEntry);
// The meter line of `playerbots tickperf`: reads and rebuilds since the last reset; `reset` starts a new window
std::string MeterLine(bool reset);
}  // namespace Awareness

#endif
