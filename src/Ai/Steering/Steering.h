/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_STEERING_H
#define PLAYERBOTS_STEERING_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "FightCoverRules.h"
#include "FightPlaceRules.h"
#include "FlightWayRules.h"
#include "NamedPlaceRules.h"
#include "ObjectGuid.h"
#include "Position.h"
#include "SteeringRanks.h"
#include "SteeringRules.h"
#include "ThreatWalkRules.h"

class ChatHandler;
class Multiplier;
class Player;
class Spell;
class PlayerbotAI;
class SpellInfo;
class Unit;
class WorldObject;

// The steering layer's game side (awareness-2 AS5b; INTERFACE.md §3, §5, §7, §10, §13). Sources add ranked entries
// with a lapse on the bot's map thread; while any source has entries, the layer steps on its own clock from the early
// block of PlayerbotAI::UpdateAI (BotWork::Steer): its own near picture, the rule (SteeringRules::Decide), then a bare
// straight order when the decision changes or the order under way is nearly used up. It never takes the update.
// Death, a teleport and a change of map empty the list. A bot that never steers has no store. The watch (AS16, §19.6),
// the layer's third state: a raw order that moves the bot outside a fight arms it (and makes the store); while armed
// and no source has entries, it reads the near picture every WATCH_MS and keeps which creatures have the bot's
// attention. It issues no order and refuses none.
namespace Steering
{
constexpr std::uint32_t STEP_MS = static_cast<std::uint32_t>(SteeringRules::STEP_SECONDS * 1000.0f);
constexpr float NEAR_YARDS = 50.0f;  // the near picture's radius (§3)

// A creature the walk's choice met at its last look (AS18b): its wait clock (AS.53) and its last answer, so a row comes
// only when the answer changes
struct WalkSeen
{
    std::uint64_t id = 0;
    SteeringRules::WayWait wait;
    SteeringRules::WalkAnswer last = SteeringRules::WalkAnswer::Nothing;
};

// The shift source's side of a store (AU12a, Steering.cpp): behind a pointer, so its rule's header stays out of here
struct ShiftStore;
// The stand source's (positioning VP14a)
struct StandStore;
struct HiddenStore;

// One bot's layer: the list, the rule's memory, the clock, the order under way, the last step's output and the test
// source's entries. Created at the first Set; everything in it is fixed size
struct Store
{
    Store();
    ~Store();

    SteeringRules::List list;
    SteeringRules::Memory memory;
    FlightWay flightWay;  // WP63: the way round Source::PvpFlight runs now
    std::array<SteeringRules::Unit, SteeringRules::UNITS_MAX> units{};
    std::size_t unitCount = 0;
    // AT1b: what the near fill knows of the sight of each unit of `units`, in their order (SteeringRules::SightMemo)
    std::array<SteeringRules::SightMemo, SteeringRules::UNITS_MAX> sight{};
    std::size_t sightCount = 0;
    SteeringRules::Output last;  // the last step's decision and report; Read returns its report
    bool stepped = false;
    std::uint32_t nextStepMs = 0;
    bool due = true;  // a source changed its entries: a step at the next update
    std::uint32_t mapId = 0;
    std::uint32_t instanceId = 0;
    // The order under way: the layer's own spline, known by its end
    bool ordered = false;
    std::uint8_t orderedCandidate = SteeringRules::NO_DIRECTION;
    float orderX = 0.0f;
    float orderY = 0.0f;
    float orderZ = 0.0f;
    bool stopped = false;  // the decision to stand stopped the bot once
    // The bot's counters (§13)
    std::uint32_t steps = 0;
    std::uint32_t orders = 0;
    std::uint32_t stops = 0;
    std::uint32_t carried = 0;  // steps a spell's movement carried the bot: no order and no stop given (AT.8)
    std::uint32_t groundTests = 0;
    std::uint32_t refusedLaunches = 0;
    std::uint32_t refusedRaw = 0;   // raw movement orders of the bot's AI the layer held back (Refuses)
    std::uint32_t wakes = 0;        // the layer's wakes of the AI (§9)
    std::uint32_t wokenChecks = 0;  // the AI's checks a wake of the layer brought
    bool wakeSeen = false;          // the last check seen was one of them
    // The highest rank at or above WAKE_RANK broken at the last step (NO_BREAK: none); a higher one breaking wakes
    std::uint8_t brokenHigh = 0xFF;  // NO_BREAK
    bool running = false;            // the layer took the bot over (its first step) and has not handed it back
    bool cleared = false;            // the last entries went by Clear, not by their lapse
    std::uint32_t beginMs = 0;       // when it took the bot over (the `Steer` rows' amount)
    // The wobble (AS.23): the moves of the last two steps, the directions the ground refused at the last step and at
    // this one with the yards it reached; wobbles seen and their rows (at most one a WOBBLE_ROW_GAP_MS)
    std::uint8_t moveA = SteeringRules::NO_MOVE_YET;
    std::uint8_t moveB = SteeringRules::NO_MOVE_YET;
    std::uint32_t refusedBefore = 0;
    std::uint32_t refusedNow = 0;
    std::array<float, SteeringRules::DIRECTIONS> reached{};
    std::uint32_t wobbles = 0;
    std::uint32_t wobbleRows = 0;
    std::uint32_t wobbleRowMs = 0;
    float walkedYards = 0.0f;  // the test print's reading: the way walked between steps, and the time spent moving
    std::uint32_t movingMs = 0;
    float lastX = 0.0f;
    float lastY = 0.0f;
    std::uint32_t lastStepMs = 0;
    // The test source (`aw steer`): its entries, renewed at every step until cleared, or given one lifetime
    std::array<SteeringRules::Entry, SteeringRules::LIST_MAX> testEntries{};
    std::size_t testCount = 0;
    bool testRenew = false;
    // The watch (AS16): armed, its clock, the creatures with attention at its last step (indices into units) and its
    // counters: arms, steps, the time armed summed at its steps, wakes
    bool watching = false;
    std::uint32_t nextWatchMs = 0;
    std::uint32_t lastWatchMs = 0;
    SteeringRules::AttentionList attention;
    std::uint32_t watchArms = 0;
    std::uint32_t watchSteps = 0;
    std::uint32_t watchMs = 0;
    std::uint32_t watchWakes = 0;
    // The walk source (AS18b, §19.7): the way kept at "go round" (the bot's spline from where it stood, cut at
    // WAY_YARDS), when the detour began, the creatures the choice met at its last look, and the counters: choices,
    // detours, handbacks by cause (the way clear, run dry, a fight, the net), orders again
    SteeringRules::Way kept;
    SteeringRules::WayHeights keptHeights;  // AT2a3: the kept spline's points with their heights, the band's measure
    std::uint32_t walkBeginMs = 0;
    std::array<WalkSeen, SteeringRules::UNITS_MAX> walkSeen{};
    std::size_t walkSeenCount = 0;
    std::uint32_t walkChoices = 0;
    std::uint32_t walkRounds = 0;
    std::array<std::uint32_t, 7> walkBacks{};  // by SteeringRules::WalkKeep (Renew unused)
    std::uint32_t walkAgain = 0;
    // AT61 (§3.13 rules 2 and 3): the detour round a creature the bot can take, walked as its way past was priced
    // (SteeringRules::PastAim) and on its own time; the step its still clock counted last; the creature gone round, not
    // gone round again until it is off the way the walk's choice looks along (0: none)
    SteeringRules::WalkPast past;
    std::uint32_t pastStepMs = 0;
    std::uint64_t wentRound = 0;
    // AT.31: the creature whose way past was found closed and planned again (WalkPast::again), until it is off the way
    std::uint64_t pastAgain = 0;
    // AT61b: the last order of a walk that orders a carried piece of its way, and that walk's own end (NoteWalkEnd)
    SteeringRules::WalkEnd walkEnd;
    // AU1: the creature the walk's caller walks to fight (NoteWalkGoal), while the stamp is renewed
    SteeringRules::WalkGoal walkGoal;
    // PI1: the creatures the walk's caller fights or passes by its own choice, until they are gone (NoteWalkBeside)
    SteeringRules::WalkBeside walkBeside{};
    // The walk's holds (AS18c, §19.7): the bot kept at its spot, waiting for a creature that moves or after a danger
    // until its walk takes it; the danger's stamp the walk takes (TakeBlocked); the creature chosen to attack that the
    // fight cannot open on yet (AT62, SteeringRules::KeepChosen) and the one the walk's attack call names while it
    // runs; counters: attacks, waits, dangers
    SteeringRules::WalkHold hold = SteeringRules::WalkHold::None;
    std::uint32_t holdLookMs = 0;
    std::uint32_t blockedMs = 0;
    SteeringRules::WalkChosen chosen;
    std::uint64_t walkAttack = 0;
    SteeringRules::RefusedRows walkRefused;  // AT2a: the refused attacks' rows written
    std::uint32_t walkAttacks = 0;
    std::uint32_t walkWaits = 0;
    std::uint32_t walkBlocked = 0;
    // WP67a (ThreatWalkRules.h): the players the bot keeps away from. How long they have held it up; when the near
    // picture last held one (0: none in it); whether the walk's act is about them, `kept` the long way then; their way
    // round's gain and its last step (0: none); where the walk's wait began
    SteeringRules::ThreatStop threatStop;
    std::uint32_t threatMs = 0;
    bool threatLed = false;
    SteeringRules::RoundGain roundGain;
    std::uint32_t roundMs = 0;
    SteeringRules::Point holdAt;
    // The recovery's stay (AS15, AS.56, §19.5): where the bot rested when a creature came near (the entry's point
    // while it holds), and how often the entry was set
    float recoverX = 0.0f;
    float recoverY = 0.0f;
    std::uint32_t recoverSets = 0;
    // The fight source (CF13c, PHASES-D-E.md FP1 to FP5; FightPlaceRules.h): armed from the fight's start to its end,
    // its entries computed anew at every step. The rule's memory; the bot's role, read at the start; the rows switched
    // on (FP2: a bit per FightRow; Danger from the start, the others until the selected target changes from
    // fightLatchTarget) with the reach's anchor and yards an action latched (and whether a melee reach named them);
    // whether the cast gate refuses the casts a move breaks while the bot walks to that melee reach (CF.122, the
    // step's walkFirst, set early by the grant); when a row was last refused only because
    // the bot moved (FP5); AU12b: whether the last step saw the bot's own cast, whether this one is the first after it,
    // and since when casts wait for a step between two of them (StepGoesFirst); FP3's clocks: since when a movement not
    // the layer's has the bot, when the AI's last raw move went through; the anchor's sight as last asked; the last
    // step's why for the anchor of an on reach row (FP4: the action orders the path; 0: no such step); per unit of
    // `units` whether it fights the bot or its group; counters: fights armed, steps that ran the rule
    bool fightArmed = false;
    FightPlaceRules::Memory fightMemory;
    // VP28: the enemy player a melee bot runs after, as its reach and place have it; id 0 is none
    FightPlaceRules::ChaseView chaseView;
    SteeringRules::Unit chased;
    FightPlaceRules::Role fightRole = FightPlaceRules::Role::Melee;
    std::uint8_t fightAllow = 0;
    std::uint64_t fightLatchTarget = 0;
    std::uint64_t fightAnchor = 0;
    float fightReach = 0.0f;
    bool fightMelee = false;
    bool fightWalkFirst = false;
    bool fightRefused = false;
    std::uint32_t fightRefusedMs = 0;
    bool fightSawCast = false;
    bool fightCastEnded = false;
    // AU60c: the length of the bot's last cast that a move breaks, in this fight; 0 for none yet
    std::uint32_t fightCastMs = 0;
    FightPlaceRules::CastWait fightCastWait;
    // AU60d: the step from a held or slower enemy whose `kite` rows are open: the enemy (0: none), when it began,
    // whether the bot still walks, and whether a channel has begun since
    std::uint64_t kiteEnemy = 0;
    std::uint32_t kiteFromMs = 0;
    bool kiteWalks = false;
    bool kiteChannel = false;
    // VP4: the enemy the bot keeps out of (0: none) and whether an enemy player that can hurt it is in the fight, as
    // last asked for the target then selected (BackEnemy)
    struct BackAnswer
    {
        bool asked = false;
        std::uint32_t atMs = 0;
        std::uint64_t selected = 0;
        std::uint64_t enemy = 0;
        bool playerCanHurt = false;
    };
    BackAnswer fightBack;
    // Positioning VP16: the own healer (0: none), as last picked (0 ms: not yet), and the last look at whether it would
    // lose a melee bot behind its target
    std::uint64_t ownHealer = 0;
    std::uint32_t ownHealerMs = 0;
    FightPlaceRules::HealerLook placeHealer;
    bool fightForeign = false;
    std::uint32_t fightForeignMs = 0;
    bool fightRaw = false;
    std::uint32_t fightRawMs = 0;
    std::uint64_t fightSightId = 0;
    bool fightSight = true;
    std::uint32_t fightSightMs = 0;
    FightPlaceRules::Why fightWhy = FightPlaceRules::Why::Ended;
    std::uint64_t fightWhyAnchor = 0;
    // AU60a: when the cast check last refused an interrupt of the bot's because the bot stood closer than the spell's
    // least range (FightBack's needsDistance, TOO_CLOSE_MS)
    bool fightTooClose = false;
    std::uint32_t fightTooCloseMs = 0;
    // FP3/FP4 (CF13f): the path the action ordered for Fight, known by its end while it runs (`fightPathing`: the
    // action orders it now, so its move stamps no foreign stop); the foreign move's generator when the step last
    // looked (a chase after a point gets its own 5 s); the layer's stops then (an own move that ended short with no
    // stop of the layer's was stopped by other code)
    bool fightPath = false;
    bool fightPathing = false;
    float fightPathX = 0.0f;
    float fightPathY = 0.0f;
    std::uint8_t fightForeignType = 0;
    std::uint32_t fightStopsSeen = 0;
    // FP4 (CF13f): the reach triggers' and actions' sight of a unit, one ray per unit per SIGHT_RECHECK_MS (Sees)
    struct Seen
    {
        std::uint64_t id = 0;
        std::uint32_t ms = 0;
        bool yes = true;
    };
    std::array<Seen, 2> seen{};
    std::array<bool, SteeringRules::UNITS_MAX> fightsUs{};
    std::uint32_t fightsArmed = 0;
    std::uint32_t fightSteps = 0;
    // FP6 (CF19a; CF.116, CF.117): when the last search for harmful areas ran (0: none yet), the health at the step
    // before and whether it fell since that search (sticky until the next), whether the step before left the areas out
    // for a multiplier's veto, the areas the search found; since when the escape runs (0: none), since when the bot has
    // had danger rows with its target out of reach (CF.108; 0: not now) and whether that stretch's row was written
    std::uint32_t areaSearchMs = 0;
    std::uint32_t areaHealth = 0;
    bool areaHarmed = false;
    bool areaVetoed = false;
    std::size_t areaCount = 0;
    std::array<FightPlaceRules::Area, FightPlaceRules::AREAS_MAX> areas{};
    std::uint32_t dangerFromMs = 0;
    std::uint32_t dangerWaitFromMs = 0;
    bool dangerWaitWritten = false;
    // Movement in a fight because of a creature that is not in it (AU12a, FightShiftRules.h): made at the first fight's
    // begin, so it stands while one is armed; its counters: leads begun, steps with an entry
    std::unique_ptr<ShiftStore> shift;
    std::uint32_t shiftLeads = 0;
    std::uint32_t shiftSteps = 0;
    // Where the bot stands against enemy players (positioning VP14a, FightStandRules.h): made at the first step of a
    // fight with one that the budget lets stand, freed at the fight's end. Whether the fight's last step broke its path
    // off for an area; counters: places taken, steps with an entry, steps that asked, their rays, the most of one step
    std::unique_ptr<StandStore> stand;
    // The place an owner named (positioning VP16b, HoldPlace); nullptr: none. While there is one the layer steps
    // without a fight too
    std::unique_ptr<NamedPlaceRules::Hold> place;
    // The question for a hidden place under way (positioning VP17, HiddenPlace), made at the first one
    std::unique_ptr<HiddenStore> hidden;
    bool fightPathYields = false;
    std::uint32_t standTaken = 0;
    std::uint32_t standHides = 0;
    std::uint32_t standSteps = 0;
    std::uint32_t standAsked = 0;
    std::uint32_t standRays = 0;
    std::uint32_t standRaysMost = 0;
};

// Replaces the source's entries; each ends lapseMs from now (capped at LAPSE_CAP_MS); the next step comes at the next
// update. On the bot's map thread
void Set(PlayerbotAI* botAI, Source source, SteeringRules::Entry const* entries, std::size_t count,
         std::uint32_t lapseMs);
// Removes the source's entries. The world log's `Steer` rows (AS5c): `begin <sources>` at the first step, `state
// <word>` on a change of the step's state, `end cleared|lapsed|died|moved` when it hands the bot back (amount: the ms
// since begin), and `wobble ...` (SteeringRules::WobbleText) when the moves go A, B, A
void Clear(PlayerbotAI* botAI, Source source);
// The report of the last step; nullptr for a bot that never steered
SteeringRules::Report const* Read(PlayerbotAI const* botAI);
// Whether any source has entries
bool Active(PlayerbotAI const* botAI);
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
// The creature the walk attacks (AS18c, §19.7): named only while the walk's attack call runs, which the quest
// executor's attack action reads before its status's held target; 0 otherwise
std::uint64_t AttackOnWay(PlayerbotAI const* botAI);
// Whether the walk found no way round (AS18c, danger `way_blocked`) within SteeringRules::BLOCKED_HOLD_MS: true once,
// to the walk that asks first, and the hold that kept the bot ends. A trip fails its leg, the quest executor ends its
// order `danger`, the gather walk its status with the danger outcome. PI1: `by`, where given, gets the creatures the
// walk found no way round
bool TakeBlocked(PlayerbotAI* botAI, std::vector<ObjectGuid>* by = nullptr);
// Awareness AT2a: the walk's attack found its creature refused (`decision walk refused <word>`, once per creature, word
// and minute); `why` is a literal. AT62: a creature out of sight (`los`, `sight`) stays chosen instead (`walk chosen
// no_sight`)
void NoteRefusedAttack(PlayerbotAI* botAI, Unit const* target, char const* why);
// AT61b: a walk ordered a carried piece of its way (the travel walk, GoTo's approach): the order's point and the walk's
// own end, which the walk's choice judges a creature the bot can take on (SteeringRules::OrderEndOf). After the order
// was given, on the bot's map thread
void NoteWalkEnd(PlayerbotAI* botAI, float orderX, float orderY, float endX, float endY);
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
// The two halves of it, for a move that may still come to nothing (one already under way, a wait for the last one):
// RefusesOrder asks and notes the order, NoteMade says that it is given, or that its place is still held
// (MovementAction::NoteHeldPlace). Only then has it the bot for the fight's step (FP3)
bool RefusesOrder(PlayerbotAI* botAI, Raw raw, std::string_view name = {});
void NoteMade(PlayerbotAI* botAI, Raw raw);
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
// A spell's movement carries the bot (AT.8): the engine's controlled slot is busy (a charge, an intercept, a leap, a
// jump, a knockback, a fear, a distract). The layer gives no order and no stop then, and no flight is taken
bool Carried(Player* bot);

// A recovery began (AS15, AS.56, INTERFACE.md §19.5; Awareness's store holds it): the watch arms with no move, and
// when a creature's default keep-out covers the bot now or within the horizon (SteeringRules::AnyRecoveryNear) the
// bot stands and the source Recover sets its stay. The layer renews the stay while a creature is near and the bot
// still recovers, and withdraws it otherwise. Call it before a source's Clear that would empty the list (EndFlight)
void Recover(PlayerbotAI* botAI);
// WP67a: a bot that rests to full asks this at each step of its rest, for an ordinary rest has no watch: when a player
// it keeps away from is near, the source Recover leads it off as it leads a recovery, and the rest goes on there. No
// creature moves it. A bot held up too long rests where it is (SteeringRules::HoldsUp)
void GuardRest(PlayerbotAI* botAI);
// WP67b: whether the bot goes past the players it keeps away from. `waits`: it has nothing to do but what they cover,
// so this counts against its patience as a walk they hold up does (one count over all of them, SteeringRules::HoldsUp).
// Ask it only while such a player is near
bool HeldByThreat(PlayerbotAI* botAI, bool waits);
// How far outside a unit's reach the bot's walk keeps: the margin and its pet's distance
float KeepOutYards(Player const* bot);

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
// FP4: the last step with the reach row on for `anchorId` left the approach to the action's path (Why Path or
// CannotOrder). False before such a step ran: the action waits one step
bool FightWantsPath(PlayerbotAI* botAI, std::uint64_t anchorId);
// FP4 (CF13f): the action orders that path now (`on`: its move stamps no foreign stop), or has ordered it (`moved`):
// the move it started is Fight's own while it runs to its end, so the step does not count it as another code's (FP3)
void FightPathOrdering(PlayerbotAI* botAI, bool on, bool moved = false);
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
// while the layer steps for a row only a gap between two casts can serve (FightPlaceRules::StepGoesFirst)
// VP21: round an obstacle it leaves no hold either; the bot stops for `info` once the chaser is far enough
void FightMoveRefused(PlayerbotAI* botAI, SpellInfo const* info);
// AU12b: the layer's order takes such a step now, so a new attack neither stops nor turns the bot: with its casts
// refused, a caster's filler begins its swing and stood it still for FOREIGN_STOP_MS (run 1797948566039). O(list)
bool StepsBetweenCasts(PlayerbotAI* botAI);
// CF.122: the bot walks to a melee reach it stands beyond: the cast gate refuses a spell a move breaks as while it
// moves. One bit
bool FightWalkFirst(PlayerbotAI* botAI);
// FP5's hold predicate for a spell (FightHold, CastingNow and the cast gate share it): a cast of `castMs` that a move
// breaks, or a channel that a move breaks
bool MoveBreaks(SpellInfo const* info, std::int32_t castMs);
// CF.103: the fight's own order moves the bot now, for its place or for a lead (AU12a). O(list)
bool FightMoves(PlayerbotAI* botAI);
// WP63: the flight from enemy players (FleeAttackersAction) has its entries on the layer. O(list)
bool FleesPlayers(PlayerbotAI const* botAI);
// WP63: that flight's way round, which the layer walks to its end or until the bot lost it (its AI is woken then);
// beside the flight's entries, whose homes and trail it puts on the leg under way. A clear of the source ends it
void SetFlightWay(PlayerbotAI* botAI, FlightWay const& way);
bool RunsFlightWay(PlayerbotAI const* botAI);
// That flight's ground test from any place: how far a straight walk stays on the bot's floor (GroundPast: rays on the
// mesh, no path search)
SteeringRules::GroundAnswer FlightGroundFrom(Player* bot, float x, float y, float z, float angle, float yards);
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
