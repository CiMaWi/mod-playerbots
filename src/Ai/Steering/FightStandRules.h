/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FIGHTSTANDRULES_H
#define _PLAYERBOT_FIGHTSTANDRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include "FightCircleRules.h"
#include "FightCoverRules.h"
#include "FightPlaceRules.h"
#include "FreeFeetRules.h"
#include "SteeringRanks.h"
#include "SteeringRules.h"

// Where a bot stands against enemy players, and why (positioning INTERFACE.md §1, VP13): the facts of one step and a
// small state in, the stance and at most one entry out. Open: no entry. Near: within reach of a place with its anchor
// in sight and an exit close by. Behind: out of one caster's sight until its cast is over. Circle: round an obstacle,
// away from a melee player that is after the bot (§1.18; its geometry is FightCircleRules'). StepOut: a healer goes to
// where its control reaches an enemy, casts it and goes back (§1.20). Feet: an attacked bot that has no cast to stand
// for walks, a few yards at a time (pvp-2 3.2; which way is FreeFeetRules'). A pure function of the facts, the state
// and the time, called at the layer's step after Fight's. Game-free, std only, no allocation. Proven by
// tests/fight-stand-selftest.cpp against the interface's invariants 1 to 12 and 15.
//
// Choices the interface leaves open:
// - The entry's point is the place. The caller puts Aim's corner there (§1.4) and the row's rank: StandHide for Behind,
//   StandNear else. Until it does, the entry has the lowest rank.
// - A place that ended `Failed`, `Shut` or `Kites` is out for PLACE_HOLD_MS, for `here` and `best` alike: the search's
//   answer may be older than the end. All of them are kept, not the last alone, else two bad places take turns; with no
//   room for one more, no place is taken. `Kites` counts: beside an enemy that casts, FightBack's row is on and the
//   place's ground is not shut, so the bot would walk in and out.
// - A named place (VP16b) is never left for good while its owner wants it: a back step or a walk that breaks in on it
//   makes it quiet for PLACE_HOLD_MS, where a place of the bot's own would end. A stand that no longer serves is
//   replaced by another within the radius, or by the way to the place itself (Why::Returns).
// - A cast is known by when its bar began, so it is recognised whenever it was last looked at. The casts of CASTS_KEPT
//   casters are kept: with one alone, two casters would be answered in turns.
// - While a hide's new place is searched, its entry stays, but none leads into shut ground.
// - Where the bot stands is taken only when `best` is no gain: else the hold's end would move it a second time.
// - Near begun beside a movement or a heal that goes first would give no entry: it does not begin then.
// - Two walks that break in on Near's within PLACE_HOLD_MS end its place as `Failed`: the place is in sight of the
//   anchor, but the way to it was not after all, so Fight's path and Near would take turns.
// - `Moved` allows the walk the place was chosen with and a cell: the walk is counted from the bot's cell, not from its
//   feet; for a place held also what the bot may have moved since the search, for a way round leads away at first. A
//   named place knows no `Moved`: the fight's reach leads away from it, and it brings the bot back.
// - A bot that keeps off enemies (Facts::keepsOff) takes a place without an exit too, and is well where it stands only
//   out of their range. After each walk it rests in proportion to it (OFF_WALK_SHARE): enemies move more than it can.
namespace FightStandRules
{
using FightCoverRules::Place;
using SteeringRules::Entry;
using SteeringRules::Point;

// Tuning values (INTERFACE.md §1.13)
constexpr std::uint32_t LONG_CAST_MS = 1500;
constexpr std::uint32_t PUSHBACK_MS = 1000;
constexpr std::uint32_t OVER_SLACK_MS = 100;  // a cast seen to end is the same one only without any setback
constexpr std::uint32_t EDGE_MARGIN_MS = 400;
constexpr std::uint32_t ARRIVE_SLACK_MS = 150;
constexpr std::uint32_t HIDE_MAX_MS = 4000;
constexpr std::uint32_t NOTICE_MIN_MS = 250;  // a person's quickest answer to a bar
constexpr std::uint32_t BAR_LOOK_MS = 200;    // a caster not in sight yet is looked for again after this ...
constexpr std::size_t BAR_LOOKS = 2;          // ... and at most so many in a step, a ray each
constexpr std::size_t BARS_MAX = 16;
constexpr std::uint32_t AWAY_MAX_MS = 4000;  // a patient unseen this long after a hide is unseen for another reason
constexpr std::uint32_t PLACE_HOLD_MS = 4000;
constexpr std::uint32_t ORDER_REST_MS = 2000;
constexpr float HIDE_RADIUS = 0.5f;  // half a cell: a bot that began a yard beside its place would rest there in sight
constexpr float NEAR_RADIUS = 0.5f;
constexpr float NEAR_BUDGET_YARDS = 6.0f;  // the exit budget: an exit within this walk is near enough
constexpr float HEAL_MANA_PCT = 30.0f;     // with less mana no member needs this healer
constexpr float NEAR_GAIN_YARDS = 3.0f;
constexpr float REACH_SPARE_YARDS = 2.0f;  // a place is chosen this far within the reach, held to the whole of it
constexpr float LEAST_SPARE_YARDS = 1.0f;  // ... and this far outside a hunter's least range
constexpr float HEALER_YARDS = 60.0f;      // the own healer is looked for this far
constexpr float HEALER_COST_YARDS = 4.0f;  // what a place costs more that the own healer does not see or reach
static_assert(HEALER_COST_YARDS > NEAR_GAIN_YARDS, "else no bot moves for its healer");
constexpr float SIDE_COST_YARDS = 4.0f;  // ... and for each side of its anchor it does not see (Keys::wide)
static_assert(SIDE_COST_YARDS > NEAR_GAIN_YARDS, "else no bot moves for a wider sight");
constexpr float MOVED_YARDS = 8.0f;
constexpr float SAME_PLACE_YARDS = 0.5f;  // half a cell: nearer than that it is the same place
constexpr float MAIN_NEARER_YARDS = 5.0f;
constexpr float MAIN_YARDS = 45.0f;
constexpr float PATIENT_YARDS = 40.0f;
constexpr float PATIENT_LINE_PCT = 80.0f;  // a member under it keeps the healer from hiding (`needed`)
constexpr float HEAL_FIRST_PCT = 50.0f;    // ... and one under this from a walk to near cover (`healsFirst`)
constexpr std::uint32_t CIRCLE_MS = 3000;
constexpr std::uint32_t CIRCLE_GAP_MS = 1000;  // a watch not fed for this long begins anew
constexpr float CIRCLE_SHRINK_YARDS = 2.0f;
constexpr std::uint32_t CIRCLE_WAIT_MS = 4000;  // [E] so long a bot waits for a circler to come out ...
constexpr std::uint32_t CIRCLE_REST_MS = 5000;  // [E] ... and so long it then follows before a chase is judged anew
constexpr std::uint32_t LET_GO_MS = 6000;       // a circler left for another target is out for the choice this long
// A walk longer than STAND_WALK_YARDS (the far keys; without one none of this runs)
constexpr float FAR_YARDS = 14.0f;
constexpr float FARTHER_YARDS = 20.0f;
constexpr float FARTHEST_YARDS = 28.0f;
constexpr float FAR_HEAL_YARDS = 20.0f;      // from here on the walk needs everybody over PATIENT_LINE_PCT (HealLine)
constexpr std::uint32_t FAR_REST_MS = 8000;  // no other long walk for so long after one that came to nothing
constexpr std::uint8_t BARE_LOOKS = 2;       // so many looks in a row at a seen exit end the walk to its place
// Keeping off enemies (§1.19): without a far key a place may lie so far; the reach it is chosen within spares more, for
// it lies on the patient's far side; and no more than this share of the time goes into the walks
constexpr float OFF_WALK_YARDS = 20.0f;
constexpr float OFF_SPARE_YARDS = 5.0f;
constexpr float OFF_WALK_SHARE = 0.15f;
// A ranged damage dealer keeps off only while it could do no damage anyway (Keys::keepOffIdle, §1.21)
constexpr float IDLE_LOW_PCT = 35.0f;            // [E] under this a cast at it is worth more than its own
constexpr std::uint32_t IDLE_LINGER_MS = 1000;   // [E] at its place it stays so long: another lock may follow
constexpr float IDLE_HEALER_COST_YARDS = 40.0f;  // more than the enemies' nearness can cost: its healer goes first
// A place an owner named (§1.11, VP16b)
constexpr float NAMED_WALK_YARDS = FAR_YARDS;  // its stand may lie so far from where the bot is
constexpr float NAMED_SPARE_YARDS = 1.0f;      // ... and is chosen this far within the radius: the bot rests beside it
constexpr float NAMED_LEFT_YARDS = 3.0f;       // this far off its stand the bot has left it, and arrives anew
constexpr float WATCH_COST_YARDS = 20.0f;      // what a stand costs more that does not see the approach
static_assert(WATCH_COST_YARDS > FightCoverRules::EXIT_WEIGHT * (FightCoverRules::EXIT_FAR_YARDS - NEAR_BUDGET_YARDS) +
                                     FightCoverRules::WALK_WEIGHT * NAMED_WALK_YARDS + NEAR_GAIN_YARDS,
              "else an exit is worth more than the approach");
constexpr std::size_t CASTS_KEPT = 8;
constexpr std::size_t LEFT_KEPT = 4;
// Circle (§1.18)
constexpr float ENTER_YARDS = 8.0f;       // [E] the ring may lie this far from the bot
constexpr float LEAD_SHARE = 0.25f;       // the chaser is at least this share of the way round from the bot ...
constexpr float OPEN_LEAD_YARDS = 12.0f;  // ... or, in sight, so much farther from it than the ring is
constexpr float LEFT_RING_YARDS = 6.0f;   // [E] a bot this far beside its ring was carried off
constexpr std::uint32_t KNOWN_MS = 2000;  // [E] a chaser unseen for longer begins nothing
constexpr std::uint32_t OTHER_MS = 600;   // [E] it has selected another for so long: it is after that one
constexpr std::uint32_t SWING_MS = 1500;  // [E] a chaser that stays in its reach counts as a strike this often
constexpr std::uint32_t STRIKES_MAX = 2;
constexpr std::uint32_t CIRCLE_MAX_MS = 20000;
constexpr std::uint32_t AGAIN_MS = 8000;  // [E] no other circle for so long after one
// StepOut (§1.20); it begins with every member over PATIENT_LINE_PCT ...
constexpr float OUT_NEEDED_PCT = 55.0f;       // [E] ... and ends with one under this: the cast takes 1.5 s
constexpr float OUT_WALK_YARDS = 6.0f;        // [E] the walk to the point at most (14 yd gained nothing)
constexpr float OUT_SPARE_YARDS = 3.0f;       // [E] the point lies this far within the control's reach ...
constexpr float OUT_THERE_YARDS = 1.0f;       // ... and the bot stands for the cast from this far within it on
constexpr std::uint32_t OUT_MAX_MS = 5000;    // [E] so long it waits for its control to go out
constexpr std::uint32_t OUT_REST_MS = 8000;   // [E] no other step out for so long after one
constexpr std::uint32_t OUT_KNOWN_MS = 2000;  // [E] an enemy unseen by the bot and its patient for longer is none
static_assert(OUT_SPARE_YARDS > OUT_THERE_YARDS + NEAR_RADIUS, "else the bot rests at its point and is not there");
static_assert(OUT_WALK_YARDS <= FightCoverRules::SEARCH_WALK_YARDS, "else no floor holds the walk");
static_assert(OUT_WALK_YARDS / FightPlaceRules::RUN_SPEED * 1000.0f < OUT_MAX_MS / 2, "else no time for the cast");
// The same for the hold of a set-up (SetupRules.h, whose Numbers::healerWalk ends at the control's reach): straight
// there by the navmesh, and nobody asks how the mate is, the set-up has
constexpr float HOLD_WALK_YARDS = 25.0f;     // [E] with the spare yards and a little way round
constexpr std::uint32_t HOLD_MAX_MS = 8000;  // [E]
static_assert(HOLD_WALK_YARDS / FightPlaceRules::RUN_SPEED * 1000.0f < HOLD_MAX_MS / 2, "else no time for the cast");

// The selftest's wrong rules; outside its build Wrong is false at compile time
enum class Mutant : std::uint8_t
{
    None,
    StaysInDanger,     // 1: a place in shut ground is kept
    HideBreaksCast,    // 2: an own cast is stopped whether the caller allows it or not
    StandsAlone,       // 3: Near also without an enemy player
    IgnoresOrder,      // 4: an order ends nothing
    NoHold,            // 5: no hold and no gain
    TakesFailed,       // 5: a failed place is taken again at once
    KeepsLastFailed,   // 5: only the last failed place is out
    TakesTurns,        // 5: Near and the fight's path take turns for good
    KitesReturn,       // 5: the place a back step ended is taken again at once
    AsksTwice,         // 6: an answered cast is asked again
    KeepsOneCast,      // 6: only the last cast looked at is remembered
    HidesLate,         // 7: a hide begins though the edge is too far for what is left
    HidesAtOnce,       // 7: a hide begins as soon as the cast is noticed
    HidesFromPatient,  // 8: `needed` keeps nobody from hiding
    HidesFromAll,      // 9: every cast is worth hiding from
    HidesForever,      // 10: no HIDE_MAX_MS
    NearPulls,         // 11: Near has its entry whatever goes first
    NearShy,           // 11: every patient under the line keeps the bot from near cover
    NearStopsReach,    // 12: Near stops the reach
    FirstFoe,          // 15: the main enemy is the first of the list
    ForgetsLeast,      // VP15: a hunter's place may lie within its least range
    OneBudget,         // VP15: the healers' key turns on the ranged bots too
    NearestHealer,     // VP16: the own healer changes with every step of two healers
    RestsInSight,      // VP17: a hide rests a yard from its place, short of the edge too
    HidesUnseen,       // VP17: a bar counts whether the bot saw its caster or not
    HidesAtOthers,     // VP17: ... and whoever its caster has selected
    NoticesAtOnce,     // VP17: a bar is noticed in the step it is first seen
    RecastIsSame,      // VP17: a bar begun anew after a stop is the old one
    HidesMelee,        // VP17: the key makes every role hide
    LeavesPatient,     // FAR: a long walk asks for no more health than a short one
    LeftStraight,      // FAR: what is left of a long way is measured straight to its end, not round its corners
    WalksToBare,       // FAR: the walk goes on though its place has no exit any more
    WalksIntoEnemy,    // FAR: ... or an enemy stands there
    WalksAgain,        // FAR: a long walk begins at once after one that came to nothing
    WalksForever,      // FAR: a long walk has no end in time
    HoldsFromStart,    // FAR: the hold of a place runs while the bot is on its long way there
    GainOverCover,     // FAR: a long walk to the only exit needs the gain too
    ChasesOn,          // VP19: a circler is never let go
    LimitsUnasked,     // VP19: the healer's key makes a melee bot let go
    LeavesOrdered,     // VP19: a target somebody ordered is let go too
    TrailsUnseen,      // VP19: a place counts whether the healer saw the bot there or not
    TrustsHealer,      // VP19: a place counts though the healer no longer sees it
    WaitsForever,      // VP19: the wait for a circler has no end
    DetourCircles,     // VP19: a way round a wall counts as a circle though it gets shorter
    ForgetsLetGo,      // VP19: a circler left for another target counts again at once
    LimitsHeld,        // VP19: a bot that is held or carried off lets go too
    BlamesCover,       // WORDS: a bot without a caster to leave says that there is no cover
    HidesTheWalk,      // WORDS: ... and one that waits for a long walk
    CirclesSlowed,     // CIRCLE: a slowed chaser is circled too
    CirclesNeeded,     // CIRCLE: ... and one while a heal goes first
    CirclesNear,       // CIRCLE: `circle` begins with any lead, as `circleall`
    CirclesStruck,     // CIRCLE: strikes end nothing
    CirclesForever,    // CIRCLE: nor does CIRCLE_MAX_MS
    CirclesAgain,      // CIRCLE: a circle begins at once after another
    CirclesUnlooked,   // CIRCLE: ... and one begins in a step that did not look for the chaser
    CirclesOn,         // CIRCLE: ... and goes on though its chaser went after another
    OffForAll,         // OFF: the healers' key makes the ranged bots keep off too
    OffNeedsCover,     // OFF: a place without an exit is none
    OffRunsOn,         // OFF: a walk follows the one before at once
    OffRestsNear,      // OFF: the bot is well where it stands whoever is near
    OffFromTarget,     // OFF: a ranged bot keeps off its own target too
    IdleForAll,        // OFF: the idle dealers' key makes the healers keep off too
    IdleBesideFree,    // OFF: a dealer is idle though one enemy can be hit
    IdleUnhurt,        // OFF: ... and before a cast at it whatever its health
    IdleUnnoticed,     // OFF: ... that it has not noticed yet
    IdleWalksLate,     // OFF: a walk begins though the time left does not cover it
    IdleFlickers,      // OFF: it leaves its place in the step in which its lock ends
    IdleWalksOn,       // OFF: ... or walks on to it after that
    IdleLeavesHealer,  // OFF: it takes a place its own healer does not see or reach
    OutForAll,         // OUT: the healers' key makes the ranged bots step out too
    OutLeavesPatient,  // OUT: a step out begins with a member under the line
    OutIntoCast,       // OUT: ... with a cast to hide from coming
    OutUnderBlade,     // OUT: ... beside a back step
    OutWhileBusy,      // OUT: ... in an own cast or another walk
    OutInSight,        // OUT: ... though the control goes out from where the bot stands
    OutFar,            // OUT: ... for any walk
    OutAgain,          // OUT: ... at once after another
    OutStays,          // OUT: it goes on after its control
    OutForgetsWish,    // OUT: ... without a wish, or for another enemy
    OutPastPatient,    // OUT: ... with a member under the line
    OutSoonNeeded,     // OUT: it ends for a member hardly hurt
    OutStaysInCast,    // OUT: ... in a cast to hide from
    OutStaysStruck,    // OUT: ... beside a back step
    OutForever,        // OUT: ... for any time
    OutToBare,         // OUT: ... to a point that no longer serves
    OutInDanger,       // OUT: ... that lies in shut ground
    OutCarried,        // OUT: ... though the bot was carried off
    OutRunsOn,         // OUT: the bot does not stand when the control reaches
    OutForgetsHome,    // OUT: the place it left is not taken again
    NamedAnywhere,     // HOLD: the bot is well wherever it stands
    NamedStaysAway,    // HOLD: it goes back only to a stand in reach of the search
    NamedRests,        // HOLD: ... nor while as many places are left as the state keeps
    NamedKites,        // HOLD: a back step ends the place
    NamedTakesTurns,   // HOLD: the walks that break in on it and the way back take turns
    NamedBreaksCast,   // HOLD: the way back goes before a cast or a rest outside a fight
    NamedHidesOff,     // HOLD: a hide leads out of its radius or its sight
    NamedStepsOff,     // HOLD: ... a step out for a control
    NamedCircles,      // HOLD: ... a circle
    NamedChases,       // HOLD: ... the place of the melee limit
    NamedSettles       // HOLD: on its way to the place itself it takes no stand
};

#ifdef FIGHT_STAND_RULES_MUTANTS
inline Mutant mutant = Mutant::None;
inline bool Wrong(Mutant which) { return mutant == which; }
#else
constexpr bool Wrong(Mutant) { return false; }
#endif

enum class Stance : std::uint8_t
{
    Open,
    Near,
    Behind,
    Circle,
    StepOut,
    Feet,
    Count
};

// What the anchor is. Spot and Mate are places an owner named (§1.11)
enum class Watched : std::uint8_t
{
    None,
    Patient,
    Target,
    Healer,
    Mate,
    Spot,
    Count
};

enum class Why : std::uint8_t
{
    None,
    // Open
    NoEnemy,    // no enemy player
    Off,        // the budget is 0
    NoAnchor,   // nothing to watch
    NoShooter,  // no caster or shooter to leave
    NoCover,    // no place is better
    Rest,       // an order, the fight's own walk or a heal has the bot, or a place is too far for now
    // Near
    Here,     // the bot stood well
    Better,   // a better place
    Failed,   // the old one failed
    Named,    // an owner named it
    Apart,    // farther from the enemies: the distance alone was worth the walk
    Circler,  // the melee limit
    // Behind
    Cast,     // from a long cast
    Control,  // from a cast that takes control
    // Circle
    Chaser,  // before the chaser is in its strike reach
    Reach,   // the chaser was in it already (Keys::circleAll)
    // StepOut
    OutOfReach,  // the enemy is too far off for the control
    OutOfSight,  // ... or only out of sight
    Back,        // Near: at the place the bot stepped out of
    Returns,     // Near: no stand is known: to the place its owner named
    Shot,        // Feet: attacked from afar; Chaser and Reach as for Circle
    Bar,         // Open: the walk on free feet has stopped for a cast that waits
    Count
};

enum class End : std::uint8_t
{
    None,
    // Behind
    Broken,  // the cast ended with the bot out of the caster's sight
    Landed,  // ... in it
    Needed,  // the anchor needs the bot
    Long,    // HIDE_MAX_MS; a circler: CIRCLE_WAIT_MS
    Seen,    // the place is in sight again, no other fits
    // Both
    Shut,   // an area or a creature lies on the place
    Moved,  // the bot was carried off
    // Near
    Lost,    // the anchor is gone
    Better,  // a better place; a circler: its target is in sight again
    Failed,  // it no longer sees its anchor or is out of reach
    Hides,   // Behind begins
    Kites,   // a kiting step begins
    // Both
    Order,
    Fight,  // the fight, the bot, or the last enemy player's part in it is over
    // Circle: its chaser ...
    Slowed,  // is slower than the bot: the back step's case
    Held,    // cannot move
    Gone,    // is dead or no longer perceived
    Other,   // is after another
    Struck,  // had the bot in its reach STRIKES_MAX times
    Crowd,   // has another melee player beside it
    Steps,   // Near: StepOut begins
    Went,    // StepOut: a control went off
    // Feet; also Needed, Kites, Moved, and Held: the bot itself cannot move
    Reached,  // the bot is at its place, the next one follows
    Bar,      // a cast waits
    Spoiled,  // the place is shut, out of reach or sight, behind a melee enemy's reach, or the bot does not get there
    Calm,     // nobody attacks it any more
    Yields,   // another owner has its feet, or the walk is off
    Walks,    // Near: Feet begins
    Count
};

// Why the bot does not hide from a cast
enum class Stay : std::uint8_t
{
    None,
    Channel,
    NoCover,
    Far,   // the whole cast is shorter than the walk
    Late,  // what is left of it is
    OwnCast,
    Needed,
    Held,
    Off,
    Count
};

// An enemy player's cast the bot can see and that is aimed at it (§1.5); caster 0: none
struct Cast
{
    std::uint64_t caster = 0;
    std::uint32_t spell = 0;
    std::uint32_t totalMs = 0;
    std::uint32_t leftMs = 0;
    bool channel = false;
    bool control = false;
    bool needsSight = true;   // false: the spell ignores sight
    std::uint32_t dueMs = 0;  // when the bot has noticed it; the caller's
};

// The facts of a step out for a control (§1.20)
struct Out
{
    std::uint64_t target = 0;  // the enemy of the wish, known to the bot; 0: none
    std::uint32_t spell = 0;
    bool inReach = false;
    bool there = false;            // in reach and in sight from where the bot stands: the control goes out from here
    FightCoverRules::Place place;  // the nearest point for it, when a look has just found one
    bool fails = false;            // the held point no longer serves
    bool shut = false;             // ... or lies in shut ground
    bool keeps = true;             // `place` lies within the named place's radius and sight; without one: true
    bool cast = false;             // a control of the bot's went off since the stance began
};

struct Facts
{
    std::uint32_t nowMs = 0;
    bool steers = false;  // alive, in a fight or with a named place, no flight, no test's entry, the layer can order
    bool enemyPlayer = false;  // FightPlaceRules::PlayerCanHurt of one in the fight, or a guard (§1.11)
    bool ordered = false;      // an order came since the last step, its move still runs, or "stay" is on
    bool walksElse = false;    // a foreign movement has the bot, Fight's why is a path, or VP2's edge is on
    bool backSteps = false;  // a back step is under way (memory.back.yards), or FightBack's row is broken. Not the row
                             // alone: it is on whenever the target is not after the bot
    bool canMove = true;
    bool carried = false;
    FightPlaceRules::Role role = FightPlaceRules::Role::Healer;
    Point at;
    float speed = 0.0f;
    bool casting = false;
    std::uint32_t ownLeftMs = 0;
    bool mayBreakOwn = false;  // the caller says that the own cast is worth less
    // The keys (§1.13)
    float budget = 0.0f;      // the exit budget of its role; 0: no Near; EXIT_FAR_YARDS: cover counts for nothing
    bool keepsOff = false;    // its key is on and the search was given an enemy to keep off (Wish::threats)
    bool idle = false;        // ... only for as long as it can do no damage (Idles); a place its healer sees and ...
    float idleWalk = 0.0f;    // ... the walk that is worth the time left (IdleWalk)
    bool hereServes = false;  // ... and it sees its anchor from where it stands, within the bounds of a new place
    // A named place (Watched::Spot)
    bool inRange = true;  // the bot is within its radius
    bool busy = false;    // outside a fight it casts or sits, or it is too far off to go back by itself
    Place spot;           // the place itself; not found: it lies in shut ground
    float gain = NEAR_GAIN_YARDS;
    float walk = FightCoverRules::STAND_WALK_YARDS;  // how far a stand may lie (WalkOf)
    bool mayHide = false;
    // Near
    Watched watched = Watched::None;
    std::uint64_t anchorId = 0;
    // A healer's: a member within its heal reach, the anchor or another, is under PATIENT_LINE_PCT, and it has the
    // mana: it does not hide. In a fight that is most of the time, and near cover it heals as well, for the place sees
    // the patient. So only a member under HEAL_FIRST_PCT makes Near wait: there the walk would cost the heal that
    // counts
    bool needed = false;
    bool healsFirst = false;
    float lowestPct = 100.0f;  // the health `needed` was judged by
    std::uint64_t mainEnemy = 0;
    bool searched = false;  // `here` and `best` are of the present anchor and main enemy
    FightCoverRules::Stand here;
    FightCoverRules::Stand best;
    // The held place, Near's or Behind's. `shut` counts in every step (it needs no ray), the other two when asked
    bool heldShut = false;
    bool heldAsked = false;  // looked at in this step (CHECK_MS)
    bool heldFails = false;  // it no longer sees the anchor, or lies out of reach or too near
    FightCoverRules::Stand held;
    // Of a held place the bot is on a long way to: an enemy's ground lies on it, in every step; the main enemy sees the
    // exit it was chosen for, when exitAsked
    bool heldEnemy = false;
    bool exitAsked = false;
    bool exitBare = false;
    // Behind
    Cast cast;
    bool exitKnown = false;  // the search for this caster is done; false again from the step on that finds the held
                             // place seen or shut or the bot carried, until the new sweep is done
    Place exit;
    bool exitKeeps = true;   // it lies within the named place's radius and sight; without one: true
    bool placeSeen = false;  // the caster's ray to the held place is free
    bool castEnded = false;  // the cast hidden from is over ...
    bool sawBot = false;     // ... and the caster had the bot in sight then
    // The melee limit (§1.10)
    bool circled = false;
    bool waited = false;  // it has waited long enough for the circler: after it
    Place healerSaw;      // the last place where the own healer had the bot in sight; not found without a healer
    // Circle (§1.18)
    bool mayCircle = false;
    bool circlesAll = false;                       // also with the chaser in its strike reach, and with any lead
    float ownPct = 100.0f;                         // the bot's own health
    FightCircleRules::Ring const* ring = nullptr;  // the nearest one, or the one the bot goes round; none
    bool ringClear = false;                        // the bot walks straight to it; asked only while none is held
    FightCircleRules::Chaser chaser;               // while the bot circles the same one
    bool ringShut = false;                         // where the last step's walk led lies in shut ground
    std::uint32_t castWantedMs = 0;  // the length of a cast refused a moment ago because the bot moves; 0: none
    // StepOut (§1.20). `heldShut` is then the place the bot stepped out of
    bool mayStepOut = false;
    bool outHolds = false;     // ... for the hold of a set-up
    float servedPct = 100.0f;  // the lowest health of the members the healer serves and its own, mana or not
    Out out;
    // Feet (pvp-2 VZ3). `castWantedMs` counts here too: only a cast with a cast time is refused to a bot that moves
    bool mayWalk = false;
    FreeFeetRules::Facts feet;
};

// A cast looked at, and whether it is decided: hidden from, or not
struct Looked
{
    Cast cast;
    std::uint32_t atMs = 0;
    bool answered = false;
    bool over = false;  // it was seen to end
};

// A place that is out for PLACE_HOLD_MS; atMs 0: none
struct Left
{
    Point at;
    std::uint32_t atMs = 0;
};

struct State
{
    Stance stance = Stance::Open;
    Why why = Why::NoEnemy;
    std::uint32_t sinceMs = 0;  // the stance, or the hide, runs since
    Place place;                // Near and Behind
    std::uint32_t placedMs = 0;
    std::uint64_t sees = 0;       // whom it must see: the anchor, 0 for a spot
    std::uint64_t hidesFrom = 0;  // whom it must be able to leave (Near), or must not see (Behind)
    Cast cast;                    // the cast hidden from
    bool pulled = false;          // Near: the step before gave its entry
    std::uint32_t brokeInMs = 0;  // Near: when a walk last broke in on that; 0: never
    std::uint32_t yieldsMs = 0;   // a named place gives no entry until then; 0: it does
    bool there = false;           // ... the bot has arrived at its stand and not left it since
    bool wasCarried = false;      // Behind: the bot was carried since the place was taken
    std::uint32_t restUntilMs = 0;
    std::uint32_t farRestMs = 0;  // no long walk until then; 0: none is kept from it
    std::uint32_t offRestMs = 0;  // no walk of a bot that keeps off until then; 0: none is kept from it
    std::uint8_t bareLooks = 0;
    std::array<Looked, CASTS_KEPT> casts{};
    std::array<Left, LEFT_KEPT> left{};
    // Circle
    Point ringAt;  // the middle of the ring `chased` is measured on
    FightCircleRules::Guess chased;
    float turn = 0.0f;
    std::uint32_t strikes = 0;
    std::uint32_t struckMs = 0;      // the last one; 0: none
    std::uint32_t otherMs = 0;       // the chaser has another selected since; 0: it has the bot
    std::uint32_t circleRestMs = 0;  // none begins until then; 0: none is kept from it
    // StepOut
    std::uint64_t outTarget = 0;
    std::uint32_t outSpell = 0;
    bool outHolds = false;        // it goes for the hold of a set-up
    Place home;                   // Near's place it began at; not found: none
    std::uint32_t outRestMs = 0;  // none begins until then; 0: none is kept from it
    FreeFeetRules::State feet;
};

struct Result
{
    State state;
    Entry entry;
    bool hasEntry = false;
    bool stopsReach = false;  // Fight gives no reach, no place, no path; the reach actions do not run (§1.7)
    bool stopOwnCast = false;
    std::uint32_t castsUntilMs = 0;  // a hide is planned for this moment: no own cast may run past it; 0: none
    std::uint32_t castMs = 0;        // Circle: no own cast that a move breaks may last longer
    float lead = 0.0f;               // Circle: the chaser's way to the bot, as the bot knows it
    End ended = End::None;           // of the stance or place before
    Stay stays = Stay::None;         // this step decided not to hide
    bool changed = false;            // stance or place: one world-log row and, for Behind, a wake
    bool arrived = false;            // the bot is at the stand of a named place, first or again
};

inline bool WorthHiding(Cast const& cast, std::uint32_t longMs = LONG_CAST_MS)
{
    if (Wrong(Mutant::HidesFromAll))
        return true;
    return !cast.channel && cast.needsSight && cast.totalMs && (cast.totalMs >= longMs || cast.control);
}

// Time 0 means "none" in the state
inline std::uint32_t Stamp(std::uint32_t ms) { return ms ? ms : 1; }

// The same bar: the same caster and spell, begun at the same time but for a pushback, and not over since
inline bool SameBar(Looked const& looked, Cast const& cast, std::uint32_t nowMs)
{
    Cast const& last = looked.cast;
    if (!last.caster || last.caster != cast.caster || last.spell != cast.spell ||
        nowMs - looked.atMs > last.leftMs + PUSHBACK_MS)
        return false;
    std::uint32_t const ran = cast.totalMs - std::min(cast.totalMs, cast.leftMs);
    std::uint32_t const ranLast = last.totalMs - std::min(last.totalMs, last.leftMs);
    std::int32_t const later = static_cast<std::int32_t>((nowMs - ran) - (looked.atMs - ranLast));
    return later <= static_cast<std::int32_t>(looked.over ? OVER_SLACK_MS : PUSHBACK_MS);
}

inline Looked const* Find(State const& state, Cast const& cast, std::uint32_t nowMs)
{
    for (Looked const& looked : state.casts)
        if (SameBar(looked, cast, nowMs))
            return &looked;
    return nullptr;
}

inline bool SameCast(State const& state, Cast const& cast, std::uint32_t nowMs) { return Find(state, cast, nowMs); }

// Whether that cast is decided: the caller hands in the undecided one that ends first
inline bool Answered(State const& state, Cast const& cast, std::uint32_t nowMs)
{
    Looked const* const looked = Find(state, cast, nowMs);
    return looked && looked->answered;
}

// Notes this look. A caster has one cast; with no room the one looked at longest ago goes
inline Looked& Look(State& state, Cast const& cast, std::uint32_t nowMs)
{
    Looked* slot = nullptr;
    for (Looked& looked : state.casts)
    {
        if (looked.cast.caster == cast.caster || Wrong(Mutant::KeepsOneCast))
        {
            slot = &looked;
            break;
        }
        if (!slot || (slot->cast.caster && (!looked.cast.caster || nowMs - looked.atMs > nowMs - slot->atMs)))
            slot = &looked;
    }
    bool const same = SameBar(*slot, cast, nowMs);
    *slot = Looked{cast, nowMs, same && slot->answered, same && slot->over};
    return *slot;
}

// ---- What the bot reads of its enemies' bars (§1.5) ----

// A cast or a channel of an enemy player the bot perceives, up in this step
struct Bar
{
    Cast cast;           // dueMs is the reader's
    bool atBot = false;  // its caster has the bot selected
};

// A bar worth a look, from the step on in which it came up
struct Watch
{
    Looked bar;                 // as of the last step
    std::uint32_t askedMs = 0;  // when the bot last looked for its caster; 0: never
    std::uint32_t seenMs = 0;   // when it first saw it casting, with the bot selected; 0: not yet
};
using Watches = std::array<Watch, BARS_MAX>;

inline bool Up(std::span<Bar const> bars, Looked const& looked, std::uint32_t nowMs)
{
    return std::any_of(bars.begin(), bars.end(), [&](Bar const& bar) { return SameBar(looked, bar.cast, nowMs); });
}

// One step's look at the bars. A bar counts from the moment the bot saw its caster in sight and with the bot selected,
// and then until it ends: the bar goes on in view behind a wall, and its aim does not change. `noticeMs`: how long this
// bot takes. sees(caster): a ray, at most BAR_LOOKS a step, the bars that end first before the others. What is gone is
// noted in the state's casts too, so a bar begun anew after a stop is another one. Returns the rays
template <class Sees>
std::size_t Read(Watches& watches, State& state, std::span<Bar const> bars, std::uint32_t noticeMs, std::uint32_t nowMs,
                 Sees const& sees)
{
    for (Watch& watch : watches)
        if (watch.bar.cast.caster && !Up(bars, watch.bar, nowMs))
            watch = Watch{};
    for (Looked& looked : state.casts)
    {
        if (!looked.cast.caster || looked.over)
            continue;
        auto const bar =
            std::find_if(bars.begin(), bars.end(), [&](Bar const& one) { return SameBar(looked, one.cast, nowMs); });
        if (bar != bars.end())
        {
            looked.cast.totalMs = bar->cast.totalMs;
            looked.cast.leftMs = bar->cast.leftMs;
            looked.atMs = nowMs;
        }
        else if (!Wrong(Mutant::RecastIsSame))
            looked.over = true;
    }
    for (Bar const& bar : bars)
    {
        if (!bar.cast.caster || (!bar.cast.channel && !WorthHiding(bar.cast)))
            continue;
        Watch* slot = nullptr;
        for (Watch& watch : watches)
            if (watch.bar.cast.caster == bar.cast.caster)
                slot = &watch;
        for (Watch& watch : watches)
            if (!slot && !watch.bar.cast.caster)
                slot = &watch;
        if (!slot)
            continue;
        slot->bar = Looked{bar.cast, nowMs};
        if (!bar.atBot && !slot->seenMs && !Wrong(Mutant::HidesAtOthers))
            slot->askedMs = Stamp(nowMs);  // not looked for in this step
    }
    std::size_t rays = 0;
    while (rays < BAR_LOOKS)
    {
        Watch* next = nullptr;
        for (Watch& watch : watches)
            if (watch.bar.cast.caster && !watch.seenMs && (!watch.askedMs || nowMs - watch.askedMs >= BAR_LOOK_MS) &&
                (!next || watch.bar.cast.leftMs < next->bar.cast.leftMs))
                next = &watch;
        if (!next)
            break;
        ++rays;
        next->askedMs = Stamp(nowMs);
        if (sees(next->bar.cast.caster) || Wrong(Mutant::HidesUnseen))
            next->seenMs = Stamp(nowMs);
    }
    for (Watch& watch : watches)
        watch.bar.cast.dueMs = watch.seenMs + (Wrong(Mutant::NoticesAtOnce) ? 0 : std::max(NOTICE_MIN_MS, noticeMs));
    return rays;
}

// Whether the bar the bot hides from is over, after Read
inline bool HiddenOver(State const& state)
{
    return std::none_of(
        state.casts.begin(), state.casts.end(), [&state](Looked const& looked)
        { return !looked.over && looked.cast.caster == state.cast.caster && looked.cast.spell == state.cast.spell; });
}

// The cast of this step's facts, after Read: behind cover the one hidden from while it runs, else of the seen and
// undecided ones the first to end. Caster 0: none
inline Cast CastNow(Watches const& watches, State const& state, std::uint32_t nowMs)
{
    bool const hides = state.stance == Stance::Behind && !HiddenOver(state);
    Cast const* best = nullptr;
    for (Watch const& watch : watches)
    {
        Cast const& cast = watch.bar.cast;
        if (!cast.caster || !watch.seenMs)
            continue;
        if (hides && cast.caster == state.cast.caster)
            return cast;
        if (!hides && !Answered(state, cast, nowMs) &&
            (!best || cast.leftMs < best->leftMs || (cast.leftMs == best->leftMs && cast.caster < best->caster)))
            best = &cast;
    }
    return best ? *best : Cast{};
}

struct Foe
{
    std::uint64_t id = 0;
    float yards = 0.0f;
    FightPlaceRules::Style style = FightPlaceRules::Style::Melee;
    bool afterBot = false;  // it has the bot selected
    Point at{};
    float reach = 0.0f;  // of a melee one's strike
};
constexpr std::size_t FOES_MAX = 16;

// The enemy whose sight Near wants to be able to leave: of the casters and shooters one after the bot before the
// others, then the nearest; the held one stays but for a new one that is after the bot when it is not, or is much
// nearer. 0: none
inline std::uint64_t MainEnemy(std::span<Foe const> foes, std::uint64_t held)
{
    Foe const* best = nullptr;
    Foe const* kept = nullptr;
    for (Foe const& foe : foes)
    {
        if (!foe.id || foe.style == FightPlaceRules::Style::Melee || foe.yards > MAIN_YARDS)
            continue;
        if (Wrong(Mutant::FirstFoe))
            return foe.id;
        if (foe.id == held)
            kept = &foe;
        if (!best || (foe.afterBot != best->afterBot ? foe.afterBot
                      : foe.yards != best->yards     ? foe.yards < best->yards
                                                     : foe.id < best->id))
            best = &foe;
    }
    if (!best)
        return 0;
    if (kept && (kept->afterBot || !best->afterBot) && best->yards > kept->yards - MAIN_NEARER_YARDS)
        return held;
    return best->id;
}

// The enemies the bot keeps off (§1.19): all but its own target, which it must reach. A melee one that is after it
// comes along to every place, so no place near cover gets away from it: that is the back step's case, and the walk's
// on free feet (EnemiesOf). Returns how many
inline std::size_t ThreatsOf(std::span<Foe const> foes, std::uint64_t target,
                             std::span<FightCoverRules::Threat> threats)
{
    std::size_t count = 0;
    for (Foe const& foe : foes)
    {
        bool const melee = foe.style == FightPlaceRules::Style::Melee;
        if (!foe.id || (foe.id == target && !Wrong(Mutant::OffFromTarget)) || (melee && foe.afterBot) ||
            count == threats.size())
            continue;
        threats[count++] = {foe.at, melee};
    }
    return count;
}

// The enemies of the walk on free feet: every one, the melee one that is after the bot and its own target too. Returns
// how many
inline std::size_t EnemiesOf(std::span<Foe const> foes, std::span<FreeFeetRules::Enemy> enemies)
{
    std::size_t count = 0;
    for (Foe const& foe : foes)
    {
        bool const melee = foe.style == FightPlaceRules::Style::Melee ||
                           (foe.style == FightPlaceRules::Style::Close && foe.yards <= foe.reach);
        if (foe.id && count < enemies.size())
            enemies[count++] = {foe.at, foe.reach, melee, foe.afterBot};
    }
    return count;
}

struct Mate
{
    std::uint64_t id = 0;
    float yards = 0.0f;
    float healthPct = 100.0f;
};

// Whether a step asks anything: a stance is held already, or an enemy player is in the fight and the budget lets the
// bot stand near cover, or `acts`: it hides from casts or lets a circler go. A fight with creatures ends here
inline bool Runs(bool holds, bool pvpFight, float budget, bool acts = false)
{
    return holds || ((pvpFight || Wrong(Mutant::StandsAlone)) && (budget > 0.0f || acts));
}

// Whether the walk on free feet is switched on for a bot (pvp-2 3.2): healers by one key, ranged damage dealers by
// another. A bot sent to a named place walks there
inline bool FeetHere(FightPlaceRules::Role role, bool named, bool healers, bool ranged)
{
    return !named &&
           ((role == FightPlaceRules::Role::Healer && healers) || (role == FightPlaceRules::Role::Ranged && ranged));
}

// What is switched on for the bot (§1.13): near cover for healers and for ranged damage dealers, the own healer's
// sight, a hide from a cast, the melee limit
struct Keys
{
    bool nearHeal = false;
    bool nearRanged = false;
    bool healer = false;
    bool hide = false;
    bool far14 = false;  // with one of the first two alone; the larger wins
    bool far20 = false;
    bool noChase = false;
    bool far28 = false;
    bool wide = false;  // with one of the first two: a place that sees where its anchor may go is worth more
    bool circle = false;
    bool circleAll = false;      // the same, and also under the chaser's strikes
    bool keepOff = false;        // healers keep out of the range of the enemies' spells ...
    bool keepOffRanged = false;  // ... and ranged damage dealers
    bool stepOut = false;        // healers step out of their place for a control
    bool keepOffIdle = false;    // ranged damage dealers keep off while they can do no damage
    bool holds = false;          // healers step out for the hold of a set-up
};

// Whether a role goes round an obstacle
inline bool CirclesHere(FightPlaceRules::Role role, Keys keys)
{
    return (keys.circle || keys.circleAll) &&
           (role == FightPlaceRules::Role::Healer || role == FightPlaceRules::Role::Ranged);
}

// The stances that have the whole bot: no walk of the AI's own, no reach (§1.8)
inline bool HoldsBot(Stance stance)
{
    return stance == Stance::Behind || stance == Stance::Circle || stance == Stance::StepOut || stance == Stance::Feet;
}

// Whether a cast refused because the bot moves leaves no hold: the stance has the bot (`holds`: the last step's
// stopsReach), or a hide is planned. The walk on free feet ends for that cast, so the bot is held for it: else the
// fight's reach or a step back takes its feet as the walk ends
inline bool LeavesNoHold(Stance stance, bool holds, bool hidePlanned)
{
    return hidePlanned || (holds && stance != Stance::Feet);
}

// Whether every other cast stays back for the one the walk on free feet ended for (`wanted`: it is still wished for):
// until the bot has stopped, and then while that one waits only for the bot's turn to its target (asked
// `sinceTurnMs` ago, and asked again after `retryMs`). A bot that ran away from its target has its back to it
inline bool KeepsCastsBack(State const& s, bool wanted, std::uint32_t sinceTurnMs, std::uint32_t retryMs)
{
    bool const stopped = s.stance == Stance::Open && s.why == Why::Bar;
    return wanted && (s.stance == Stance::Feet || (stopped && sinceTurnMs < std::max(retryMs, 1u)));
}

// Whether a control with a cast bar counts as ready though the bot moves: the walk on free feet ends for it as for any
// other cast. Every other move goes on (`walks`: the bot has that walk; `key`: feet.bar)
inline bool EndsForControl(State const& s, bool walks, bool key) { return key && walks && s.stance == Stance::Feet; }

// Whether a role steps out for a control
inline bool StepsOutHere(FightPlaceRules::Role role, Keys keys)
{
    return (keys.stepOut || keys.holds) && (role == FightPlaceRules::Role::Healer ||
                                            (role == FightPlaceRules::Role::Ranged && Wrong(Mutant::OutForAll)));
}

// Whether a role hides from casts: a melee bot answers one with its interrupt or goes on
inline bool HidesHere(FightPlaceRules::Role role, Keys keys)
{
    return keys.hide && (role == FightPlaceRules::Role::Healer || role == FightPlaceRules::Role::Ranged ||
                         Wrong(Mutant::HidesMelee));
}

// Whether a role lets go of a target that circles (VP19): who has to be beside it
inline bool LimitsHere(FightPlaceRules::Role role, Keys keys)
{
    return (role == FightPlaceRules::Role::Melee || role == FightPlaceRules::Role::Tank) &&
           (keys.noChase || (keys.healer && Wrong(Mutant::LimitsUnasked)));
}

// Whether a role keeps off enemy players
inline bool KeepsOffHere(FightPlaceRules::Role role, Keys keys)
{
    return role == FightPlaceRules::Role::Healer   ? keys.keepOff
           : role == FightPlaceRules::Role::Ranged ? keys.keepOffRanged || (keys.keepOff && Wrong(Mutant::OffForAll))
                                                   : false;
}

// ---- When a ranged damage dealer can do no damage (§1.21) ----

// Whether a role keeps off for as long as it is idle. With keepOffRanged it always does
inline bool IdlesHere(FightPlaceRules::Role role, Keys keys)
{
    return keys.keepOffIdle && !keys.keepOffRanged &&
           (role == FightPlaceRules::Role::Ranged ||
            (role == FightPlaceRules::Role::Healer && Wrong(Mutant::IdleForAll)));
}

// How long yet, by what the bot knows; 0: not at all
struct Idle
{
    std::uint32_t lockedMs = 0;  // its damage is locked by an interrupt, or it is silenced
    std::uint32_t barredMs = 0;  // no enemy it perceives can be hit (BarredMs)
    std::uint32_t dangerMs = 0;  // it is low and a cast is on its way to it (DangerMs)

    bool Any() const { return lockedMs || barredMs || dangerMs; }
};

// `foes`: how long each perceived enemy yet is immune or in a control no one breaks, 0: it can be hit. The first that
// is free counts. An enemy the bot does not perceive is not among them, so it changes nothing
inline std::uint32_t BarredMs(std::span<std::uint32_t const> foes)
{
    if (foes.empty())
        return 0;
    return Wrong(Mutant::IdleBesideFree) ? *std::max_element(foes.begin(), foes.end())
                                         : *std::min_element(foes.begin(), foes.end());
}

// What is left of the longest noticed cast at a bot that is low, after Read
inline std::uint32_t DangerMs(Watches const& watches, float ownPct, std::uint32_t nowMs)
{
    if (ownPct >= IDLE_LOW_PCT && !Wrong(Mutant::IdleUnhurt))
        return 0;
    std::uint32_t most = 0;
    for (Watch const& watch : watches)
        if (watch.bar.cast.caster && watch.seenMs &&
            (SteeringRules::Ended(watch.bar.cast.dueMs, nowMs) || Wrong(Mutant::IdleUnnoticed)))
            most = std::max(most, watch.bar.cast.leftMs);
    return most;
}

// The longest walk worth the time: there and back before its damage is free again; out of a cast's reach there alone
inline float IdleWalk(Idle const& idle, float speed)
{
    std::uint32_t const there = idle.dangerMs - std::min(idle.dangerMs, ARRIVE_SLACK_MS);
    std::uint32_t const ms = std::max(std::max(idle.lockedMs, idle.barredMs) / 2, there);
    return static_cast<float>(ms) / 1000.0f * (speed > 0.0f ? speed : FightPlaceRules::RUN_SPEED);
}

// Whether the bot keeps off in this step. It begins at once. A bot that has reached its place stays a moment longer;
// one still on the way there turns to its fight at once. `lastMs`: the last step with a reason, the caller's; 0: none
inline bool Idles(Idle const& idle, State const& state, Point at, std::uint32_t& lastMs, std::uint32_t nowMs)
{
    if (idle.Any())
    {
        lastMs = Stamp(nowMs);
        return true;
    }
    bool const there = state.stance == Stance::Near && (SteeringRules::Length(SteeringRules::Sub(at, state.place.at)) <=
                                                            NEAR_RADIUS + FightCoverRules::CELL_YARDS ||
                                                        Wrong(Mutant::IdleWalksOn));
    if (lastMs && there && nowMs - lastMs < IDLE_LINGER_MS && !Wrong(Mutant::IdleFlickers))
        return true;
    lastMs = 0;
    return false;
}

// Whether a budget asks for cover at all
inline bool AsksCover(float budget) { return budget > 0.0f && budget < FightCoverRules::EXIT_FAR_YARDS; }

// The exit budget of a role; 0: it takes no place. One that only keeps off enemies has one no exit goes beyond
inline float BudgetOf(FightPlaceRules::Role role, Keys keys)
{
    bool const on = role == FightPlaceRules::Role::Healer ? keys.nearHeal
                    : role == FightPlaceRules::Role::Ranged
                        ? keys.nearRanged || (keys.nearHeal && Wrong(Mutant::OneBudget))
                        : false;
    return on ? NEAR_BUDGET_YARDS : KeepsOffHere(role, keys) ? FightCoverRules::EXIT_FAR_YARDS : 0.0f;
}

// How far a role's stand may lie
inline float WalkOf(FightPlaceRules::Role role, Keys keys)
{
    if (BudgetOf(role, keys) <= 0.0f)
        return FightCoverRules::STAND_WALK_YARDS;
    return keys.far28                 ? FARTHEST_YARDS
           : keys.far20               ? FARTHER_YARDS
           : keys.far14               ? FAR_YARDS
           : KeepsOffHere(role, keys) ? OFF_WALK_YARDS
                                      : FightCoverRules::STAND_WALK_YARDS;
}

// A long walk costs a healer the heals with a cast time for as long as it takes. So it waits for a moment in which the
// lowest member can spare them: over HEAL_FIRST_PCT for a short walk, as ever, and the more the longer the walk, up to
// PATIENT_LINE_PCT. On the way what is left of it counts, so a healer near its place walks on where a far one stops
inline float HealLine(float walk)
{
    float const share =
        (walk - FightCoverRules::STAND_WALK_YARDS) / (FAR_HEAL_YARDS - FightCoverRules::STAND_WALK_YARDS);
    return HEAL_FIRST_PCT + (PATIENT_LINE_PCT - HEAL_FIRST_PCT) * std::clamp(share, 0.0f, 1.0f);
}

// The longest walk that allows now: what the search is asked for, so that it finds the nearer place meanwhile
inline float WalkNow(float walk, float lowestPct, bool rests)
{
    float const least = FightCoverRules::STAND_WALK_YARDS;
    if (walk <= least || rests)
        return std::min(walk, least);
    if (lowestPct >= PATIENT_LINE_PCT)
        return walk;
    float const share = (lowestPct - HEAL_FIRST_PCT) / (PATIENT_LINE_PCT - HEAL_FIRST_PCT);
    return std::min(walk, least + (FAR_HEAL_YARDS - least) * std::max(0.0f, share));
}

// What a place costs more that the own healer does not see or reach (§1.10): a ranged damage dealer's; 0: nothing
inline float HealerCostOf(FightPlaceRules::Role role, Keys keys)
{
    return role == FightPlaceRules::Role::Ranged && keys.healer ? HEALER_COST_YARDS : 0.0f;
}

// What a place costs more for each side of its anchor that it does not see; 0: nothing
inline float SideCostOf(FightPlaceRules::Role role, Keys keys)
{
    return keys.wide && AsksCover(BudgetOf(role, keys)) ? SIDE_COST_YARDS : 0.0f;
}

// How far from its anchor the bot serves it: within the reach, and farther than the least range of a hunter's shots
struct Range
{
    float reach = 0.0f;
    float least = 0.0f;  // 0: none
};

// The bounds a new place is chosen within; the held one may use up what they spare
inline void Bound(Range range, FightCoverRules::Wish& wish, float spare = REACH_SPARE_YARDS)
{
    wish.most = range.reach - spare;
    wish.least = range.least > 0.0f && !Wrong(Mutant::ForgetsLeast) ? range.least + LEAST_SPARE_YARDS : 0.0f;
}

// Whether a held place no longer serves its anchor `yards` away. The bot rests up to NEAR_RADIUS from it
inline bool OutOfRange(float yards, Range range)
{
    return yards > range.reach ||
           (range.least > 0.0f && yards <= range.least + NEAR_RADIUS && !Wrong(Mutant::ForgetsLeast));
}

// The own healer (§1.10) of the living healers of the group: the nearest. The held one stays unless another is nearer
// by MAIN_NEARER_YARDS: with two healers in motion the places' worth would change with each step. 0: none
inline std::uint64_t OwnHealer(std::span<Mate const> healers, std::uint64_t held)
{
    Mate const* best = nullptr;
    Mate const* kept = nullptr;
    for (Mate const& healer : healers)
    {
        if (!healer.id || healer.healthPct <= 0.0f || healer.yards > HEALER_YARDS)
            continue;
        if (healer.id == held)
            kept = &healer;
        if (!best || (healer.yards != best->yards ? healer.yards < best->yards : healer.id < best->id))
            best = &healer;
    }
    if (kept && best->yards > kept->yards - MAIN_NEARER_YARDS && !Wrong(Mutant::NearestHealer))
        return held;
    return best ? best->id : 0;
}

// The facts `needed` and `healsFirst` of a healer: the lowest member within its heal reach, while it has the mana
struct Hurt
{
    bool needed = false;
    bool healsFirst = false;
    float lowest = 100.0f;
};

inline Hurt HurtOf(std::span<Mate const> mates, float reach, float manaPct)
{
    float lowest = 100.0f;
    for (Mate const& mate : mates)
        if (mate.id && mate.healthPct > 0.0f && mate.yards <= reach)
            lowest = std::min(lowest, mate.healthPct);
    if (manaPct < HEAL_MANA_PCT)
        return {};
    return {lowest < PATIENT_LINE_PCT, lowest < HEAL_FIRST_PCT, lowest};
}

// The fact `servedPct`. Unlike `needed` it regards no mana: a member in need is no moment for a step out either way
inline float ServedPct(std::span<Mate const> mates, float reach, float ownPct)
{
    float lowest = ownPct;
    for (Mate const& mate : mates)
        if (mate.id && mate.healthPct > 0.0f && mate.yards <= reach)
            lowest = std::min(lowest, mate.healthPct);
    return lowest;
}

// The fact `ordered` (§1.8): from the order until the first step in which nothing else moves the bot, or a walk of the
// AI's own for the fight came. An order is in at least one step's facts
struct Orders
{
    bool fresh = false;  // came since the last step
    bool runs = false;

    void Note() { fresh = true; }
    void Own() { runs = false; }
    bool Take(bool foreignMoves)
    {
        runs = fresh || (runs && foreignMoves);
        fresh = false;
        return runs;
    }
};

// Whom a healer watches: the fight's latched reach anchor while it lives, else the held one, else the lowest. One under
// the line replaces a held one that is not. 0: none
inline std::uint64_t Patient(std::span<Mate const> mates, std::uint64_t latched, std::uint64_t held)
{
    Mate const* best = nullptr;
    Mate const* kept = nullptr;
    for (Mate const& mate : mates)
    {
        if (!mate.id || mate.healthPct <= 0.0f)
            continue;
        if (mate.id == latched)
            return latched;
        if (mate.yards > PATIENT_YARDS)
            continue;
        if (mate.id == held)
            kept = &mate;
        if (!best || (mate.healthPct != best->healthPct ? mate.healthPct < best->healthPct
                      : mate.yards != best->yards       ? mate.yards < best->yards
                                                        : mate.id < best->id))
            best = &mate;
    }
    if (!best)
        return 0;
    if (kept && (kept->healthPct < PATIENT_LINE_PCT || best->healthPct >= PATIENT_LINE_PCT))
        return held;
    return best->id;
}

// The melee limit's look at its target (§1.10)
struct Circler
{
    std::uint64_t target = 0;
    std::uint32_t sinceMs = 0;
    std::uint32_t lastMs = 0;
    std::uint32_t seenMs = 0;
    float yards = 0.0f;  // at sinceMs
    bool circles = false;
};

// Whether the target leads the bot round something: over CIRCLE_MS in sight less than a third of the time, and no
// nearer. The answer stays yes until the target is in sight or nearer; then the watch begins anew, so the next yes is
// at least CIRCLE_MS away. The caller asks in each step, only for a target it may let go
inline bool Circles(Circler& watch, std::uint64_t target, bool inSight, float yards, std::uint32_t nowMs)
{
    auto const anew = [&]
    {
        watch = Circler{target, nowMs, nowMs, 0, yards, false};
        return false;
    };
    if (!target || watch.target != target || nowMs - watch.lastMs > CIRCLE_GAP_MS)
        return anew();
    if (inSight)
        watch.seenMs += nowMs - watch.lastMs;
    watch.lastMs = nowMs;
    std::uint32_t const ms = nowMs - watch.sinceMs;
    if (ms < CIRCLE_MS)
        return false;
    if (yards <= watch.yards - CIRCLE_SHRINK_YARDS || (watch.circles ? inSight : watch.seenMs * 3 >= ms))
        return anew();
    watch.circles = !inSight;
    return watch.circles;
}

// The world log's words
inline char const* WordOf(Why why)
{
    static constexpr std::array<char const*, static_cast<std::size_t>(Why::Count)> WORDS{
        "none",   "noenemy", "off",   "noanchor", "noshooter", "nocover", "rest",    "here",
        "better", "failed",  "named", "off",      "circler",   "cast",    "control", "chaser",
        "reach",  "reach",   "sight", "back",     "returns",   "shot",    "bar"};
    return WORDS[static_cast<std::size_t>(why)];
}

inline char const* WordOf(End end)
{
    static constexpr std::array<char const*, static_cast<std::size_t>(End::Count)> WORDS{
        "none",   "broken", "landed", "needed",  "long",  "seen",    "shut", "moved",  "lost",  "better",
        "failed", "hides",  "kites",  "order",   "fight", "slowed",  "held", "gone",   "other", "struck",
        "crowd",  "steps",  "cast",   "reached", "bar",   "spoiled", "calm", "yields", "walks"};
    return WORDS[static_cast<std::size_t>(end)];
}

inline char const* WordOf(Stay stay)
{
    static constexpr std::array<char const*, static_cast<std::size_t>(Stay::Count)> WORDS{
        "none", "channel", "nocover", "far", "late", "owncast", "needed", "held", "off"};
    return WORDS[static_cast<std::size_t>(stay)];
}

inline char const* WordOf(Stance stance)
{
    static constexpr std::array<char const*, static_cast<std::size_t>(Stance::Count)> WORDS{
        "open", "near", "behind", "circle", "stepout", "feet"};
    return WORDS[static_cast<std::size_t>(stance)];
}

inline float Yards(Point a, Point b) { return SteeringRules::Length(SteeringRules::Sub(a, b)); }

// Whether a place the bot has left lies at this point
inline bool NearLeft(State const& state, Point at)
{
    return !Wrong(Mutant::TakesFailed) &&
           std::any_of(state.left.begin(), state.left.end(), [at](Left const& left)
                       { return left.atMs && Yards(at, left.at) <= FightCoverRules::LEFT_YARDS; });
}

// ... or so many are left that the search has to rest
inline bool IsLeft(State const& state, Point at)
{
    if (Wrong(Mutant::TakesFailed))
        return false;
    bool const all = std::all_of(state.left.begin(), state.left.end(), [](Left const& left) { return left.atMs != 0; });
    return NearLeft(state, at) || (all && !Wrong(Mutant::KeepsLastFailed));
}

inline void Leave(State& state, Point at, std::uint32_t nowMs)
{
    if (Wrong(Mutant::KeepsLastFailed))
        state.left.fill(Left{});
    // A free entry, else the oldest: the way back to a named place goes on while all are taken, and must not be begun
    // again to the place that has just failed
    Left* entry = &state.left.front();
    for (Left& left : state.left)
    {
        if (!left.atMs)
        {
            entry = &left;
            break;
        }
        if (nowMs - left.atMs > nowMs - entry->atMs)
            entry = &left;
    }
    *entry = Left{at, Stamp(nowMs)};
}

// The last place left, for the search's wish; none: atMs 0
inline Left LastLeft(State const& state, std::uint32_t nowMs)
{
    Left last;
    for (Left const& left : state.left)
        if (left.atMs && (!last.atMs || nowMs - left.atMs < nowMs - last.atMs))
            last = left;
    return last;
}

// The bot is on a long way to its place near cover: chosen with a long walk and not there yet (Stepper::Arrives).
// `walk`: how far its stands may lie
inline bool OnFarWay(State const& state, float walk)
{
    return FightCoverRules::Far(walk) && state.stance == Stance::Near && FightCoverRules::Far(state.place.walk) &&
           state.why != Why::Circler && state.why != Why::Named && state.why != Why::Back;
}

// What is left of the way to a place from `at`, by the corners ahead of the leg `at` is nearest to
inline float WayLeft(Place const& place, Point at)
{
    float left = Yards(at, place.at);
    if (Wrong(Mutant::LeftStraight))
        return left;
    float nearest = FightCoverRules::NO_WAY;
    float after = 0.0f;
    for (std::size_t i = place.cornerCount; i-- > 0;)
    {
        Point const from = i ? place.corners[i - 1] : place.from;
        Point const leg = SteeringRules::Sub(place.corners[i], from);
        Point const off = SteeringRules::Sub(at, from);
        float const square = std::max(0.01f, leg.x * leg.x + leg.y * leg.y);
        float const share = std::clamp((off.x * leg.x + off.y * leg.y) / square, 0.0f, 1.0f);
        float const apart = Yards(at, SteeringRules::Add(from, SteeringRules::Scale(leg, share)));
        if (apart < nearest)
        {
            nearest = apart;
            left = Yards(at, place.corners[i]) + after;
        }
        after += Yards(from, place.corners[i]);
    }
    return left;
}

// ---- The melee limit's facts (§1.10, VP19) ----

struct Chased  // the target of a melee bot, one it perceives; id 0: none
{
    std::uint64_t id = 0;
    bool player = false;
    bool ordered = false;  // somebody named it: followed round every corner
    bool inSight = false;
    float yards = 0.0f;
    Point at;
};

struct Chase
{
    Circler watch;
    std::uint64_t healer = 0;
    FightCoverRules::Cell at;  // the last place where that healer had the bot in sight and in its reach
    bool known = false;
    std::uint32_t askedMs = 0;
    // The ground both covered since the watch began
    Point botAt;
    Point targetAt;
    float ran = 0.0f;
    float fled = 0.0f;
    // The wait for the target `waitsFor`
    std::uint64_t waitsFor = 0;
    std::uint32_t waitedMs = 0;
    std::uint32_t heldMs = 0;   // the last step the limit had the bot; 0: never
    std::uint32_t restsMs = 0;  // no limit until then; 0: none is kept from it
    // The circler the bot turned away from
    std::uint64_t left = 0;
    std::uint32_t leftMs = 0;
};

// The melee limit has the bot
inline bool Circling(State const& state) { return state.stance == Stance::Near && state.why == Why::Circler; }

// ... and this is the target it let go, or the one it left for another a moment ago: else the choice would go back to
// it as soon as the limit ends with the change
inline bool LetGo(State const& state, Chase const& chase, std::uint64_t target, std::uint32_t nowMs)
{
    if (!target)
        return false;
    return (Circling(state) && chase.watch.target == target) ||
           (chase.left == target && nowMs - chase.leftMs < LET_GO_MS && !Wrong(Mutant::ForgetsLetGo));
}

// Whether the target led the bot on since the watch began. The way to it is shorter by at least what the bot ran more
// than the target did, however far off it is in a straight line: a long way round a wall to one that stands still or
// is slow is no circle
inline bool Leads(Chase const& chase)
{
    return Wrong(Mutant::DetourCircles) ||
           (chase.fled >= CIRCLE_SHRINK_YARDS && chase.ran < chase.fled + CIRCLE_SHRINK_YARDS);
}

// The wait for a circler, as long as the limit has the bot; true: it is over in this step, and the limit rests. Waits
// that follow each other within CIRCLE_REST_MS are one
inline bool WaitEnds(Chase& chase, bool holds, std::uint64_t target, std::uint32_t nowMs)
{
    if (target && chase.waitsFor != target)
    {
        chase.waitsFor = target;
        chase.waitedMs = chase.heldMs = chase.restsMs = 0;
    }
    if (chase.restsMs && SteeringRules::Ended(chase.restsMs, nowMs))
        chase.restsMs = 0;
    if (chase.heldMs && nowMs - chase.heldMs >= CIRCLE_REST_MS)
        chase.waitedMs = chase.heldMs = 0;
    if (!holds)
        return false;
    // The first step of a hold has no time of its own yet
    if (chase.heldMs && nowMs - chase.heldMs <= CIRCLE_GAP_MS)
        chase.waitedMs += nowMs - chase.heldMs;
    chase.heldMs = Stamp(nowMs);
    if (chase.waitedMs < CIRCLE_WAIT_MS || Wrong(Mutant::WaitsForever))
        return false;
    chase.waitedMs = chase.heldMs = 0;
    chase.restsMs = Stamp(nowMs + CIRCLE_REST_MS);
    return true;
}

// One step's look at the chase: the facts `circled` and `healerSaw`, and the held place's. While the target is out of
// sight the own healer's sight of the bot is asked each CHECK_MS, and in the step it turns out to circle; the place is
// asked again before the bot goes back to it and while it stands there, for the healer walks too. asks.Serves(cell): a
// ray, the healer sees the cell and reaches it; asks.Way(cell): the way there, asked only of a circler. After
// CIRCLE_WAIT_MS the bot follows all the same: with nobody else to fight it would stand for good. Returns the rays
template <class Asks>
std::size_t Track(Chase& chase, State const& state, Chased const& target, std::uint64_t healer,
                  FightCoverRules::Cell bot, Facts& f, Asks const& asks)
{
    bool const may = target.player && (!target.ordered || Wrong(Mutant::LeavesOrdered));
    bool const circled = chase.watch.circles;
    if (Circling(state))
    {
        chase.left = chase.watch.target;
        chase.leftMs = f.nowMs;
    }
    else if (chase.left == target.id)
        chase.left = 0;
    f.waited = WaitEnds(chase, Circling(state) && chase.watch.target == target.id, target.id, f.nowMs);
    chase.ran += Yards(chase.botAt, FightCoverRules::Flat(bot));
    chase.fled += Yards(chase.targetAt, target.at);
    chase.botAt = FightCoverRules::Flat(bot);
    chase.targetAt = target.at;
    f.circled = Circles(chase.watch, may && !chase.restsMs ? target.id : 0, target.inSight, target.yards, f.nowMs) &&
                !Wrong(Mutant::ChasesOn);
    if (f.circled && !circled && !Leads(chase))
    {
        chase.watch = Circler{};
        f.circled = false;
    }
    if (chase.watch.sinceMs == f.nowMs)
        chase.ran = chase.fled = 0.0f;
    if (chase.healer != healer)
    {
        chase.healer = healer;
        chase.known = false;
        chase.askedMs = 0;
    }
    if (!healer)
        return 0;
    bool const due = !chase.askedMs || f.nowMs - chase.askedMs >= FightCoverRules::CHECK_MS;
    if (Circling(state))
    {
        f.healerSaw = state.place;
        if (!due)
            return 0;
        chase.askedMs = Stamp(f.nowMs);
        f.heldAsked = true;
        f.heldFails = !asks.Serves({state.place.at.x, state.place.at.y, state.place.z}) && !Wrong(Mutant::TrustsHealer);
        return 1;
    }
    if (target.inSight || (!due && (circled || !f.circled)))
        return 0;
    chase.askedMs = Stamp(f.nowMs);
    std::size_t rays = 1;
    if (asks.Serves(bot) || Wrong(Mutant::TrailsUnseen))
    {
        chase.at = bot;
        chase.known = true;
    }
    Point const at = FightCoverRules::Flat(chase.at);
    if (!f.circled || !chase.known || IsLeft(state, at) ||
        Yards(FightCoverRules::Flat(bot), at) > FightCoverRules::SEARCH_WALK_YARDS)
        return rays;
    if (Yards(FightCoverRules::Flat(bot), at) > 0.0f && !Wrong(Mutant::TrustsHealer))
    {
        ++rays;
        chase.known = asks.Serves(chase.at);
    }
    if (chase.known)
        f.healerSaw = asks.Way(chase.at);
    return rays;
}

// ---- The step out for a control (§1.20) ----

// Whether nothing keeps the bot from a step out, before anyone asks for whom and where to: no ray
inline bool MayStepOut(Facts const& f, State const& s)
{
    auto const rests = [&f](std::uint32_t untilMs) { return untilMs && !SteeringRules::Ended(untilMs, f.nowMs); };
    if (!f.mayStepOut || !f.steers || !f.enemyPlayer || f.ordered || Circling(s) ||
        (HoldsBot(s.stance) && s.stance != Stance::Feet) || rests(s.restUntilMs))
        return false;
    bool const comes = f.mayHide && f.cast.caster && WorthHiding(f.cast) && !Answered(s, f.cast, f.nowMs);
    // A bot on its way to its place goes there first
    bool const busy = f.casting || f.walksElse || !f.canMove || f.carried ||
                      (s.stance == Stance::Near && !f.outHolds &&
                       Yards(f.at, s.place.at) > NEAR_RADIUS + FightCoverRules::CELL_YARDS);
    return (f.outHolds || f.servedPct >= PATIENT_LINE_PCT || Wrong(Mutant::OutLeavesPatient)) &&
           (!comes || Wrong(Mutant::OutIntoCast)) && (!f.backSteps || Wrong(Mutant::OutUnderBlade)) &&
           (!busy || Wrong(Mutant::OutWhileBusy)) && (!rests(s.outRestMs) || Wrong(Mutant::OutAgain));
}

// ---- The walk on free feet (pvp-2 3.2) ----

// Why the bot does not walk now, whatever places there are
inline End FeetStop(Facts const& f, State const& s)
{
    using FreeFeetRules::Mutant;
    using FreeFeetRules::Wrong;
    bool const walks = s.stance == Stance::Feet;
    bool const role = f.role == FightPlaceRules::Role::Healer || f.role == FightPlaceRules::Role::Ranged;
    bool const named = f.watched == Watched::Spot || f.watched == Watched::Mate;
    bool const owner = (f.walksElse || named) && !Wrong(Mutant::WalksOverOwner);
    if (!f.mayWalk || !role || owner)
        return End::Yields;
    if (f.backSteps && !Wrong(Mutant::WalksOverOwner))
        return End::Kites;
    // Before the others: near cover must not walk while the cast waits (Stepper::Walks)
    bool const later = Wrong(Mutant::BarAfterPlace) && walks && Yards(f.at, s.place.at) > FreeFeetRules::REACHED_YARDS;
    if ((f.castWantedMs || f.casting) && !later && !Wrong(Mutant::WalksThroughBar))
        return End::Bar;
    if (f.carried)
        return End::Moved;
    if (!f.canMove)
        return End::Held;
    if (f.feet.needsBar && !Wrong(Mutant::LeavesPatient))
        return End::Needed;
    bool const lately = walks && f.nowMs - s.feet.attackedMs < FreeFeetRules::CALM_MS;
    if (!FreeFeetRules::Attacked(f.feet, f.at) && !lately && !(walks && Wrong(Mutant::WalksCalm)))
        return End::Calm;
    return End::None;
}

// Whether the bot should long be at the place it walks to
inline bool FeetLate(Facts const& f, State const& s)
{
    float const speed = f.speed > 0.0f ? f.speed : FightPlaceRules::RUN_SPEED;
    return static_cast<float>(f.nowMs - s.placedMs) >=
               2000.0f * s.place.walk / speed + static_cast<float>(FreeFeetRules::LATE_MS) &&
           !FreeFeetRules::Wrong(FreeFeetRules::Mutant::WalksForever);
}

// Why the place walked to is over, while the walk goes on
inline End PlaceOver(Facts const& f, State const& s)
{
    FreeFeetRules::Way held = f.feet.held;
    held.to = s.place.at;
    if (!FreeFeetRules::Serves(f.feet, held, f.at, true) || FeetLate(f, s))
        return End::Spoiled;
    bool const reached = Yards(f.at, s.place.at) <= FreeFeetRules::REACHED_YARDS;
    return reached || FreeFeetRules::Wrong(FreeFeetRules::Mutant::ChoosesAnew) ? End::Reached : End::None;
}

// What the choice of the next place remembers: a place the bot did not get to in time is out
inline FreeFeetRules::State FeetMemory(Facts const& f, State const& s)
{
    FreeFeetRules::State feet = s.feet;
    if (s.stance == Stance::Feet && FeetLate(f, s))
    {
        feet.failed = s.place.at;
        feet.failedMs = Stamp(f.nowMs);
    }
    return feet;
}

// Whether this step needs the places ahead (FreeFeetRules::Facts::ways), before anyone looks for them: no ray
inline bool AsksWays(Facts const& f, State const& s)
{
    return f.steers && f.enemyPlayer && !f.ordered && FeetStop(f, s) == End::None &&
           (s.stance != Stance::Feet || PlaceOver(f, s) != End::None);
}

// One step's work on the state; Step below runs it in the interface's order
struct Stepper
{
    Facts const& f;
    Result r;
    State& s = r.state;
    bool const named = f.watched == Watched::Spot || f.watched == Watched::Mate;

    Stepper(Facts const& facts, State const& kept) : f(facts)
    {
        s = kept;
        if (s.restUntilMs && SteeringRules::Ended(s.restUntilMs, f.nowMs))
            s.restUntilMs = 0;
        if (s.farRestMs && SteeringRules::Ended(s.farRestMs, f.nowMs))
            s.farRestMs = 0;
        if (s.offRestMs && SteeringRules::Ended(s.offRestMs, f.nowMs))
            s.offRestMs = 0;
        if (s.circleRestMs && SteeringRules::Ended(s.circleRestMs, f.nowMs))
            s.circleRestMs = 0;
        if (s.outRestMs && SteeringRules::Ended(s.outRestMs, f.nowMs))
            s.outRestMs = 0;
        if (s.yieldsMs && SteeringRules::Ended(s.yieldsMs, f.nowMs))
            s.yieldsMs = 0;
        for (Left& left : s.left)
            if (left.atMs && f.nowMs - left.atMs >= PLACE_HOLD_MS)
                left = Left{};
    }
    Stepper(Stepper const&) = delete;
    Stepper& operator=(Stepper const&) = delete;

    void Ends(End end)
    {
        if (s.stance != Stance::Open && r.ended == End::None)
            r.ended = end;
        if (s.stance == Stance::Circle)
            s.circleRestMs = Stamp(f.nowMs + AGAIN_MS);
        if (s.stance == Stance::StepOut)
            s.outRestMs = Stamp(f.nowMs + OUT_REST_MS);
    }

    void Open(Why why)
    {
        if (s.stance != Stance::Open)
        {
            r.changed = true;
            s.sinceMs = f.nowMs;
        }
        s.stance = Stance::Open;
        s.why = why;
        s.place = Place{};
        s.sees = 0;
        s.hidesFrom = 0;
        s.wasCarried = s.pulled = s.there = false;
        s.brokeInMs = 0;
        s.bareLooks = 0;
    }

    void Take(Stance stance, Why why, Place const& place)
    {
        if (s.stance != stance || stance == Stance::Behind)
            s.sinceMs = f.nowMs;
        r.changed = true;
        s.stance = stance;
        s.why = why;
        s.place = place;
        s.placedMs = f.nowMs;
        s.sees = stance == Stance::Near ? f.anchorId : 0;
        s.hidesFrom = stance == Stance::Near ? f.mainEnemy : f.cast.caster;
        s.wasCarried = s.pulled = s.there = false;
        s.brokeInMs = 0;
        s.bareLooks = 0;
    }

    void Give(float radius)
    {
        r.entry.x = s.place.at.x;
        r.entry.y = s.place.at.y;
        r.entry.range = radius;
        r.entry.close = true;
        r.entry.rank = Steering::RankValue(Steering::Rank::Walk);
        r.hasEntry = true;
    }

    std::uint32_t WalkMs(float yards) const
    {
        float const speed = f.speed > 0.0f ? f.speed : FightPlaceRules::RUN_SPEED;
        return static_cast<std::uint32_t>(std::max(0.0f, yards) / speed * 1000.0f);
    }

    // Behind goes on: its entry given. False: it ended, and what follows is asked in the same step
    bool Hides()
    {
        End end = End::None;
        if (f.castEnded)
        {
            end = f.sawBot ? End::Landed : End::Broken;
            for (Looked& looked : s.casts)
                if (looked.cast.caster == s.cast.caster && looked.cast.spell == s.cast.spell)
                    looked.over = true;
        }
        else if (f.needed && !Wrong(Mutant::HidesFromPatient))
            end = End::Needed;
        else if (f.nowMs - s.sinceMs >= HIDE_MAX_MS && !Wrong(Mutant::HidesForever))
            end = End::Long;
        else
        {
            if (f.cast.caster == s.cast.caster)
                Look(s, f.cast, f.nowMs);
            bool const shut = f.heldShut && !Wrong(Mutant::StaysInDanger);
            s.wasCarried = s.wasCarried || f.carried;
            End const bad = shut                         ? End::Shut
                            : f.placeSeen                ? End::Seen
                            : s.wasCarried && !f.carried ? End::Moved
                                                         : End::None;
            if (bad != End::None && f.exitKnown)
            {
                bool const same = Yards(f.exit.at, s.place.at) <= SAME_PLACE_YARDS;
                std::uint32_t const left = f.cast.caster == s.cast.caster ? f.cast.leftMs : 0;
                if (!ExitServes() || (same && bad != End::Moved) || WalkMs(f.exit.edge) + ARRIVE_SLACK_MS > left)
                    end = bad;
                else if (same)
                    s.wasCarried = false;
                else
                {
                    r.ended = bad;
                    std::uint32_t const since = s.sinceMs;
                    std::uint64_t const from = s.hidesFrom;
                    Take(Stance::Behind, s.why, f.exit);
                    s.sinceMs = since;
                    s.hidesFrom = from;
                }
            }
            if (end == End::None)
            {
                r.stopsReach = true;
                if (!shut || r.changed)
                    Give(Wrong(Mutant::RestsInSight) ? 2.0f * HIDE_RADIUS : HIDE_RADIUS);
                return true;
            }
        }
        Ends(end);
        return false;
    }

    // A hide or a step out from a named place stays within its radius and its sight
    bool ExitServes() const { return f.exit.found && (f.exitKeeps || Wrong(Mutant::NamedHidesOff)); }
    bool OutServes() const { return f.out.place.found && (f.out.keeps || Wrong(Mutant::NamedStepsOff)); }

    // The decision about a cast at the bot (§1.5's rows). True: Behind begins
    bool Decides()
    {
        if (!f.cast.caster)
            return false;
        Looked& looked = Look(s, f.cast, f.nowMs);
        if (looked.answered && !Wrong(Mutant::AsksTwice))
            return false;
        auto const stay = [&](Stay why)
        {
            looked.answered = true;
            r.stays = why;
            return false;
        };
        std::uint32_t const left = f.cast.leftMs;
        if (f.cast.channel && !Wrong(Mutant::HidesFromAll))
            return stay(Stay::Channel);
        if (!WorthHiding(f.cast))
            return stay(Stay::None);
        if (!SteeringRules::Ended(f.cast.dueMs, f.nowMs) || f.carried)
            return false;
        if (!f.exitKnown && left > ARRIVE_SLACK_MS)
            return false;
        if (f.needed && !Wrong(Mutant::HidesFromPatient))
            return stay(Stay::Needed);
        if (!f.exitKnown)
            return stay(Stay::Late);
        if (!ExitServes())
            return stay(Stay::NoCover);
        std::uint32_t const walk = WalkMs(f.exit.edge);
        if (walk + ARRIVE_SLACK_MS > f.cast.totalMs && !Wrong(Mutant::HidesLate))
            return stay(Stay::Far);
        if (walk + ARRIVE_SLACK_MS > left && !Wrong(Mutant::HidesLate))
            return stay(Stay::Late);
        if (left > walk + EDGE_MARGIN_MS && !Wrong(Mutant::HidesAtOnce))
        {
            if (f.mayHide)
                r.castsUntilMs = Stamp(f.nowMs + left - walk - EDGE_MARGIN_MS);
            return false;
        }
        if (!f.canMove)
            return stay(Stay::Held);
        if (f.casting && static_cast<std::uint64_t>(f.ownLeftMs) + walk + ARRIVE_SLACK_MS <= left)
            return false;
        if (f.casting && !f.mayBreakOwn && !Wrong(Mutant::HideBreaksCast))
            return stay(Stay::OwnCast);
        if (!f.mayHide)
            return stay(Stay::Off);
        looked.answered = true;
        Ends(End::Hides);
        Take(Stance::Behind, f.cast.control ? Why::Control : Why::Cast, f.exit);
        s.cast = f.cast;
        r.stopOwnCast = f.casting;
        r.stopsReach = true;
        Give(Wrong(Mutant::RestsInSight) ? 2.0f * HIDE_RADIUS : HIDE_RADIUS);
        return true;
    }

    // Near goes first for nobody: a walk of the fight's, a back step, a heal, which a longer `walk` waits for sooner. A
    // named place knows no patient
    bool Quiet(float walk = 0.0f) const
    {
        if (named && (s.yieldsMs || (f.busy && !Wrong(Mutant::NamedBreaksCast))))
            return true;
        bool const farWalk = FarKey() && FightCoverRules::Far(walk) && !Wrong(Mutant::LeavesPatient);
        bool const heals =
            f.healsFirst || (f.needed && Wrong(Mutant::NearShy)) || (farWalk && f.lowestPct < HealLine(walk));
        return f.walksElse || f.backSteps || (heals && !named);
    }

    bool TooFar(Place const& place, float more = 0.0f) const
    {
        return Yards(f.at, place.at) > std::max(MOVED_YARDS, place.walk + FightCoverRules::CELL_YARDS) + more;
    }

    bool FarKey() const { return FightCoverRules::Far(f.walk); }

    // A long walk to a place begins: not while a heal goes first, nor soon after one that came to nothing
    bool MayGo(Place const& place) const
    {
        if (f.keepsOff && !named && s.offRestMs && !Wrong(Mutant::OffRunsOn))
            return false;
        if (f.idle && !named && place.walk > f.idleWalk && !Wrong(Mutant::IdleWalksLate))
            return false;
        return !FarKey() || !FightCoverRules::Far(place.walk) ||
               ((!s.farRestMs || Wrong(Mutant::WalksAgain)) && !Quiet(place.walk));
    }

    // Whether the best place is worth leaving `from` for. A long walk may cost up to what no cover costs: where the bot
    // has no exit at all, a place with one in the budget needs no gain
    bool Gains(FightCoverRules::Stand const& from) const
    {
        if (f.best.cost <= from.cost - (Wrong(Mutant::NoHold) ? 0.0f : f.gain))
            return true;
        return FarKey() && !Wrong(Mutant::GainOverCover) && from.exitYards >= FightCoverRules::EXIT_FAR_YARDS &&
               AsksCover(f.budget) && f.best.exitYards <= f.budget && f.best.cost < from.cost;
    }

    // An idle bot leaves its healer for no place
    bool HealerServes(FightCoverRules::Stand const& stand) const
    {
        return !f.idle || named || stand.healerSees || Wrong(Mutant::IdleLeavesHealer);
    }

    // Whether a place is one: with an exit, or for a bot that keeps off enemies any
    bool Serves(FightCoverRules::Stand const& stand) const
    {
        if (!HealerServes(stand))
            return false;
        return named || stand.exitYards < FightCoverRules::EXIT_FAR_YARDS ||
               (f.keepsOff && !Wrong(Mutant::OffNeedsCover));
    }

    // Where the bot stands no exit in the budget is needed out of the enemies' range
    bool WellHere() const
    {
        if (named)
            return f.hereServes || Wrong(Mutant::NamedAnywhere);
        return (AsksCover(f.budget) && f.here.exitYards <= f.budget) ||
               (f.keepsOff && f.hereServes && (f.here.off < f.gain || Wrong(Mutant::OffRestsNear)));
    }

    // The best place instead of `from`
    void Goes(FightCoverRules::Stand const& from, Why why)
    {
        if (!named && why != Why::Failed && f.keepsOff && f.best.off <= from.off - f.gain)
            why = Why::Apart;
        Take(Stance::Near, named ? Why::Named : why, f.best.place);
        if (f.keepsOff && !named)
            s.offRestMs = Stamp(
                f.nowMs + static_cast<std::uint32_t>(static_cast<float>(WalkMs(f.best.place.walk)) / OFF_WALK_SHARE));
    }

    // At the end of a long way the place is one like any other: its hold begins, and its walk is done
    void Arrives()
    {
        if (!OnFarWay(s, f.walk) || Yards(f.at, s.place.at) > NEAR_RADIUS + FightCoverRules::CELL_YARDS)
            return;
        s.place.walk = 0.0f;
        s.bareLooks = 0;
        if (!Wrong(Mutant::HoldsFromStart))
            s.placedMs = f.nowMs;
    }

    // Why a long way is over before its end: what it was begun for is gone, or it takes too long
    End FarEnds()
    {
        if (!OnFarWay(s, f.walk))
            return End::None;
        if (f.exitAsked)
            s.bareLooks = f.exitBare ? static_cast<std::uint8_t>(s.bareLooks + 1) : 0;
        if (f.heldEnemy && !Wrong(Mutant::WalksIntoEnemy))
            return End::Shut;
        bool const bare = s.bareLooks >= BARE_LOOKS && !Wrong(Mutant::WalksToBare);
        bool const late =
            f.nowMs - s.placedMs >= 2 * WalkMs(s.place.walk) + PLACE_HOLD_MS && !Wrong(Mutant::WalksForever);
        return bare || late ? End::Failed : End::None;
    }

    // Why the held place of Near is over but for a better one; what ends it for good is not taken again soon
    End PlaceEnds(bool gone)
    {
        bool const breaksIn = s.pulled && (f.walksElse || (named && f.backSteps));
        bool const again = breaksIn && s.brokeInMs && f.nowMs - s.brokeInMs < PLACE_HOLD_MS;
        if (breaksIn)
            s.brokeInMs = Stamp(f.nowMs);
        if (named && again && !Wrong(Mutant::NamedTakesTurns))
            s.yieldsMs = Stamp(f.nowMs + PLACE_HOLD_MS);
        bool const kites = f.backSteps && (!named || Wrong(Mutant::NamedKites));
        End end = End::None;
        if (f.heldShut && !Wrong(Mutant::StaysInDanger))
            end = End::Shut;
        else if (!named && TooFar(s.place, FightCoverRules::SWEEP_MOVED_YARDS))
            end = End::Moved;
        else if ((f.heldAsked && f.heldFails) || (again && !named && !Wrong(Mutant::TakesTurns)))
            end = End::Failed;
        else if (gone)
            end = End::Lost;
        else if (kites && !Wrong(Mutant::NearPulls))
            end = End::Kites;
        if (end == End::None && !named)
            end = FarEnds();
        if (OnFarWay(s, f.walk) && end != End::None && end != End::Lost)
            s.farRestMs = Stamp(f.nowMs + FAR_REST_MS);
        if (end == End::Shut || end == End::Failed || (end == End::Kites && !Wrong(Mutant::KitesReturn)))
            Leave(s, s.place.at, f.nowMs);
        return end;
    }

    void GiveNear()
    {
        s.pulled = !Quiet(OnFarWay(s, f.walk) ? WayLeft(s.place, f.at) : 0.0f) || Wrong(Mutant::NearPulls);
        if (s.pulled)
            Give(NEAR_RADIUS);
    }

    // A cast heal goes first: a member's, or the healer's own
    bool HealsFirst() const
    {
        return f.role == FightPlaceRules::Role::Healer && (f.healsFirst || f.ownPct < HEAL_FIRST_PCT) &&
               !Wrong(Mutant::CirclesNeeded);
    }

    // The bot's place along the ring, and what it knows of the chaser there
    float KeepChaser()
    {
        FightCircleRules::Ring const& ring = *f.ring;
        if (Yards(s.ringAt, ring.middle) > SAME_PLACE_YARDS)
            s.chased = {};
        s.ringAt = ring.middle;
        float const bot = ring.along[ring.Nearest(f.at)];
        FightCircleRules::Follow(ring, s.chased, f.chaser, bot, f.nowMs);
        return bot;
    }

    void GiveCircle(float bot)
    {
        FightCircleRules::Walk const walk = FightCircleRules::Away(*f.ring, s.chased, f.chaser, bot, s.turn);
        s.turn = walk.turn;
        s.place.at = walk.to;
        r.lead = walk.lead;
        r.castMs = walk.castMs;
        r.stopsReach = true;
        // With time for the cast that waits the bot stands where it is
        if (f.castWantedMs && walk.castMs >= f.castWantedMs)
            s.place.at = f.at;
        Give(FightCircleRules::ENTRY_RADIUS);
    }

    End CircleEnds()
    {
        FightCircleRules::Chaser const& chaser = f.chaser;
        if (!chaser.id)
            return End::Gone;
        if (!f.ring || Yards(f.at, FightCoverRules::Flat(f.ring->at[f.ring->Nearest(f.at)])) > LEFT_RING_YARDS)
            return End::Moved;
        if (HealsFirst())
            return End::Needed;
        if (chaser.speed <= 0.0f)
            return End::Held;
        if (chaser.slowed && !Wrong(Mutant::CirclesSlowed))
            return End::Slowed;
        s.otherMs = chaser.after ? 0 : s.otherMs ? s.otherMs : Stamp(f.nowMs);
        if (s.otherMs && f.nowMs - s.otherMs >= OTHER_MS && !Wrong(Mutant::CirclesOn))
            return End::Other;
        if (!chaser.alone)
            return End::Crowd;
        if (chaser.inSight && chaser.yards <= chaser.reach && (!s.struckMs || f.nowMs - s.struckMs >= SWING_MS))
        {
            ++s.strikes;
            s.struckMs = Stamp(f.nowMs);
        }
        if (s.strikes >= STRIKES_MAX && !Wrong(Mutant::CirclesStruck))
            return End::Struck;
        if (f.nowMs - s.sinceMs >= CIRCLE_MAX_MS && !Wrong(Mutant::CirclesForever))
            return End::Long;
        return f.ringShut ? End::Shut : End::None;
    }

    // Circle goes on. False: it ended, and what follows is asked in the same step
    bool Circles()
    {
        End const end = CircleEnds();
        if (end == End::None)
        {
            GiveCircle(KeepChaser());
            return true;
        }
        Ends(end);
        return false;
    }

    // Whether the chaser leaves the time to get to the ring and away on it (§1.18)
    bool Leads(float bot) const
    {
        FightCircleRules::Chaser const& chaser = f.chaser;
        if (f.circlesAll || Wrong(Mutant::CirclesNear))
            return true;
        float const walk = Yards(f.at, FightCoverRules::Flat(f.ring->On(bot)));
        if (chaser.inSight && chaser.yards - walk >= OPEN_LEAD_YARDS)
            return true;
        // Of a nearer one only what it has to go round counts: from the open it cuts the bot's way short
        FightCircleRules::Ways const ways = FightCircleRules::WaysOf(*f.ring, s.chased, bot);
        return ways.Least() - s.chased.off - walk >= LEAD_SHARE * f.ring->round &&
               !(chaser.inSight && chaser.yards <= chaser.reach);
    }

    // True: Circle begins. The chaser is followed in every step, so that one just out of sight is known
    bool CircleBegins()
    {
        if (!f.mayCircle || !f.ring || !f.chaser.id || (named && !Wrong(Mutant::NamedCircles)))
        {
            s.chased = {};
            return false;
        }
        float const bot = KeepChaser();
        FightCircleRules::Chaser const& chaser = f.chaser;
        bool const slowed = chaser.slowed && !Wrong(Mutant::CirclesSlowed);
        bool const rests = s.circleRestMs && !Wrong(Mutant::CirclesAgain);
        // Without a look a chaser at hand would pass for one out of sight
        bool const unlooked = !chaser.looked && !Wrong(Mutant::CirclesUnlooked);
        if (rests || unlooked || r.castsUntilMs || !chaser.after || !chaser.alone || chaser.speed <= 0.0f || slowed ||
            chaser.faster || !s.chased.seenMs || f.nowMs - s.chased.seenMs > KNOWN_MS || HealsFirst() || !f.canMove ||
            f.carried || f.casting || (f.backSteps && !f.circlesAll) || !f.ringClear || f.ringShut || !Leads(bot))
            return false;
        Ends(End::Hides);
        Take(Stance::Circle, chaser.inSight && chaser.yards <= chaser.reach ? Why::Reach : Why::Chaser, Place{});
        s.turn = 0.0f;
        s.strikes = s.struckMs = s.otherMs = 0;
        GiveCircle(bot);
        return true;
    }

    // True: Feet begins, goes on, or has stopped for the cast that waits
    bool Walks()
    {
        bool const walks = s.stance == Stance::Feet;
        End const stop = FeetStop(f, s);
        if (stop != End::None)
        {
            bool const waits = stop == End::Bar && f.castWantedMs && !f.casting;
            bool const stopped = s.stance == Stance::Open && s.why == Why::Bar;
            if (walks)
                Ends(stop);
            // Near would walk in its place, and the cast be refused again
            if (waits && (walks || stopped))
            {
                Open(Why::Bar);
                return true;
            }
            return false;
        }
        if (!walks && r.castsUntilMs)
            return false;
        if (FreeFeetRules::Attacked(f.feet, f.at))
            s.feet.attackedMs = Stamp(f.nowMs);
        End const over = walks ? PlaceOver(f, s) : End::Walks;
        if (over != End::None)
        {
            s.feet = FeetMemory(f, s);
            FreeFeetRules::Way const* const way = FreeFeetRules::Choose(f.feet, s.feet, f.at, f.nowMs);
            if (walks || way)
                Ends(over);
            if (!way)
                return false;
            Place place;
            place.found = true;
            place.at = way->to;
            place.from = f.at;
            place.walk = Yards(f.at, way->to);
            Take(Stance::Feet, WhyWalks(), place);
            s.feet.direction =
                SteeringRules::Scale(SteeringRules::Sub(place.at, f.at), 1.0f / std::max(0.001f, place.walk));
        }
        s.feet.directionMs = Stamp(f.nowMs);
        r.stopsReach = true;
        Give(NEAR_RADIUS);
        return true;
    }

    Why WhyWalks() const
    {
        Why why = Why::Shot;
        for (FreeFeetRules::Enemy const& enemy : f.feet.enemies)
        {
            if (FreeFeetRules::InReach(enemy, f.at))
                return Why::Reach;
            if (enemy.melee && enemy.attacks)
                why = Why::Chaser;
        }
        return why;
    }

    // Why a step out is over. Once the control goes off nothing but its cast counts
    End OutEnds() const
    {
        Out const& out = f.out;
        if (out.cast && !Wrong(Mutant::OutStays))
            return f.casting ? End::None : End::Went;
        if (!s.outHolds && f.servedPct < (Wrong(Mutant::OutSoonNeeded) ? PATIENT_LINE_PCT : OUT_NEEDED_PCT) &&
            !Wrong(Mutant::OutPastPatient))
            return End::Needed;
        if (f.mayHide && f.cast.caster && WorthHiding(f.cast) && !Answered(s, f.cast, f.nowMs) &&
            !Wrong(Mutant::OutStaysInCast))
            return End::Hides;
        if (f.backSteps && !Wrong(Mutant::OutStaysStruck))
            return End::Kites;
        if (f.carried && !Wrong(Mutant::OutCarried))
            return End::Moved;
        if (out.target != s.outTarget && !Wrong(Mutant::OutForgetsWish))
            return End::Gone;
        if (f.nowMs - s.sinceMs >= (s.outHolds ? HOLD_MAX_MS : OUT_MAX_MS) && !Wrong(Mutant::OutForever))
            return End::Long;
        if (out.shut && !out.there && !Wrong(Mutant::OutInDanger))
            return End::Shut;
        return out.fails && !out.there && !OutServes() && !Wrong(Mutant::OutToBare) ? End::Failed : End::None;
    }

    void GiveOut()
    {
        r.stopsReach = true;
        Give(NEAR_RADIUS);
        if (f.out.cast || (f.out.there && !Wrong(Mutant::OutRunsOn)))
        {
            r.entry.x = f.at.x;
            r.entry.y = f.at.y;
        }
    }

    // True: a step out begins or goes on, or the bot has its place back
    bool StepsOut()
    {
        if (s.stance == Stance::StepOut)
        {
            End const end = OutEnds();
            if (end != End::None)
            {
                Ends(end);
                return Returns();
            }
            if (f.out.fails && OutServes())
                s.place = f.out.place;
            s.outSpell = f.out.target ? f.out.spell : s.outSpell;
            GiveOut();
            return true;
        }
        if (!MayStepOut(f, s) || !f.out.target || (f.out.there && !Wrong(Mutant::OutInSight)) || !OutServes() ||
            (f.out.place.walk > (f.outHolds ? HOLD_WALK_YARDS : OUT_WALK_YARDS) && !Wrong(Mutant::OutFar)))
            return false;
        // From so far off the way back is the ordinary one: the walk on free feet, or the reach of whom it heals
        s.home = s.stance == Stance::Near && !f.outHolds ? s.place : Place{};
        s.outHolds = f.outHolds;
        Ends(End::Steps);
        Take(Stance::StepOut, f.out.inReach ? Why::OutOfSight : Why::OutOfReach, f.out.place);
        s.hidesFrom = 0;
        s.outTarget = f.out.target;
        s.outSpell = f.out.spell;
        GiveOut();
        return true;
    }

    // Back to the place the bot stepped out of: the search would keep it from one more walk so soon (`offRestMs`,
    // `farRestMs`), and what it was chosen for still holds. One that no longer serves ends at its next look
    bool Returns()
    {
        bool const anchored = f.watched != Watched::None && f.anchorId && f.budget > 0.0f;
        if (!s.home.found || !anchored || f.heldShut || f.backSteps || IsLeft(s, s.home.at) ||
            Wrong(Mutant::OutForgetsHome))
            return false;
        Place home = s.home;
        home.walk = std::max(OUT_WALK_YARDS, Yards(f.at, home.at));
        Take(Stance::Near, Why::Back, home);
        GiveNear();
        return true;
    }

    // The melee limit. True: it has the bot
    bool Limits()
    {
        // The target of a bot with a named place is let go by its owner's rule, not here
        if (named && !Wrong(Mutant::NamedChases))
        {
            if (Circling(s))
                Ends(End::Lost);
            return false;
        }
        if (Circling(s))
        {
            End const end = PlaceEnds(!f.healerSaw.found);
            if (end != End::None || !f.circled)
            {
                Ends(end != End::None ? end : f.waited ? End::Long : End::Better);
                return false;
            }
        }
        else
        {
            bool const melee = f.role == FightPlaceRules::Role::Melee || f.role == FightPlaceRules::Role::Tank;
            // One that is held or carried off begins no stance: that would break the engine's move off (BreakPath)
            bool const held = (!f.canMove || f.carried) && !Wrong(Mutant::LimitsHeld);
            if (!melee || held || !f.circled || f.backSteps || !f.healerSaw.found || !f.enemyPlayer ||
                IsLeft(s, f.healerSaw.at) || TooFar(f.healerSaw))
                return false;
            Ends(End::Better);
            Take(Stance::Near, Why::Circler, f.healerSaw);
        }
        r.stopsReach = true;
        GiveNear();
        return true;
    }

    bool Free(FightCoverRules::Stand const& stand) const
    {
        return stand.place.found && !IsLeft(s, stand.place.at) && !TooFar(stand.place);
    }

    // To the named place itself: the bot has left it, or no stand near the bot serves
    bool GoesBack()
    {
        // A goal, not a find of the search: places left on the way behind a moving mate do not count against it
        bool const left = Wrong(Mutant::NamedRests) ? IsLeft(s, f.spot.at) : NearLeft(s, f.spot.at);
        if (!named || !f.spot.found || left || Wrong(Mutant::NamedStaysAway))
            return false;
        Take(Stance::Near, Why::Returns, f.spot);
        GiveNear();
        return true;
    }

    // On the way there the first stand that serves is taken, or where the bot stands, if that does
    bool Settles()
    {
        if (s.why != Why::Returns || !f.searched || Wrong(Mutant::NamedSettles))
            return false;
        bool const best = Free(f.best);
        if (!best && !(Free(f.here) && WellHere()))
            return false;
        Ends(End::Better);
        Take(Stance::Near, Why::Named, best ? f.best.place : f.here.place);
        return true;
    }

    // The bot is at the stand of its named place: told once, until it was off it
    void Arrival()
    {
        if (s.stance != Stance::Near || s.why != Why::Named)
            return;
        float const yards = Yards(f.at, s.place.at);
        r.arrived = !s.there && yards <= NEAR_RADIUS + FightCoverRules::CELL_YARDS;
        s.there = r.arrived || (s.there && yards <= NAMED_LEFT_YARDS);
    }

    void Near()
    {
        bool const anchored = f.watched == Watched::Spot || (f.watched != Watched::None && f.anchorId);
        bool const wanted = named || f.budget > 0.0f;
        bool failed = false;
        // A place whose end is noted already (a hide's, a circler's) is no longer held
        if (s.stance == Stance::Near && r.ended == End::None)
        {
            Arrives();
            End end = PlaceEnds(!anchored || !wanted);
            if (end == End::None)
            {
                s.sees = f.anchorId;
                s.hidesFrom = f.mainEnemy;
                if (Settles())
                    return GiveNear();
                bool const loose = Wrong(Mutant::NoHold);
                bool const better = !Quiet() && f.searched && f.heldAsked && (named || f.mainEnemy || f.keepsOff) &&
                                    (loose || f.nowMs - s.placedMs >= PLACE_HOLD_MS) && Free(f.best) &&
                                    Serves(f.best) && Gains(f.held) && MayGo(f.best.place) &&
                                    Yards(f.best.place.at, s.place.at) > SAME_PLACE_YARDS;
                if (better)
                {
                    Ends(End::Better);
                    Goes(f.held, Why::Better);
                }
                GiveNear();
                return;
            }
            Ends(end);
            failed = end == End::Shut || end == End::Moved || end == End::Failed;
        }
        if (!wanted)
            return Open(Why::Off);
        if (!anchored)
            return Open(Why::NoAnchor);
        if (Quiet() && !Wrong(Mutant::NearPulls))
            return Open(Why::Rest);
        if (!f.mainEnemy && !f.keepsOff && !named)
            return Open(Wrong(Mutant::BlamesCover) ? Why::NoCover : Why::NoShooter);
        // The search looks round the bot: from outside the radius it goes back at once
        if (named && !f.inRange && !(f.searched && Free(f.best)) && GoesBack())
            return;
        if (!f.searched)
            return Open(Why::NoCover);
        bool const here = Free(f.here) && HealerServes(f.here) && WellHere();
        bool const covers = Free(f.best) && Serves(f.best);
        bool const best = covers && MayGo(f.best.place);
        // Where it stands unless a gain waits elsewhere: else the hold's end would move it a second time. A named place
        // that gives no cover is held all the same
        bool const gains = Wrong(Mutant::NoHold) ? f.best.cost <= f.here.cost - f.gain : Gains(f.here);
        if (here && !(best && gains))
            Take(Stance::Near, named ? Why::Named : Why::Here, f.here.place);
        else if (best && (gains || named))
            Goes(f.here, failed ? Why::Failed : Why::Better);
        else if (GoesBack())
            return;
        else
        {
            // One beyond the walk that allows now is not asked for (WalkNow), only seen in the sweep
            bool const farther = f.best.farther <= f.here.cost - f.gain && !Wrong(Mutant::HidesTheWalk);
            return Open((covers && gains && !best) || farther ? Why::Rest : Why::NoCover);
        }
        GiveNear();
    }

    void Run()
    {
        // Noted in every step: the enemy player may come after the order
        bool const ordered = f.ordered && !Wrong(Mutant::IgnoresOrder);
        if (ordered)
            s.restUntilMs = Stamp(f.nowMs + ORDER_REST_MS);
        if (!f.steers || (!f.enemyPlayer && !named && !Wrong(Mutant::StandsAlone)))
        {
            Ends(End::Fight);
            return Open(Why::NoEnemy);
        }
        if (ordered)
        {
            Ends(End::Order);
            return Open(Why::Rest);
        }
        if ((s.stance == Stance::Behind && Hides()) || (s.stance == Stance::Circle && Circles()))
            return;
        if (s.restUntilMs)
            return Open(Why::Rest);
        bool const hides = f.role == FightPlaceRules::Role::Healer || f.role == FightPlaceRules::Role::Ranged;
        if ((f.enemyPlayer && hides && (Decides() || CircleBegins() || StepsOut())) || Limits() ||
            (f.enemyPlayer && Walks()))
            return;
        Near();
        r.stopsReach = Wrong(Mutant::NearStopsReach) && s.stance == Stance::Near;
    }
};

// One step (§1.3)
inline Result Step(Facts const& facts, State const& kept)
{
    Stepper step(facts, kept);
    step.Run();
    step.Arrival();
    return step.r;
}

// ---- What a fight's stances came to (§1.14) ----

struct Tally
{
    std::array<std::uint32_t, static_cast<std::size_t>(Stance::Count)> ms{};
    std::uint32_t exitMs = 0;  // with an exit within the budget where the bot stood
    std::uint32_t hides = 0;
    std::uint32_t broken = 0;
    std::uint32_t landed = 0;
    std::array<std::uint32_t, static_cast<std::size_t>(Stay::Count)> stays{};
    std::uint32_t awayMs = 0;  // a member under the line out of the bot's sight because of a hide
    std::uint32_t hidMs = 0;   // the last step behind cover; 0: none
    std::uint32_t circles = 0;
    std::uint32_t strikes = 0;      // on them
    std::uint32_t circleCasts = 0;  // casts with a cast time begun on them
    std::uint32_t outs = 0;         // steps out for a control ...
    std::uint32_t outCasts = 0;     // ... and those in which one went off
    bool casting = false;           // in the last step
};

// One step, `ms` after the one before. `anchorSeen`: the bot sees whom it watches
inline void Count(Tally& tally, State const& was, Facts const& f, Result const& r, bool anchorSeen, std::uint32_t ms)
{
    tally.ms[static_cast<std::size_t>(was.stance)] += ms;
    if (f.searched && AsksCover(f.budget) && f.here.exitYards <= f.budget)
        tally.exitMs += ms;
    if (was.stance == Stance::Behind)
        tally.hidMs = Stamp(f.nowMs);
    if (tally.hidMs && f.nowMs - tally.hidMs < AWAY_MAX_MS && f.needed && !anchorSeen)
        tally.awayMs += ms;
    else if (was.stance != Stance::Behind)
        tally.hidMs = 0;  // seen again, or nobody needs the bot: the hide has cost what it did
    tally.hides += was.stance != Stance::Behind && r.state.stance == Stance::Behind;
    tally.circles += was.stance != Stance::Circle && r.state.stance == Stance::Circle;
    if (was.stance == Stance::Circle)
    {
        tally.strikes += r.state.strikes - was.strikes;
        tally.circleCasts += f.casting && !tally.casting;
    }
    tally.outs += was.stance != Stance::StepOut && r.state.stance == Stance::StepOut;
    tally.outCasts += r.ended == End::Went;
    tally.casting = f.casting;
    tally.broken += r.ended == End::Broken;
    tally.landed += r.ended == End::Landed;
    if (r.stays != Stay::None)
        ++tally.stays[static_cast<std::size_t>(r.stays)];
}
}  // namespace FightStandRules

#endif
