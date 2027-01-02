/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_STEERINGSTORE_H
#define PLAYERBOTS_STEERINGSTORE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "BlockedWayTypes.h"
#include "BotMotionRules.h"
#include "EnemyHarmRules.h"
#include "EnemyHarmStepRules.h"
#include "FightPlaceRules.h"
#include "FlightWayRules.h"
#include "NamedPlaceRules.h"
#include "Steering.h"
#include "SteeringRules.h"
#include "ThreatWalkRules.h"
#include "WalkRules.h"
#include "WayRoundTypes.h"

// One bot's steering layer, as PlayerbotAI holds it (Steering.h has the functions that work on it)
namespace Steering
{
constexpr std::uint32_t STEP_MS = static_cast<std::uint32_t>(SteeringRules::STEP_SECONDS * 1000.0f);

// The shift source's side of a store (AU12a, Steering.cpp): behind a pointer, so its rule's header stays out of here
struct ShiftStore;
// The walk's question and its floor (AV4a, WalkWay.h), behind a pointer for the same reason
struct WayStore;
// The plan of a pull (AV7b, PullAsk.h)
struct PullStore;
// The stand source's (positioning VP14a)
struct StandStore;
struct HiddenStore;

// BE2a: the record of who wakes creatures in a dungeon fight (FightPlaceRules::TakeWakes), made at the fight's first
// look and freed at its end: where the bot was at the last look, and what moved it last
struct WakeStore
{
    FightPlaceRules::WakeMemory memory;
    SteeringRules::Point at;
    std::uint32_t sinceMs = 0;  // the first look
    std::string mover;
};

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
    // The heading of the layer's last order; whether it still runs the door's record says (BotMotion::LayerMoves)
    std::uint8_t orderedCandidate = SteeringRules::NO_DIRECTION;
    bool stopped = false;  // the decision to stand stopped the bot once
    // The bot's counters (§13)
    std::uint32_t steps = 0;
    std::uint32_t orders = 0;
    std::uint32_t curves = 0;  // orders launched as a curve (AV9b)
    std::uint32_t stops = 0;
    std::uint32_t carried = 0;  // steps a spell's movement or a jump carried the bot: no order, no stop given (AT.8)
    // The layer's own jump (jump-movement JM13b): its order's number in the controlled slot, 0 before the first one;
    // the bot's jumps launched, the directions its steps asked for one, and the arcs flown for them
    std::uint32_t jumpOrder = 0;
    std::uint32_t jumps = 0;
    std::uint32_t arcDirections = 0;
    std::uint32_t arcs = 0;
    std::uint32_t groundTests = 0;
    std::uint32_t refusedLaunches = 0;  // walks and jumps
    std::uint32_t refusedRaw = 0;       // raw movement orders of the bot's AI the layer held back (Refuses)
    std::uint32_t wakes = 0;            // the layer's wakes of the AI (§9)
    std::uint32_t wokenChecks = 0;      // the AI's checks a wake of the layer brought
    bool wakeSeen = false;              // the last check seen was one of them
    // The highest rank at or above WAKE_RANK broken at the last step (NO_BREAK: none); a higher one breaking wakes
    std::uint8_t brokenHigh = 0xFF;  // NO_BREAK
    bool running = false;            // the layer took the bot over (its first step) and has not handed it back
    bool cleared = false;            // the last entries went by Clear, not by their lapse
    std::uint32_t beginMs = 0;       // when it took the bot over (the `Steer` rows' amount)
    // The wobble (AS.23): the moves of the last two steps, the directions the ground refused at the last step and at
    // this one with the yards it reached; wobbles seen and their rows (at most one a WOBBLE_ROW_GAP_MS)
    std::uint8_t moveA = SteeringRules::NO_MOVE_YET;
    std::uint8_t moveB = SteeringRules::NO_MOVE_YET;
    SteeringRules::DirectionSet refusedBefore;
    SteeringRules::DirectionSet refusedNow;
    std::array<float, SteeringRules::CANDIDATES_MAX> reached{};
    std::uint32_t wobbles = 0;
    std::uint32_t wobbleRows = 0;
    std::uint32_t wobbleRowMs = 0;
    // Water (water-movement WM11): the steps the water rule decided, the changes between it and the land rule, and two
    // that must stay 0: steps that found the bot off the boxes after a step in water, and with another's move under way
    // while a source beside the fight's own held the bot
    std::uint32_t waterSteps = 0;
    std::uint32_t waterChanges = 0;
    std::uint32_t waterLeft = 0;
    std::uint32_t waterRaw = 0;
    bool keepsDry = false;   // WM13: the flight does not take to water (KeepDry)
    bool walkDry = false;    // WM17b: nor does the walk round, where the walk's own route does not (WalksDry)
    bool heldAlone = false;  // such a source held the bot at the step before: a move from before it is no fault
    // The commitment (AV.13): how long `steer ... keep` has the bot keep a heading (none: its skill's time, KeepsMs in
    // Steering.cpp); its quick back and forth since `begin`, the `end` row's id; how long a within of the test source
    // was broken, by its rank
    std::optional<std::uint32_t> commitMs;
    SteeringRules::QuickTurns quick;
    std::array<std::uint32_t, SteeringRules::RANKS_MAX> testBrokenMs{};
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
    // AZ20b: the watch's last step found the bot only standing; when it last looked for one that stands (0: never)
    bool standLooks = false;
    std::uint32_t standLookMs = 0;
    // The walk source (AS18b, AV4a): when it took the bot, the creatures that shut the route at its last give-up
    // (WalkBlocked), and the counters: questions, ways round
    SteeringRules::WayHeights keptHeights;  // the kept spline's points with their heights, for the scene
    std::uint32_t walkBeginMs = 0;
    std::array<BlockedWay::Spot, SteeringRules::UNITS_MAX> walkShut{};
    std::size_t walkShutCount = 0;
    std::uint32_t walkChoices = 0;
    std::uint32_t walkRounds = 0;
    // AT61b: the last order of a walk that orders a carried piece of its way, and that walk's own end (NoteWalkEnd)
    SteeringRules::WalkEnd walkEnd;
    // AU1: the creature the walk's caller walks to fight (NoteWalkGoal), while the stamp is renewed
    SteeringRules::WalkGoal walkGoal;
    // PI1: the creatures the walk's caller fights or passes by its own choice, until they are gone (NoteWalkBeside)
    SteeringRules::WalkBeside walkBeside{};
    // The walk's holds (AS18c, §19.7): the bot kept at its spot, waiting for a creature that moves or after a danger
    // until its walk takes it; the danger's stamp the walk takes (WalkBlocked); the creature chosen to attack that the
    // fight cannot open on yet (AT62, SteeringRules::KeepChosen) and the one the walk's attack call names while it
    // runs; counters: attacks, waits, dangers
    SteeringRules::WalkHold hold = SteeringRules::WalkHold::None;
    std::uint32_t holdLookMs = 0;
    std::uint32_t blockedMs = 0;
    // The order the walk source took over; the last one whose walk keeps a record (HearsBlocked); who reads the
    // give-up (EndTurn), whose number is `walkBlocked`
    WalkRules::Order walkOrder;
    WalkRules::Order heardOrder;
    SteeringRules::GiveUpReader blockedReader = SteeringRules::GiveUpReader::None;
    SteeringRules::ForgottenWalk forgotten;  // the last walk nobody heard (SteeringRules::LetsGo)
    // Planner PQ9: when the walk last attacked a creature for its way (0: never) and where that walk went (WayHeldOf)
    std::uint32_t foughtMs = 0;
    WayRoundRules::Spot foughtEnd;
    SteeringRules::WalkChosen chosen;
    std::uint64_t walkAttack = 0;
    SteeringRules::RefusedRows walkRefused;  // AT2a: the refused attacks' rows written
    std::uint32_t walkAttacks = 0;
    std::uint32_t walkWaits = 0;
    std::uint32_t walkBlocked = 0;
    // WP67a (ThreatWalkRules.h): the players the bot keeps away from. How long they have held it up; when the near
    // picture last held one (0: none in it); whether the walk's answer is about them (WalkChoiceRules::Why::Threat);
    // where the wait for one began; the way it walked when a way round one began, on to its trip's next waypoints, and
    // when it last went round one (GoneRound)
    SteeringRules::ThreatStop threatStop;
    std::uint32_t threatMs = 0;
    bool threatLed = false;
    SteeringRules::Point holdAt;
    SteeringRules::Way kept;
    std::uint32_t roundMs = 0;
    // AV.52: those players as the look gave them last; one the walk's way round led out of the look stays a while
    // (KeepOutOfLook)
    std::array<SteeringRules::ThreatSeen, SteeringRules::THREATS_KNOWN_MAX> threatsSeen{};
    std::size_t threatsSeenCount = 0;
    // The recovery's stay (AS15, AS.56, §19.5): where the bot rested when a creature came near (the entry's point
    // while it holds), and how often the entry was set
    float recoverX = 0.0f;
    float recoverY = 0.0f;
    std::uint32_t recoverSets = 0;
    // AZ20b: the creature the stay leads a bot off that only stood; 0: the stay is a recovery's or a rest's. It stays
    // after the stay's end, until the next one (SteeringRules::StrongNear's `known`)
    std::uint64_t standCause = 0;
    bool standAside = false;  // ... and the ground stopped it: it goes aside (SteeringRules::StrongSpot)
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
    FightPlaceRules::SlowFlight slowFlight;  // AX20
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
    // FP3: whose move has the bot as the fight's step, or a named place's, last looked
    BotMotionRules::FightLook moves;
    std::uint64_t fightSightId = 0;
    bool fightSight = true;
    std::uint32_t fightSightMs = 0;
    FightPlaceRules::Why fightWhy = FightPlaceRules::Why::Ended;
    std::uint64_t fightWhyAnchor = 0;
    // AX16: the rows' bits: on at the last step and since, and held by an entry of that step
    std::uint8_t fightStepped = 0;
    std::uint8_t fightHeld = 0;
    // AX5: the why last written as a `Steer fight` row (none since the source armed)
    std::optional<FightPlaceRules::Why> fightToldWhy;
    // AU60a: when the cast check last refused an interrupt of the bot's because the bot stood closer than the spell's
    // least range (FightBack's needsDistance, TOO_CLOSE_MS)
    bool fightTooClose = false;
    std::uint32_t fightTooCloseMs = 0;
    // FP4 (CF13f): the action orders Fight's path now, so its move is no other code's
    bool fightPathing = false;
    // AX16: the path leads to the place's or the back row's point; when such a point was last sought (0: never)
    bool fightRowPath = false;
    std::uint32_t fightRowWayMs = 0;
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
    // AZ9: the enemies near the bot that harm those around them, searched on their own clock (harmSearchMs, 0: not yet)
    // and refreshed at every step
    std::uint32_t harmSearchMs = 0;
    EnemyHarmRules::Harms harms;
    EnemyHarmRules::StepMemory harmMemory;
    // The areas in the fight step's facts: those on the ground (`areas`) and the harms the bot keeps out of; none while
    // a multiplier vetoes "avoid aoe". Which kind of harm the bot stands in and stays in (Ground: none)
    std::size_t factCount = 0;
    std::array<FightPlaceRules::Area, FightPlaceRules::AREAS_MAX> facts{};
    FightPlaceRules::AreaSource harmStays = FightPlaceRules::AreaSource::Ground;
    // Movement in a fight because of a creature that is not in it (AU12a, FightShiftRules.h): made at the first fight's
    // begin, so it stands while one is armed; its counters: leads begun, steps with an entry
    std::unique_ptr<ShiftStore> shift;
    std::unique_ptr<WakeStore> wakeWatch;
    std::uint32_t shiftLeads = 0;
    std::uint32_t shiftSteps = 0;
    // AV4a: freed at the walk's end; a death, a teleport and a change of map end it too
    std::unique_ptr<WayStore> way;
    // AV7b: a pull's plan with its budget; when the near picture was made, and when the walk last asked its way
    // (GameTime)
    std::unique_ptr<PullStore> pull;
    std::uint32_t nearMs = 0;
    bool wayAsked = false;
    std::uint32_t wayAskedMs = 0;
    // The walk's answer now (WalkChoiceRules::WordOf; null: none) and its creature; the time its source held the bot
    char const* walkWord = nullptr;
    std::uint64_t walkCreature = 0;
    std::uint32_t walkHeldMs = 0;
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
}  // namespace Steering

#endif
