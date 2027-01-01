/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ESCAPERULES_H
#define _PLAYERBOT_ESCAPERULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

#include "PictureRules.h"
#include "TakeRules.h"
#include "WorthRules.h"

// The fight judgement and the flight; part of AwarenessRules.h
namespace AwarenessRules
{
// AW56: the retreat (INTERFACE.md §3.10, AW.46 to AW.56). A bot leaves a fight with creatures that it would not start
// now when running keeps it more health than staying, walks to one point beyond the chasers' leash whose way pulls
// nothing, and the flight ends when the chasers reset. Pure: the caller (Awareness) builds the inputs.

// Tuning values (§3.10 part 2)
// A fall of the bot's health by this share since the last judgement is a new moment of the fight
constexpr double FIGHT_JUDGE_STEP = 0.05;
// The core's leash timer (Creature::GetLeashTimer): 11 s, one more for every 10 levels from level 30
constexpr std::uint32_t LEASH_TIMER_SECONDS = 11;
// The bot's pace where a FightInput gives none: the core's run speed (baseMoveSpeed[MOVE_RUN]), yd/s
constexpr float FLIGHT_RUN_YARDS = 7.0f;

// A creature's leash timer in seconds at its level (at least 1)
constexpr std::uint32_t LeashTimerSeconds(int level)
{
    return LEASH_TIMER_SECONDS + static_cast<std::uint32_t>(std::max(0, std::max(1, level) / 10 - 2));
}

// Whether a fall of the bot's health from the last judgement's to now is a new moment (§3.10 part 1)
constexpr bool FallJudged(float lastPct, float nowPct)
{
    return static_cast<double>(lastPct) - static_cast<double>(nowPct) >= FIGHT_JUDGE_STEP * 100.0 - 1e-6;
}

enum class FightVerdict : std::uint8_t
{
    Stay,
    Leave,
    Count
};

// The moment that asked: the fight's open, a join, a fall of health, a drop of the units fighting the bot (AW17), an
// enemy that could not act at the last judgement acts again (AT5a), a member who fought beside the bot fell or fled
// (AX2)
enum class FightWhy : std::uint8_t
{
    Open,
    Joined,
    Hurt,
    Fewer,
    Acts,
    Mate,
    Count
};

// What the rule judges; each other value answers stay before the rule (§3.10 part 1, Scope)
enum class FightScope : std::uint8_t
{
    Judged,
    Player,    // a player or a player's pet among the enemies: world PvP's flee
    Helped,    // anyone fighting beside the bot: a group's retreat is the dungeon plan's (AW.50)
    Instance,  // an instanced map: no flight there
    Fled,      // a flight runs, or this fight may have none here (FlightClosed)
    Count
};

constexpr char const* Word(FightVerdict verdict)
{
    switch (verdict)
    {
        case FightVerdict::Stay:
            return "stay";
        case FightVerdict::Leave:
            return "leave";
        default:
            return "?";
    }
}

constexpr char const* Word(FightWhy why)
{
    switch (why)
    {
        case FightWhy::Open:
            return "open";
        case FightWhy::Joined:
            return "joined";
        case FightWhy::Hurt:
            return "hurt";
        case FightWhy::Fewer:
            return "fewer";
        case FightWhy::Acts:
            return "acts";
        case FightWhy::Mate:
            return "mate";
        default:
            return "?";
    }
}

// The change of the units fighting the bot that asks the fight judgement again (§3.10 part 1, AW17): a join (an enemy
// entered, or more combat references than at the last tick), else a drop (fewer references: an enemy died, evaded or
// went); Count when nothing changed
constexpr FightWhy UnitsChanged(std::uint32_t lastRefs, std::uint32_t refs, bool entered)
{
    if (entered || refs > lastRefs)
        return FightWhy::Joined;
    return refs < lastRefs ? FightWhy::Fewer : FightWhy::Count;
}

// AX2: a member who stood at the last tick (bit i: the fight's member i lives, is in reach and does not flee) stands no
// more; another moment of the same tick keeps its word. The bits, not their count: one may fall as another comes
static_assert(FIGHT_MEMBERS_MAX <= 8);
constexpr FightWhy MemberFell(FightWhy why, std::uint8_t stood, std::uint8_t stand)
{
    return why == FightWhy::Count && (stood & ~stand) != 0 ? FightWhy::Mate : why;
}

constexpr char const* Word(FightScope scope)
{
    switch (scope)
    {
        case FightScope::Judged:
            return "judged";
        case FightScope::Player:
            return "player";
        case FightScope::Helped:
            return "helped";
        case FightScope::Instance:
            return "instance";
        case FightScope::Fled:
            return "fled";
        default:
            return "?";
    }
}

// A creature that fights the bot now: alive, not evading, on the bot's hostile references
struct FightUnit
{
    std::uint64_t guid = 0;
    std::int16_t levelDiff = 0;
    Rank rank = Rank::Normal;
    float healthPct = 100.0f;
    float homeX = 0.0f;  // the centre of its leash (Awareness::LeashPoint)
    float homeY = 0.0f;
    float x = 0.0f;  // its place (AS11b: the forecast's lead from its home)
    float y = 0.0f;
    // AS28 (AS.43, S1): one the engine keeps at a spell's range (Awareness::CastingOf), its strike reach (that spell's
    // range, else its melee range) and its run pace in yd/s, 0 unknown
    bool casts = false;
    float reachYards = 0.0f;
    float pace = 0.0f;
    Acting acting = Acting::Acts;  // AT4a: one that cannot act is priced for its own kill alone
    float healthRaise = 1.0f;      // AX23: Seen::healthRaise
};

constexpr std::size_t FIGHT_UNITS_MAX = PICTURE_SIZE;

inline PricedUnit PricedOf(FightUnit const& unit)
{
    // AX23: as BaseOf(Seen), or the open fight would be judged easier than its take
    double const base = STRENGTH.rank[std::min(static_cast<std::size_t>(unit.rank), STRENGTH.rank.size() - 1)] *
                        std::sqrt(static_cast<double>(unit.healthRaise));
    return PricedOf(base, unit.levelDiff, unit.healthPct, unit.acting == Acting::Acts);
}

constexpr std::size_t FIGHT_COOLDOWNS_MAX = 4;   // AU22a: a spec has 1 to 4 big Damage rows
constexpr std::uint8_t COOLDOWN_USE_DAMAGE = 0;  // the table row's CooldownUse::Damage (SpecTable.h, not included here)

// AU22a (§3.9): one of the bot's big cooldowns as the caller reads it. `presses`: CooldownRules::Decide answers use on
// item use's knowledge as it stands, a fight not sampled yet asked as hard at its floor length, so only a guarded
// target holds (AU22b); a hold counts nothing
struct FightCooldown
{
    std::uint8_t use = COOLDOWN_USE_DAMAGE;  // the row's CooldownUse
    bool ready = false;                      // off its cooldown
    bool castable = false;
    bool running = false;  // its effect is on the bot already
    bool presses = false;
};

struct FightInput
{
    FightWhy why = FightWhy::Open;
    float healthPct = 100.0f;    // the bot's
    double worth = WORTH_START;  // W, the store's (WorthOf)
    double gear = 1.0;           // AU23b, AX15: GearLevelRules::ConditionFactor now
    // AS.59: the side's pet as in Self (the open fight's pet): its share of the side's maximum health and its health
    float petShare = 0.0f;
    float petPct = 0.0f;
    std::uint8_t playerClass = 0;
    std::uint8_t level = 1;
    std::array<FightUnit, FIGHT_UNITS_MAX> units{};
    std::uint8_t count = 0;
    bool player = false;  // a player or a player's pet among the enemies
    // An ally whose strength is not known fights beside the bot now (its own pet is the bot's side; AU51a, AU51b: a
    // striker the picture does not weigh; a group member or another player is a member)
    bool helped = false;
    bool instanced = false;  // dungeon, raid, battleground or arena
    bool fled = false;       // a flight runs, or none may be taken here (FlightClosed)
    // AS11b: the bot's pace for the forecast (FlightSelf): its speed on foot without a slow, and a slow on it now
    float speed = FLIGHT_RUN_YARDS;
    float slowShare = 0.0f;
    std::uint32_t slowMs = 0;
    float x = 0.0f;  // AS28: the bot's place, from which a caster's reach is measured
    float y = 0.0f;
    std::uint64_t target = 0;  // AT5a: the bot's target (FightTargetOf), 0 none
    // AT5a: the finishing wait this fight has had (KeptWait): the unit it began on (0: none) and the time since then
    std::uint64_t waitTarget = 0;
    std::uint32_t waitedMs = 0;
    // AU22a: the bot's big cooldowns, the first cooldownCount (AU22b: the table's big Damage rows, FightInputOf)
    std::array<FightCooldown, FIGHT_COOLDOWNS_MAX> cooldowns{};
    std::uint8_t cooldownCount = 0;
    // AU51a: the units beside the bot, the first memberCount (AU51b: FightInputOf, from the picture)
    std::array<FightMember, FIGHT_MEMBERS_MAX> members{};
    std::uint8_t memberCount = 0;
};

static_assert(FIGHT_UNITS_MAX <= 32, "FightAnswer::still holds one bit per chaser");

struct FightAnswer
{
    FightVerdict verdict = FightVerdict::Stay;
    FightWhy why = FightWhy::Open;
    FightScope scope = FightScope::Judged;
    double stayEnd = 0.0;            // the side's health as a share at the end of staying, h - S; signed (AS.59)
    double leaveEnd = 0.0;           // and at the end of a flight, h - ownShare x C
    double ownShare = 1.0;           // AS.59: the bot's maximum health over the side's (1 with no pet)
    double petPart = 0.0;            // and the pet's health as a share of the side's (0 with no pet)
    std::uint32_t theirs = 0;        // the units' price (PriceOf), thousandths
    std::uint32_t ours = 0;          // the bot's worth at its side's health less RESERVE, thousandths
    double cost = 0.0;               // C, the forecast's loss until the chasers' resets as a share of health
    std::uint32_t timerSeconds = 0;  // T, the highest leash timer among the chasers
    std::array<std::uint64_t, FIGHT_UNITS_MAX> chasers{};  // the units' guids, ascending
    std::uint8_t chaserCount = 0;
    bool finishing = false;   // AT5a: a leave that waits for the kill of the bot's target (the verdict is stay)
    std::uint32_t still = 0;  // AT5a: the chasers (bit i: chasers[i]) that could not act, watched for the edge `acts`
    bool owed = false;        // AU22b: a stay the counted cooldowns make: without them the same input leaves

    bool operator==(FightAnswer const&) const = default;
};

// The chasers: the fight's units, their guids ascending (both the answer and the goal hold them so)
inline std::uint8_t ChasersOf(FightInput const& fight, std::array<std::uint64_t, FIGHT_UNITS_MAX>& out)
{
    std::uint8_t const count = static_cast<std::uint8_t>(std::min<std::size_t>(fight.count, FIGHT_UNITS_MAX));
    for (std::uint8_t i = 0; i < count; ++i)
        out[i] = fight.units[i].guid;
    std::sort(out.begin(), out.begin() + count);
    return count;
}

// AX4: the bot's target in its fight: its victim, else its selection when that is one of the fight's units, else 0
// (a caster with itself or a friend selected aims at none, and no cooldown is held for a target it has not)
inline std::uint64_t FightTargetOf(std::uint64_t victim, std::uint64_t selection, FightInput const& fight)
{
    if (victim)
        return victim;
    std::size_t const count = std::min<std::size_t>(fight.count, FIGHT_UNITS_MAX);
    for (std::size_t i = 0; i < count; ++i)
        if (fight.units[i].guid == selection)
            return selection;
    return 0;
}

// T: the highest leash timer among the fight's units, each at the bot's level plus its difference
inline std::uint32_t FlightTimerSeconds(FightInput const& fight)
{
    std::uint32_t timer = 0;
    std::size_t const count = std::min<std::size_t>(fight.count, FIGHT_UNITS_MAX);
    for (std::size_t i = 0; i < count; ++i)
        timer = std::max(timer, LeashTimerSeconds(static_cast<int>(fight.level) + fight.units[i].levelDiff));
    return timer;
}

// The clock of a flight, taken at its take (§3.10 part 3): when it began, the bound it ends at the latest, and how many
// creatures chased the bot
struct FlightClock
{
    std::uint32_t takeMs = 0;
    std::uint32_t boundMs = 0;
    std::uint8_t chaserCount = 0;
};

// LT1b: the bot's own way back. A player in a camp runs back over the ground it crossed a moment ago (it feeds the
// flight's entry, FlightTrailStep). A place is kept each TRAIL_STEP_YARDS walked on one map, the last TRAIL_POINTS of
// them
constexpr std::size_t TRAIL_POINTS = 8;
constexpr float TRAIL_STEP_YARDS = 10.0f;
constexpr std::uint32_t TRAIL_AGE_MS = 120000;

struct TrailPoint
{
    float x = 0.0f;
    float y = 0.0f;
    std::uint32_t ms = 0;
};

struct Trail
{
    std::array<TrailPoint, TRAIL_POINTS> points{};  // a ring: `next` is the slot the next place takes
    std::uint8_t count = 0;
    std::uint8_t next = 0;
    std::uint32_t mapId = 0;
};

// Keeps the place once the bot stands TRAIL_STEP_YARDS or more from the newest kept one; another map starts it again
inline void KeepOnTrail(Trail& trail, std::uint32_t mapId, float x, float y, std::uint32_t nowMs)
{
    if (trail.count && trail.mapId != mapId)
        trail = Trail{};
    if (trail.count)
    {
        TrailPoint const& newest = trail.points[(trail.next + TRAIL_POINTS - 1) % TRAIL_POINTS];
        if (PlanarDistance(newest.x, newest.y, x, y) < TRAIL_STEP_YARDS)
            return;
    }
    trail.mapId = mapId;
    trail.points[trail.next] = TrailPoint{x, y, nowMs};
    trail.next = static_cast<std::uint8_t>((trail.next + 1) % TRAIL_POINTS);
    trail.count = static_cast<std::uint8_t>(std::min<std::size_t>(trail.count + 1u, TRAIL_POINTS));
}

// The flight on the layer (AS11a; INTERFACE.md §19.2, AS.26, AS.27): its entries, the forecast of the chasers' reset,
// the take and the ends

#ifdef AWARENESS_FLIGHT_MUTANTS
// The selftest's wrong rules (PLAN AS11a), switched at run time; none of it exists outside the test's build
enum class FlightMutant : std::uint8_t
{
    None,
    SlowForEver,    // a slow on the bot counted for the whole forecast
    TimerFromBlow,  // the timer restarted by the chaser's own blows (a chaser within its strike reach of the bot)
    HomeAsRange,    // AS27b's wrong rule: a chaser's home stays a ranked range (the leash radius), not the filter
    PullFromNow,    // a pulled creature costs from its pull, its head start not counted
    PullDelaysAll,  // a pull's head start delays every chaser's cost
    PullChasedFromBehind,  // AS27b's as-built catch-up: a straight chase from the pass at the pace difference
    CasterAsMelee,         // AS28: a chaser that casts priced as a melee chaser, whatever its pace
    // PLAN AS13's wrong rules of the danger after a flight (RaisesDanger)
    DangerFirstFlight,  // danger raised on the first flight
    DangerEveryFlight,  // danger raised at every flight
    // AS.37's wrong rules of an order's danger (RaisesDanger, RaiseForOrder)
    DangerStretchOnly,    // wait_out and no_target raised only inside a careful stretch, as fled_twice is
    DangerTwicePerOrder,  // an order's danger raised (and rowed) at every ask, not once per order
    // AS.58's wrong rules of the recovery: it waits without end (RecoveryStep)
    RecoverNoNet,        // no net
    RecoverNetFromFlag,  // the net counts only once the combat flag has fallen, a moment that may never come
    // AU5b's wrong rule of the take's call (CallChain): the call stops after the target's own hop
    CallOneHop,
    // AU5c's wrong rules of the call asked as if the bot were seen (AnswersAsSeen)
    HiddenAsEngine,  // AU5b's rule: the hidden bot asked with the engine's sight, so its helpers are not counted
    SightIgnored,    // the sight clause dropped whole, so a bot the callee could never see (another phase) counts
    // awareness-supervised AV6a's wrong rules of a run past
    PassHomeKept,       // the chaser's home stays the filter
    PassNothingBehind,  // no filter row at all
    PassPointsReached,  // a point is passed only within FLIGHT_TRAIL_YARDS of it
    PassLivesOnly,      // it begins when the bot lives, whatever health is left
    PassOpensStretch,   // one that shook the creature off counts as a lost fight
    // AX28's wrong rules of the dead
    GraveNearestNow,  // the healer's grave is the nearest to where the ghost stands now
    LookKeepsClock,   // the walk that becomes the look keeps the failed walk's clock
    // AX2's wrong rules of a fight's next flight (FlightClosed)
    AgainAnywhere,  // the distance from the takes not asked
    BoundAsReset,   // a flight that ran its full time forbids no other
    FirstTakeKept,  // the lesson reads the fight's first take (NoteTake)
    // AX28a's wrong rules of a flight's own moment
    OpenKeepsTake,       // a fight that opens in a flight keeps the take of the fight before (OpenInFlight)
    TeleportKeepsTrail,  // the trail outlives a teleport on one map (TrailAtTeleport)
    // water-movement WM13's wrong rules of a flight's water
    WaterFromSwimmer,  // one chaser that stays out of water is enough
    WaterPastChaser,   // water that a chaser is nearer to
    // awareness-7 AZ12's wrong rules of the turn (JudgeTurn)
    TurnNoMargin,      // it turns as soon as the leave no longer holds
    TurnMembersWhole,  // the members' strengths added to the bot's own, as the turn did before
    // awareness-7 AZ21d's wrong rules of a flight on one spot (OnOneSpot)
    SpotFromTake,   // the distance measured from the take
    SpotWayWalked,  // the way walked counted in place of the distance
    SpotAgain,      // the fight may have another flight after it
    // awareness-8 BA1a's wrong rules of a flight's free way (FreeWay)
    WayChasersShut,    // the chasers' own circles shut a way
    WayGroundUnasked,  // the ground not asked
    WayHomeForgotten,  // a way may lead to the chasers' homes
    WayLookUnspaced,   // awareness-8 BA1b: the next look needs no time after the last
    WayAnyHeight,      // awareness-8 BA1b: a creature far above or below a way shuts it
    WayShortestTaken,  // awareness-9 BE10: of the ways the ground ends, the shortest
    WayEndUnseen,      // awareness-9 BE10: a way the ground ends is not looked past at its end
};
inline FlightMutant flightMutant = FlightMutant::None;
#endif

// AX28a: a near teleport of at most this many yards is a leap (Blink, 20 yd): the way back still leads on from it
constexpr float LEAP_YARDS = 30.0f;

// A teleport of the bot, `yards` far on its map or to another place (`elsewhere`): beyond a leap it empties the trail
inline void TrailAtTeleport(Trail& trail, bool elsewhere, float yards)
{
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::TeleportKeepsTrail)
        return;
#endif
    if (elsewhere || yards > LEAP_YARDS)
        trail = Trail{};
}

// AU5b (AU.15): how far a take follows the engine's calls (CallChain): the target's own call at its place (the flight's
// turn), or every creature the calls can reach (the take)
enum class CallReach : std::uint8_t
{
    OneHop,
    Chain
};

// AU5b (AU.15): the creatures the engine's calls bring into a fight on `target`, each once, in the order they are
// reached. The target calls at its place as it enters the fight (CallAssistance) and again from where it stands later
// (F5): with `fromBot` also from the bot's place, where it runs when the bot opens from range; a caster that may stand
// or close in (F8) is covered by the union of the two places. A creature called calls in turn from its own place (F4),
// so the chain asks a joiner's neighbours from the joiner's picture place. The place part is WouldAssistByPlace (wider
// than the engine's centre-to-centre test, never narrower); the engine's part is `asks(caller, callee, atBot)`: may the
// slot `callee` answer the call of the slot `caller` (`atBot`: the caller standing at the bot's place), asked once per
// pair that passes the place part. The list is its own queue and a creature enters it once, so the chain ends within
// the picture's size and asks fewer than count x count pairs. OneHop is the target's call at its place alone, as the
// engine's call at the target was read before AU5b. AZ10: a neutral helper comes to the fight's place (the target's or
// the bot's), by nobody's call, so one that joined brings none of them
template <typename Asks>
inline UnitList CallChain(Picture const& picture, std::int16_t target, float radius, CallReach reach, bool fromBot,
                          Asks&& asks)
{
    UnitList joiners;
    if (target < 0 || target >= picture.count)
        return joiners;
    std::uint32_t counted = UnitBit(static_cast<std::size_t>(target));
    auto callFrom = [&](Seen const& place, std::int16_t caller, bool atBot)
    {
        for (std::size_t i = 0; i < picture.count; ++i)
        {
            if ((counted & UnitBit(i)) || !WouldAssistByPlace(picture.units[i], place, radius))
                continue;
            bool joinerCalls = caller != target;
#ifdef AWARENESS_FLIGHT_MUTANTS
            joinerCalls = joinerCalls && neutralMutant != NeutralMutant::JoinerCalls;
#endif
            if (joinerCalls && picture.units[i].side != Side::Enemy)
                continue;
            if (asks(caller, static_cast<std::int16_t>(i), atBot))
            {
                counted |= UnitBit(i);
                joiners.refs[joiners.size++] = static_cast<std::int16_t>(i);
            }
        }
    };
    Seen const& aim = picture.units[target];
    callFrom(aim, target, false);
    if (reach == CallReach::OneHop)
        return joiners;
    if (fromBot)
    {
        Seen atBot = aim;
        atBot.x = picture.self.x;
        atBot.y = picture.self.y;
        atBot.z = picture.self.z;
        callFrom(atBot, target, true);
    }
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::CallOneHop)
        return joiners;
#endif
    for (std::uint8_t head = 0; head < joiners.size; ++head)
    {
        std::int16_t const caller = joiners.refs[head];
        callFrom(picture.units[caller], caller, false);
    }
    return joiners;
}

// AU5c (AU.15): the clauses of the engine's assist test (Creature::CanAssistTo with its faction check, in its order),
// each read by the caller from the creatures: may `callee` answer `caller`'s call for help against the enemy (the bot)
struct AssistClauses
{
    bool aggressive = false;      // REACT_AGGRESSIVE
    bool alive = false;           // alive
    bool evading = false;         // the callee in evade mode
    bool enemyEvading = false;    // the enemy a creature in evade mode
    bool civilian = false;        // a civilian
    bool unselectable = false;    // NON_ATTACKABLE or NOT_SELECTABLE, or immune to NPCs
    bool engaged = false;         // in a fight already
    bool owned = false;           // a charmer or an owner
    bool ignoresCalls = false;    // CREATURE_FLAG_EXTRA_IGNORE_ALL_ASSISTANCE_CALLS
    bool answersFaction = false;  // the caller's faction, and that faction responds to a call for help
    bool hostile = false;         // hostile to the enemy
    bool sees = false;            // CanSeeOrDetect(enemy)
    bool seesUnhidden = false;    // CanSeeOrDetect(enemy, ignoreStealth): stealth and invisibility left out
};

// AU5c: the engine's answer (`asIfSeen` false), or the answer as if the bot were seen: a take judged while the bot is
// stealthed or invisible counts the helpers the engine would call once its attack has broken that state (AU5c's fact:
// the hidden bot's helpers are refused by the sight clause, and join the fight it opens). Only the sight clause
// changes; a bot the callee could not see unhidden (another phase or map) still counts no helper
inline bool AnswersAsSeen(AssistClauses const& c, bool asIfSeen)
{
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::HiddenAsEngine)
        asIfSeen = false;
    bool sight = asIfSeen ? c.seesUnhidden : c.sees;
    if (flightMutant == FlightMutant::SightIgnored && asIfSeen)
        sight = true;
#else
    bool const sight = asIfSeen ? c.seesUnhidden : c.sees;
#endif
    return c.aggressive && c.alive && !c.evading && !c.enemyEvading && !c.civilian && !c.unselectable && !c.engaged &&
           !c.owned && !c.ignoresCalls && c.answersFaction && c.hostile && sight;
}

// AZ10: may a creature neutral to the bot, near a target neutral to it, join the bot's fight with that target? The
// bot's blow makes no neutral hostile, so CanAssistTo refuses them all. They come by sight
// (Creature::_IsTargetAcceptable, asked by CanStartAttack): a neutral player whose victim is a friend is a target. How
// near is Seen::sightJoinYards
struct SightJoinClauses
{
    bool friendly = false;  // to the target
    bool free = false;      // alive, not evading, not engaged
    bool owned = false;     // a charmer or an owner
    bool sees = false;      // CanSeeOrDetect(enemy, ignoreStealth): the bot's blow breaks its stealth
};

inline bool JoinsBySight(SightJoinClauses const& c)
{
    bool friendly = c.friendly;
#ifdef AWARENESS_FLIGHT_MUTANTS
    friendly = friendly || neutralMutant == NeutralMutant::EveryNeutral;
#endif
    return friendly && c.free && !c.owned && c.sees;
}

// AU5b: the bot opens from range unless it fights in melee (a tank or a melee role); a role the picture cannot tell
// counts as from range, which can only add the bot's place to the call (CallChain's `fromBot`)
constexpr bool OpensFromRange(Role role) { return role != Role::Melee && role != Role::Tank; }

// The core's CreatureLeashRadius (30): a creature farther than this from its home (planar, its own place) gives up
// once its timer has run (Creature::CanCreatureAttack)
constexpr float FLIGHT_LEASH_RADIUS_YARDS = 30.0f;
// Tuning value: the trail's entry is met within this many yards of its point, and the point before it is taken
constexpr float FLIGHT_TRAIL_YARDS = 3.0f;
// The ready tools a forecast counts (AS.28; AS12b fills the list)
constexpr std::size_t FLIGHT_TOOLS_MAX = 8;
// A length the bot never covers (no speed)
constexpr std::uint32_t FLIGHT_NEVER_MS = 0xFFFFFFFFu;

// The flight's rows of the layer's rank table, highest first; AS11b maps them into Steering::Rank below the layer's
// default keep-out (AS.26 (1))
enum class FlightRank : std::uint8_t
{
    Home,   // AS.40: each chaser's home as the filter (AwayFrom): no range, measured at no rank
    Reach,  // AS.26 (3): farther than each chaser's strike reach or shooting range
    Trail,  // AS.26 (4), AS.7: within FLIGHT_TRAIL_YARDS of the next point of the way the bot came
    Count
};

enum class FlightAnchor : std::uint8_t
{
    Unit,
    Point
};

enum class FlightKind : std::uint8_t
{
    FartherThan,
    Within,
    AwayFrom  // AS.39, AS.40: the bot flees from this home (Steering's Kind::AwayFrom, the filter)
};

// One entry of the flight: Steering::Entry's shape (SteeringRules.h), which AS11b converts it to
struct FlightEntry
{
    FlightAnchor anchor = FlightAnchor::Point;
    std::uint64_t unitId = 0;
    float x = 0.0f;
    float y = 0.0f;
    FlightKind kind = FlightKind::FartherThan;
    float range = 0.0f;
    FlightRank rank = FlightRank::Count;
    std::uint32_t endsAtMs = 0;
};

struct FlightEntries
{
    std::array<FlightEntry, 2 * FIGHT_UNITS_MAX + 1> entries{};
    std::uint8_t count = 0;
};

// A creature that fought the bot at the take, or joined since
struct FlightChaser
{
    std::uint64_t guid = 0;
    float x = 0.0f;  // its place
    float y = 0.0f;
    float homeX = 0.0f;  // where it gives up from: a patrol's reset point, else its home
    float homeY = 0.0f;
    float reachYards = 0.0f;  // its strike reach, or its shooting range for one that attacks from range
    bool fightsBot = true;    // one that fights someone else gets no entry and counts in no forecast
    std::uint32_t timerSeconds = LEASH_TIMER_SECONDS;  // LeashTimerSeconds of its template's minlevel, as the core
    std::uint32_t lastStrikeMs = 0;  // the bot's last strike on it: the take, or a later tool that damaged it
    double costPerSecond = 0.0;      // the share of the bot's health it costs per second while it chases
    // A pull (AS.41, AS27b): the ms from its pull (lastStrikeMs) until it has caught up with the bot, FLIGHT_NEVER_MS
    // never; 0 for a chaser that fights the bot, which costs from now
    std::uint32_t catchMs = 0;
    // AS28 (AS.43): one the engine keeps at a spell's range (reachYards is then that range) and its run pace in yd/s,
    // 0 unknown (FlightKeepsRange); a pull keeps both unset, its price is its catch-up (AS.41)
    bool casts = false;
    float pace = 0.0f;
    bool entersWater = true;  // WM13: Creature::CanEnterWater; one that does not gives a bot in water up
};

struct FlightChasers
{
    std::array<FlightChaser, FIGHT_UNITS_MAX> units{};
    std::uint8_t count = 0;
};

enum class FlightToolKind : std::uint8_t
{
    Hold,    // a root, stun, fear or disorient on a chaser: it costs nothing for its length
    Speed,   // the bot's speed raised by `amount` (a share) for its length
    Health,  // a shield or heal: `amount` of the bot's health as a share
    Strike,  // AS12b: a hostile spell on a chaser that holds nothing (a snare, a knock back): its timer restarts
    Free,    // AS12b: a get-free tool: the slow or root on the bot ends at once
};

// A ready tool, counted as used at once (AS.28). AS12b (AS.36, tentative; one place to change it): a tool that
// `strikes` restarts its chaser's timer at the cast, as the core restarts it for any hostile spell that hits a creature
// (Spell.cpp, Unit::AtTargetAttacked); one that `pauses` (a stun, fear or disorient) also holds that timer still for
// `ms`, as Creature::Update extends the leash while UNIT_STATE_LOST_CONTROL; a root does not pause it. A hold read
// after its cast (no strike) leaves the timer to the chaser's own last strike
struct FlightTool
{
    FlightToolKind kind = FlightToolKind::Hold;
    std::uint8_t chaser = 0;  // Hold and Strike: the chaser's index in FlightChasers
    std::uint32_t ms = 0;     // Hold and Speed: its length from now
    float amount = 0.0f;
    bool strikes = false;
    bool pauses = false;
};

struct FlightTools
{
    std::array<FlightTool, FLIGHT_TOOLS_MAX> tools{};
    std::uint8_t count = 0;
};

// AS31: the casts of a flight by spell, the end's `Retreat tool` rows. A spell past the list is not noted (the gate
// lets only tools, heals and survive actions through, so a flight uses few)
constexpr std::size_t FLIGHT_CASTS_MAX = 8;

struct FlightCasts
{
    std::array<std::uint32_t, FLIGHT_CASTS_MAX> spells{};
    std::array<std::uint16_t, FLIGHT_CASTS_MAX> casts{};
    std::uint8_t count = 0;
};

constexpr void NoteFlightCast(FlightCasts& flight, std::uint32_t spell)
{
    std::size_t i = 0;
    while (i < flight.count && flight.spells[i] != spell)
        ++i;
    if (i == FLIGHT_CASTS_MAX)
        return;
    if (i == flight.count)
    {
        flight.spells[i] = spell;
        ++flight.count;
    }
    ++flight.casts[i];
}

// A tool onto the list; false when the list is full
constexpr bool AddFlightTool(FlightTools& tools, FlightTool const& tool)
{
    if (tools.count >= FLIGHT_TOOLS_MAX)
        return false;
    tools.tools[tools.count++] = tool;
    return true;
}

// The bot as the forecast reads it
struct FlightSelf
{
    float x = 0.0f;
    float y = 0.0f;
    double health = 1.0;       // a share of its maximum
    float speed = 0.0f;        // yd/s on foot, a slow on it not counted
    float slowShare = 0.0f;    // the share of its speed a slow on it takes (1 for a root)
    std::uint32_t slowMs = 0;  // and the slow's remaining length; no slow to come is assumed
};

// Per chaser the ms until it resets, and whether the bot lives through those resets
struct FlightForecast
{
    std::array<std::uint32_t, FIGHT_UNITS_MAX> resetMs{};  // from now; 0 for a unit that does not fight the bot
    std::uint32_t nextResetMs = 0;                         // the soonest among the chasers that fight the bot
    std::uint32_t lastResetMs = 0;                         // and the latest
    std::uint8_t chasing = 0;                              // the chasers that fight the bot
    std::uint8_t pulled = 0;                               // the pulls counted (AS.41)
    double lost = 0.0;       // the health share the chasers cost, each until its own reset
    double healthEnd = 0.0;  // the bot's health and its tools' less `lost`
    bool lives = false;      // healthEnd above 0
};

// The bot's speed at `atMs` from now: less a slow's share while it lasts, raised by the strongest speed tool running
inline double FlightPaceAt(FlightSelf const& self, FlightTools const& tools, double atMs)
{
    double pace = std::max(0.0f, self.speed);
    bool slowed = atMs < self.slowMs;
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::SlowForEver)
        slowed = self.slowMs > 0;
#endif
    if (slowed)
        pace *= 1.0 - std::clamp(static_cast<double>(self.slowShare), 0.0, 1.0);
    double boost = 0.0;
    for (std::size_t i = 0; i < std::min<std::size_t>(tools.count, FLIGHT_TOOLS_MAX); ++i)
        if (tools.tools[i].kind == FlightToolKind::Speed && atMs < tools.tools[i].ms)
            boost = std::max(boost, static_cast<double>(tools.tools[i].amount));
    return pace * (1.0 + boost);
}

// The ms the bot needs to cover `yards` at its pace (FlightPaceAt), which changes only where the slow or a speed tool
// ends; FLIGHT_NEVER_MS when it cannot
inline std::uint32_t FlightCoverMs(double yards, FlightSelf const& self, FlightTools const& tools)
{
    if (yards <= 0.0)
        return 0;
    std::array<double, FLIGHT_TOOLS_MAX + 2> ends{};
    std::size_t count = 0;
    ends[count++] = self.slowMs;
    for (std::size_t i = 0; i < std::min<std::size_t>(tools.count, FLIGHT_TOOLS_MAX); ++i)
        if (tools.tools[i].kind == FlightToolKind::Speed)
            ends[count++] = tools.tools[i].ms;
    std::sort(ends.begin(), ends.begin() + count);
    ends[count++] = static_cast<double>(FLIGHT_NEVER_MS);
    double covered = 0.0;
    double atMs = 0.0;
    for (std::size_t i = 0; i < count; ++i)
    {
        if (ends[i] <= atMs)
            continue;
        double const pace = FlightPaceAt(self, tools, atMs);
        if (pace > 0.0)
        {
            double const reachedMs = atMs + (yards - covered) / pace * 1000.0;
            if (reachedMs <= ends[i])
                return static_cast<std::uint32_t>(std::min(std::ceil(reachedMs), static_cast<double>(FLIGHT_NEVER_MS)));
            covered += pace * (ends[i] - atMs) / 1000.0;
        }
        atMs = ends[i];
    }
    return FLIGHT_NEVER_MS;
}

// AS.27: the ms until a chaser resets, the later of (a) the bot has led it FLIGHT_LEASH_RADIUS_YARDS from its home at
// the bot's pace (it follows the bot straight away from its home) and (b) its timer, counted from the bot's last strike
// on it. The core restarts the timer only when the creature is struck or attacked (Unit.cpp DealDamage, Unit::Attack,
// AtTargetAttacked), never by its own blows
// AS28 (AS.43, AS28a's table): a chaser that casts or shoots and is slower than the bot keeps its range: it stands and
// casts while the bot is within its reach and follows only to its leash, so it costs only while the bot is in reach and
// is led out once the bot is the leash radius plus its reach from its home. One as fast as the bot or faster (an archer
// at 8 against 7 yd/s) closes to melee and strikes until its reset, as a melee chaser; so does one of unknown pace
inline bool FlightKeepsRange(FlightChaser const& chaser, FlightSelf const& self, FlightTools const& tools)
{
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::CasterAsMelee)
        return false;
#endif
    return chaser.casts && chaser.pace > 0.0f && chaser.pace < FlightPaceAt(self, tools, 0.0);
}

// AS28: the ms the bot stays within the strike reach of a chaser that keeps its range (FlightKeepsRange), which stands
inline std::uint32_t FlightInReachMs(FlightChaser const& chaser, FlightSelf const& self, FlightTools const& tools)
{
    return FlightCoverMs(chaser.reachYards - PlanarDistance(chaser.x, chaser.y, self.x, self.y), self, tools);
}

inline std::uint32_t FlightResetMs(FlightChaser const& chaser, FlightSelf const& self, FlightTools const& tools,
                                   std::uint32_t nowMs)
{
    double const home = PlanarDistance(chaser.x, chaser.y, chaser.homeX, chaser.homeY);
    double const left =
        FlightKeepsRange(chaser, self, tools) && home < FLIGHT_LEASH_RADIUS_YARDS
            ? FLIGHT_LEASH_RADIUS_YARDS + chaser.reachYards - PlanarDistance(self.x, self.y, chaser.homeX, chaser.homeY)
            : FLIGHT_LEASH_RADIUS_YARDS - home;
    std::uint32_t const lead = FlightCoverMs(left, self, tools);
    std::int64_t from = chaser.lastStrikeMs;
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::TimerFromBlow &&
        PlanarDistance(chaser.x, chaser.y, self.x, self.y) <= chaser.reachYards)
        from = nowMs;
#endif
    std::int64_t const timer = std::clamp<std::int64_t>(
        from + static_cast<std::int64_t>(chaser.timerSeconds) * 1000 - static_cast<std::int64_t>(nowMs), 0,
        FLIGHT_NEVER_MS);
    return std::max(lead, static_cast<std::uint32_t>(timer));
}

// A pull that does not fight the bot this long after it was pulled did not come: it leaves the forecast
constexpr std::uint32_t FLIGHT_PULL_KEEP_MS = 1500;

// AS.41 (AS27c): when a creature the bot's step pulled has caught up with it, from the pull: once it has run at its own
// `pace` from where it stands to where the step passes it (`yards`, the nearest pass), less its `reach`; at once for
// one that casts, never for one that cannot move. The bot's pace does not enter: AS27c's table shows a melee creature
// cutting across and striking 1 to 4 s after the entry, slower than the bot or not. No reaction is added: the pull is
// registered when the step's stretch first enters the radius, before the bot is inside it
inline std::uint32_t FlightCatchMs(float yards, float reach, float pace, bool casts)
{
    if (casts)
        return 0;
    if (!(pace > 0.0f))
        return FLIGHT_NEVER_MS;
    double ms = std::max(0.0f, yards - reach) / static_cast<double>(pace) * 1000.0;
#ifdef AWARENESS_FLIGHT_MUTANTS
    constexpr double MUTANT_BOT_PACE = 7.0;  // the pool bot's run pace (AS2), the chased bot of the as-built rule
    if (flightMutant == FlightMutant::PullChasedFromBehind)
    {
        if (pace <= MUTANT_BOT_PACE)
            return FLIGHT_NEVER_MS;
        ms = std::max(0.0f, yards) / (pace - MUTANT_BOT_PACE) * 1000.0;
    }
#endif
    return static_cast<std::uint32_t>(std::min(std::ceil(ms), static_cast<double>(FLIGHT_NEVER_MS - 1)));
}

// The ms from now until a chaser or pull has caught up: 0 for a chaser that fights the bot
inline std::uint32_t FlightCatchLeftMs(FlightChaser const& chaser, std::uint32_t nowMs)
{
    if (chaser.catchMs == 0 || chaser.catchMs == FLIGHT_NEVER_MS)
        return chaser.catchMs;
    return chaser.catchMs - std::min(chaser.catchMs, nowMs - chaser.lastStrikeMs);
}

// The pulls the forecast counts now: those not yet among the chasers that fight the bot (one that joined is a chaser as
// built) and pulled less than FLIGHT_PULL_KEEP_MS ago
inline FlightChasers PullsLive(FlightChasers const& pulls, FlightChasers const& chasers, std::uint32_t nowMs)
{
    FlightChasers live;
    for (std::size_t i = 0; i < std::min<std::size_t>(pulls.count, FIGHT_UNITS_MAX); ++i)
    {
        FlightChaser const& pull = pulls.units[i];
        bool joined = false;
        for (std::size_t c = 0; c < std::min<std::size_t>(chasers.count, FIGHT_UNITS_MAX) && !joined; ++c)
            joined = chasers.units[c].guid == pull.guid && chasers.units[c].fightsBot;
        if (!joined && nowMs - pull.lastStrikeMs < FLIGHT_PULL_KEEP_MS)
            live.units[live.count++] = pull;
    }
    return live;
}

// The forecast (AS.27): each chaser that fights the bot costs its share per second until its own reset (one that keeps
// its range, AS28: only while the bot is within its reach), less the time a hold keeps it out; the bot's health and its
// health tools against that sum. A pull (AS.41) is one more chaser that
// costs from the moment it has caught up until its own reset; it adds to `lost` and never takes from it
inline FlightForecast ForecastFlight(FlightChasers const& chasers, FlightSelf const& self, FlightTools const& tools,
                                     std::uint32_t nowMs, FlightChasers const* pulls = nullptr)
{
    FlightForecast forecast;
    double health = std::max(0.0, self.health);
    FlightSelf freed = self;
    std::size_t const toolCount = std::min<std::size_t>(tools.count, FLIGHT_TOOLS_MAX);
    for (std::size_t t = 0; t < toolCount; ++t)
        if (tools.tools[t].kind == FlightToolKind::Health)
            health += std::max(0.0f, tools.tools[t].amount);
        else if (tools.tools[t].kind == FlightToolKind::Free)
            freed.slowMs = 0;
    std::size_t const count = std::min<std::size_t>(chasers.count, FIGHT_UNITS_MAX);
    for (std::size_t i = 0; i < count; ++i)
    {
        FlightChaser struck = chasers.units[i];
        if (!struck.fightsBot)
            continue;
        std::uint32_t held = 0;
        bool hit = false;
        std::uint32_t pause = 0;
        for (std::size_t t = 0; t < toolCount; ++t)
        {
            FlightTool const& tool = tools.tools[t];
            if ((tool.kind != FlightToolKind::Hold && tool.kind != FlightToolKind::Strike) || tool.chaser != i)
                continue;
            if (tool.kind == FlightToolKind::Hold)
                held = std::max(held, tool.ms);
            hit = hit || tool.strikes;
            if (tool.strikes && tool.pauses)
                pause = std::max(pause, tool.ms);
        }
        if (hit)
            struck.lastStrikeMs = nowMs + pause;
        std::uint32_t const reset = FlightResetMs(struck, freed, tools, nowMs);
        forecast.resetMs[i] = reset;
        forecast.nextResetMs = forecast.chasing ? std::min(forecast.nextResetMs, reset) : reset;
        forecast.lastResetMs = std::max(forecast.lastResetMs, reset);
        ++forecast.chasing;
#ifdef AWARENESS_FLIGHT_MUTANTS
        if (flightMutant == FlightMutant::PullDelaysAll && pulls)
            for (std::size_t p = 0; p < std::min<std::size_t>(pulls->count, FIGHT_UNITS_MAX); ++p)
                if (FlightCatchLeftMs(pulls->units[p], nowMs) != FLIGHT_NEVER_MS)
                    held = std::max(held, FlightCatchLeftMs(pulls->units[p], nowMs));
#endif
        std::uint32_t const costMs =
            FlightKeepsRange(struck, freed, tools) ? std::min(reset, FlightInReachMs(struck, freed, tools)) : reset;
        forecast.lost += std::max(0.0, struck.costPerSecond) * (costMs - std::min(costMs, held)) / 1000.0;
    }
    std::size_t const pullCount = pulls ? std::min<std::size_t>(pulls->count, FIGHT_UNITS_MAX) : 0;
    for (std::size_t i = 0; i < pullCount; ++i)
    {
        FlightChaser const& pull = pulls->units[i];
        if (!pull.fightsBot)
            continue;
        ++forecast.pulled;
        std::uint32_t caught = FlightCatchLeftMs(pull, nowMs);
#ifdef AWARENESS_FLIGHT_MUTANTS
        if (flightMutant == FlightMutant::PullFromNow)
            caught = 0;
#endif
        std::uint32_t const reset = FlightResetMs(pull, freed, tools, nowMs);
        if (caught >= reset)
            continue;  // it never catches up before it gives up: it costs nothing and lengthens nothing
        forecast.lastResetMs = std::max(forecast.lastResetMs, reset);
        forecast.lost += std::max(0.0, pull.costPerSecond) * (reset - caught) / 1000.0;
    }
    forecast.healthEnd = health - forecast.lost;
    forecast.lives = forecast.healthEnd > 0.0;
    return forecast;
}

// The forecast of a run past `creature` (awareness-supervised INTERFACE.md §4), at the moment it notices the bot: a
// pull (AS.41) that runs from its place to the way's nearest pass, `passYards` off. `creature` as a chaser is read,
// with its run pace; `self` moves as it does now
inline FlightForecast ForecastPass(FlightChaser creature, float passYards, FlightSelf const& self,
                                   FlightTools const& tools, std::uint32_t nowMs)
{
    creature.fightsBot = true;
    creature.lastStrikeMs = nowMs;
    creature.catchMs = FlightCatchMs(passYards, creature.reachYards, creature.pace, creature.casts);
    creature.casts = false;
    creature.pace = 0.0f;
    FlightChasers pulls;
    pulls.units[pulls.count++] = creature;
    return ForecastFlight(FlightChasers{}, self, tools, nowMs, &pulls);
}

// Whether a run past may begin (AV.42): it leaves the health a take keeps. At the notice only `lives` is asked
inline bool PassBegins(FlightForecast const& forecast, bool careful)
{
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::PassLivesOnly)
        return forecast.lives;
#endif
    return forecast.lives && forecast.healthEnd >= (careful ? CARE_RESERVE : RESERVE);
}

// The forecast's cost per second (AS11b moved it here from the leave judgement's fixed price, AS.27): thousandths of
// the maximum health lost per chaser-second to a normal creature of the bot's level while it flees, by class id.
// Measured from the nights' real flights (AU.14, AU6a: 86,303 flights of two sessions, a death counted as all the
// health the bot had at the take; per class the sum of the health lost over the sum of seconds x strength, which
// weights the long flights). The death knight takes the warrior's, an id without a class of its own the mage's
constexpr std::array<double, 12> FLIGHT_RATE{12.2, 10.8, 9.7, 7.7, 14.1, 11.0, 10.8, 12.2, 12.2, 7.8, 12.2, 8.8};

inline double FlightRate(std::uint8_t playerClass)
{
    return FLIGHT_RATE[playerClass < FLIGHT_RATE.size() ? playerClass : 0];
}

// The cost per second of one chaser: the class's rate by the chaser's strength at full health (a hurt creature strikes
// as hard as a whole one). AS11a's replay of AS2's chases took it over the loss seen in the flight
// (scratchpad/awareness-2/AS11a-record.md)
inline double FlightCostEstimate(std::uint8_t playerClass, Rank rank, int levelDiff)
{
    double const base = STRENGTH.rank[std::min(static_cast<std::size_t>(rank), STRENGTH.rank.size() - 1)];
    return FlightRate(playerClass) / 1000.0 * StrengthByShare(base, levelDiff, 1.0) / 1000.0;
}

// The take (AS.27): the judgement's leave (JudgeFight) with the forecast in place of the fixed flight price per
// class: rule (a), the units would not be taken, and (b), the flight keeps more health than staying; (b) holds only
// when the forecast says the bot lives through the resets
// AS.59: the side's health at a flight's end: the forecast models the blows on the bot (the pet is called back), so the
// bot's own end weighs by its share and the pet keeps its health; with no pet it is the forecast's end, exactly.
// AS.63: never above the bot's own end, as the worth's health is never above the bot's own (SidePct)
inline double SideLeaveEnd(FightAnswer const& judged, FlightForecast const& forecast)
{
    return std::min(forecast.healthEnd, judged.ownShare * forecast.healthEnd + judged.petPart);
}

// AT5a (§3.4, AT.2): staying is lost when it is forecast to end at or below this share of the side's health (a tuning
// value read on the nights)
constexpr double LEAVE_MARGIN = 0.05;
// AZ12: a flight turns when staying is forecast to end above this share of the side's health (JudgeTurn): the reserve a
// take keeps, clearly above LEAVE_MARGIN, so a fight left is never one the flight's turn takes again on the same facts
constexpr double TURN_MARGIN = RESERVE;
// AT5a: the bot's target is about to die at or below this health in % (about one more of the bot's blows)
constexpr float FINISH_PCT = 10.0f;
// AT5a: a finishing wait lasts at most this long (one swing of the slowest weapon, 3.8 s, and some); a target that
// runs for help or stays out of reach holds a due leave no longer
constexpr std::uint32_t FINISH_WAIT_MS = 5000;
static_assert(LEAVE_MARGIN < TURN_MARGIN, "a left fight would be taken again at once");

// The leave (AS11b, AT5a): judged, staying forecast to end at or below the margin, and the flight forecast to live
// through the resets and to keep more than staying. AT5a dropped rule (a) (the reserve not kept)
inline bool TakesFlight(FightAnswer const& judged, FlightForecast const& forecast)
{
    if (judged.scope != FightScope::Judged || judged.chaserCount == 0 || judged.stayEnd > LEAVE_MARGIN)
        return false;
    return forecast.lives && std::max(0.0, SideLeaveEnd(judged, forecast)) > std::max(0.0, judged.stayEnd);
}

// A leave the forecast refused (AS11b): the answer is stay, but staying ends at or below the margin and no finishing
// wait holds it; so the bot would have left, had the flight lived through the resets and kept more than staying.
// TakeFlight turns a Leave answer to stay too, so the same state marks its refusal: a row is written when this turns
// true
inline bool LeaveRefused(FightAnswer const& judged)
{
    return judged.verdict == FightVerdict::Stay && judged.scope == FightScope::Judged && judged.chaserCount > 0 &&
           !judged.finishing && judged.stayEnd <= LEAVE_MARGIN;
}

// The fight's unit of this guid, null for none and for guid 0
inline FightUnit const* UnitOf(FightInput const& fight, std::uint64_t guid)
{
    std::size_t const count = std::min<std::size_t>(fight.count, FIGHT_UNITS_MAX);
    for (std::size_t i = 0; guid && i < count; ++i)
        if (fight.units[i].guid == guid)
            return &fight.units[i];
    return nullptr;
}

// AT5a (§3.4): the bot's target is one of the fight's units and about to die; a leave waits for its kill, where the
// edge `fewer` judges the fight again with one chaser fewer. No wait outlives FINISH_WAIT_MS: while the unit it began
// on is in the fight, its clock runs on whatever the target or its health does; once that unit is gone, the next wait
// has its own
inline bool Finishing(FightInput const& fight)
{
    FightUnit const* target = UnitOf(fight, fight.target);
    if (!target || target->healthPct > FINISH_PCT)
        return false;
    return fight.waitedMs < FINISH_WAIT_MS || !UnitOf(fight, fight.waitTarget);
}

// The finishing wait kept after a judgement: the unit it began on and when
struct FinishWait
{
    std::uint64_t target = 0;
    std::uint32_t sinceMs = 0;
};

inline FinishWait KeptWait(FinishWait wait, FightInput const& fight, bool finishing, std::uint32_t nowMs)
{
    if (!UnitOf(fight, wait.target))
        wait = finishing ? FinishWait{fight.target, nowMs} : FinishWait{};
    return wait;
}

// AT5a: the bits of the answer's chasers (guids ascending) that could not act
inline std::uint32_t StillOf(FightInput const& fight, FightAnswer const& answer)
{
    std::uint32_t still = 0;
    std::size_t const count = std::min<std::size_t>(fight.count, FIGHT_UNITS_MAX);
    auto const end = answer.chasers.begin() + answer.chaserCount;
    for (std::size_t i = 0; i < count; ++i)
        if (fight.units[i].acting != Acting::Acts)
            still |=
                1u << (std::lower_bound(answer.chasers.begin(), end, fight.units[i].guid) - answer.chasers.begin());
    return still;
}

// The judgement's chasers (AS11b): each unit at its place and home, just struck (the bot fights it), its leash timer at
// its level, the class's rate by its strength as its cost per second, its reach, pace and casting (AS28); in guid
// order, so the forecast's sum does not depend on the units' order
inline FlightChasers JudgedChasers(FightInput const& fight)
{
    FlightChasers chasers;
    std::size_t const count = std::min<std::size_t>(fight.count, FIGHT_UNITS_MAX);
    std::array<std::uint8_t, FIGHT_UNITS_MAX> order{};
    for (std::size_t i = 0; i < count; ++i)
        order[i] = static_cast<std::uint8_t>(i);
    std::sort(order.begin(), order.begin() + count,
              [&fight](std::uint8_t a, std::uint8_t b) { return fight.units[a].guid < fight.units[b].guid; });
    for (std::size_t i = 0; i < count; ++i)
    {
        FightUnit const& unit = fight.units[order[i]];
        FlightChaser& chaser = chasers.units[chasers.count++];
        chaser.guid = unit.guid;
        chaser.x = unit.x;
        chaser.y = unit.y;
        chaser.homeX = unit.homeX;
        chaser.homeY = unit.homeY;
        chaser.timerSeconds = LeashTimerSeconds(static_cast<int>(fight.level) + unit.levelDiff);
        chaser.costPerSecond = FlightCostEstimate(fight.playerClass, unit.rank, unit.levelDiff);
        chaser.reachYards = unit.reachYards;
        chaser.casts = unit.casts;
        chaser.pace = unit.pace;
    }
    return chasers;
}

inline FlightSelf JudgedSelf(FightInput const& fight)
{
    FlightSelf self;
    self.health = std::clamp(static_cast<double>(fight.healthPct), 0.0, 100.0) / 100.0;
    self.speed = fight.speed;
    self.slowShare = fight.slowShare;
    self.slowMs = fight.slowMs;
    self.x = fight.x;
    self.y = fight.y;
    return self;
}

// The fight judgement (§3.10 part 1, AW.48 as AW.54 reads it; AS.27): stay costs S = (theirs / W)^2, a flight what the
// forecast says its chasers cost until their resets (JudgedChasers), in place of a fixed price per class; leave exactly
// when TakesFlight: (a) `target` would not take these units at this health (Takes with RESERVE) and (b) the bot lives
// through the resets and keeps more health than staying, an end at or below 0 being death. The scope's cases answer
// stay first; so does a fight with no unit. AS.59: both ends, the health and `ours` are the side's (SidePct), staying
// ending at side - S and leaving at side - ownShare x C (SideLeaveEnd); the forecast stays in the bot's own health
// The fight's units by their price (§3.3), each in its state
inline std::uint32_t PriceOf(FightInput const& fight)
{
    std::array<PricedUnit, FIGHT_UNITS_MAX> units{};
    std::size_t const count = std::min<std::size_t>(fight.count, FIGHT_UNITS_MAX);
    for (std::size_t i = 0; i < count; ++i)
        units[i] = PricedOf(fight.units[i]);
    return Price(units.data(), count);
}

// AU22a (§3.9): the worth gained per big damage cooldown counted, a tuning value read on the nights. Source: such a
// cooldown adds about 20 % damage (Avenging Wrath, Death Wish, Arcane Power, Icy Veins) over most of a fight; the stay
// costs (T / W)^2, so W^2 is damage over health lost, and W grows by sqrt(1.2), about 1.1
constexpr double COOLDOWN_DAMAGE_GAIN = 0.1;

inline double CooldownGain(std::uint8_t use) { return use == COOLDOWN_USE_DAMAGE ? COOLDOWN_DAMAGE_GAIN : 0.0; }

// AU22a: an entry counts when it is ready, castable, not running, pressed now and of a kind with a gain (Damage only)
inline bool CooldownCounts(FightCooldown const& cooldown)
{
    return cooldown.ready && cooldown.castable && !cooldown.running && cooldown.presses &&
           CooldownGain(cooldown.use) > 0.0;
}

inline std::uint8_t CountedCooldowns(FightInput const& fight)
{
    std::size_t const count = std::min<std::size_t>(fight.cooldownCount, FIGHT_COOLDOWNS_MAX);
    return static_cast<std::uint8_t>(
        std::count_if(fight.cooldowns.begin(), fight.cooldowns.begin() + count, CooldownCounts));
}

// AU22a: the worth the fight is fought with: the learned worth held, times (1 + g) per counted cooldown (their damage
// multiplies, so do their gains), held at WORTH_TOP. With none counted it is the learned worth held, as before. AU23b:
// then times the gear's factor, after the holds, which would undo it
inline double FoughtWorth(FightInput const& fight)
{
    double worth = std::clamp(fight.worth, WORTH_FLOOR, WORTH_TOP);
    std::size_t const count = std::min<std::size_t>(fight.cooldownCount, FIGHT_COOLDOWNS_MAX);
    for (std::size_t i = 0; i < count; ++i)
        if (CooldownCounts(fight.cooldowns[i]))
            worth *= 1.0 + CooldownGain(fight.cooldowns[i].use);
    return std::min(worth, WORTH_TOP) * fight.gear;
}

// AU51a: who the leave counts beside the bot: a unit that fights and a group member that stands by
inline bool JudgedBeside(FightMember const& member) { return member.fights || member.standsBy; }

// AU51a (§3.9): the bot's share of its side's strength squared, sigma_0 = e_0 / A, A the sum of e = W^2 h over the
// side the leave counts: the bot at the worth it fights with (FoughtWorth) and the side's health, the units beside it
// (JudgedBeside, MemberTerm). Staying against T uses T^2 of A; split in proportion, every unit ends at the same share
// of its health, h (1 - T^2 / A), so the bot's stay is (T / W)^2 sigma_0. 1 with nobody, by branch: the lone
// judgement is as before
inline double StayShare(FightInput const& fight, double worth, double health)
{
    double others = 0.0;
    std::size_t const count = std::min<std::size_t>(fight.memberCount, FIGHT_MEMBERS_MAX);
    for (std::size_t i = 0; i < count; ++i)
        if (JudgedBeside(fight.members[i]))
            others += MemberTerm(fight.members[i]);
    if (others <= 0.0)
        return 1.0;
    double const own = worth * worth * health;
    return own / (own + others);
}

// The judgement without `owed` (JudgeFight names the stay the cooldowns make)
inline FightAnswer JudgeFightPlain(FightInput const& fight)
{
    FightAnswer answer;
    answer.why = fight.why;
    double const worth = FoughtWorth(fight);
    float const sidePct = SidePct(fight.healthPct, fight.petShare, fight.petPct);
    double const health = static_cast<double>(sidePct) / 100.0;
    double const petShare = std::clamp(static_cast<double>(fight.petShare), 0.0, 1.0);
    answer.ownShare = 1.0 - petShare;
    answer.petPart = petShare * std::clamp(static_cast<double>(fight.petPct), 0.0, 100.0) / 100.0;
    answer.theirs = PriceOf(fight);
    answer.timerSeconds = FlightTimerSeconds(fight);
    answer.chaserCount = ChasersOf(fight, answer.chasers);
    double const stay =
        (answer.theirs / 1000.0 / worth) * (answer.theirs / 1000.0 / worth) * StayShare(fight, worth, health);
    FlightForecast const forecast = ForecastFlight(JudgedChasers(fight), JudgedSelf(fight), FlightTools{}, 0);
    answer.cost = forecast.lost;
    answer.stayEnd = health - stay;
    answer.leaveEnd = SideLeaveEnd(answer, forecast);
    answer.ours = StrengthKept(worth, 0, sidePct, RESERVE);
    if (fight.player)
        answer.scope = FightScope::Player;
    else if (fight.helped)
        answer.scope = FightScope::Helped;
    else if (fight.instanced)
        answer.scope = FightScope::Instance;
    else if (fight.fled)
        answer.scope = FightScope::Fled;
    answer.still = StillOf(fight, answer);
    if (TakesFlight(answer, forecast))
    {
        answer.finishing = Finishing(fight);
        answer.verdict = answer.finishing ? FightVerdict::Stay : FightVerdict::Leave;
    }
    return answer;
}

// AU22b: the judgement, and whether its stay is owed to the counted cooldowns (one more judgement, only with one
// counted; the verdict is the plain one)
inline FightAnswer JudgeFight(FightInput const& fight)
{
    FightAnswer answer = JudgeFightPlain(fight);
    if (answer.verdict == FightVerdict::Stay && answer.scope == FightScope::Judged && !answer.finishing &&
        CountedCooldowns(fight) > 0)
    {
        FightInput bare = fight;
        bare.cooldownCount = 0;
        answer.owed = JudgeFightPlain(bare).verdict == FightVerdict::Leave;
    }
    return answer;
}

// The trail's point `step` places back from its newest
inline TrailPoint const& TrailBack(Trail const& trail, std::uint8_t step)
{
    return trail.points[(trail.next + 2 * TRAIL_POINTS - 1 - step % TRAIL_POINTS) % TRAIL_POINTS];
}

// The step of the way the bot came after it stands at (x, y): back past every point within FLIGHT_TRAIL_YARDS of it.
// `taken` is the trail as kept at the take, so the flight's own way adds no point to it
inline std::uint8_t FlightTrailStep(Trail const& taken, std::uint8_t step, float x, float y)
{
    while (step < taken.count &&
           PlanarDistance(TrailBack(taken, step).x, TrailBack(taken, step).y, x, y) <= FLIGHT_TRAIL_YARDS)
        ++step;
    return step;
}

// A run past (awareness-supervised INTERFACE.md §4, AV.43) names a point of the route each this many yards
constexpr float PASS_STEP_YARDS = 12.0f;
constexpr float PASS_BEHIND_YARDS = 30.0f;  // and flees from a place this far behind the bot

// The route from `route`'s first place, the bot's, as the trail of a run past: its step 0 is the next point. The last
// point is the route's end when that comes first
template <class Place>
Trail TrailAhead(std::uint32_t mapId, std::span<Place const> route, std::uint32_t takeMs)
{
    std::array<TrailPoint, TRAIL_POINTS> ahead{};
    std::size_t count = 0;
    float next = PASS_STEP_YARDS;
    for (std::size_t i = 1; i < route.size() && count < ahead.size(); ++i)
    {
        Place const& a = route[i - 1];
        Place const& b = route[i];
        float const length = PlanarDistance(a.x, a.y, b.x, b.y);
        for (; next <= length && count < ahead.size(); next += PASS_STEP_YARDS)
        {
            float const share = next / length;
            ahead[count++] = TrailPoint{a.x + (b.x - a.x) * share, a.y + (b.y - a.y) * share, takeMs};
        }
        next -= length;
        if (i + 1 == route.size() && count < ahead.size() && next < PASS_STEP_YARDS)
            ahead[count++] = TrailPoint{b.x, b.y, takeMs};
    }
    Trail trail;
    trail.mapId = mapId;
    trail.count = static_cast<std::uint8_t>(count);
    trail.next = static_cast<std::uint8_t>(count % TRAIL_POINTS);
    for (std::size_t i = 0; i < count; ++i)
        trail.points[count - 1 - i] = ahead[i];
    return trail;
}

// The step of TrailAhead's points once the bot is at (x, y), from where the run past began (fromX, fromY): past every
// point that its nearest place on that way has reached, however far aside the bot is
inline std::uint8_t PassTrailStep(Trail const& ahead, std::uint8_t step, float fromX, float fromY, float x, float y)
{
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::PassPointsReached)
        return FlightTrailStep(ahead, step, x, y);
#endif
    float ax = step ? TrailBack(ahead, static_cast<std::uint8_t>(step - 1)).x : fromX;
    float ay = step ? TrailBack(ahead, static_cast<std::uint8_t>(step - 1)).y : fromY;
    float least = std::numeric_limits<float>::infinity();
    std::uint8_t passed = step;
    for (std::uint8_t i = step; i < ahead.count; ++i)
    {
        TrailPoint const& b = TrailBack(ahead, i);
        float const dx = b.x - ax;
        float const dy = b.y - ay;
        float const length2 = dx * dx + dy * dy;
        float const share = length2 > 0.0f ? std::clamp(((x - ax) * dx + (y - ay) * dy) / length2, 0.0f, 1.0f) : 1.0f;
        float const off = PlanarDistance(ax + dx * share, ay + dy * share, x, y);
        if (off < least)
        {
            least = off;
            passed = static_cast<std::uint8_t>(share < 1.0f ? i : i + 1);
        }
        ax = b.x;
        ay = b.y;
    }
    return passed;
}

// WM13: the flight looks for water this far around the bot, in rings this far apart, each in so many directions, and
// goes within so many yards of the place
constexpr float WATER_LOOK_YARDS = 40.0f;
constexpr float WATER_RING_YARDS = 4.0f;
constexpr std::size_t WATER_DIRECTIONS = 16;
constexpr float WATER_SPOT_YARDS = 1.0f;

// WM13: whether water sheds the bot's chasers: something fights it, and nothing that does enters water
constexpr bool ShedByWater(FlightChasers const& chasers)
{
    bool any = false;
    for (std::size_t i = 0; i < chasers.count; ++i)
    {
        FlightChaser const& chaser = chasers.units[i];
        if (!chaser.fightsBot)
            continue;
#ifdef AWARENESS_FLIGHT_MUTANTS
        if (flightMutant == FlightMutant::WaterFromSwimmer && !chaser.entersWater)
            return true;
#endif
        if (chaser.entersWater)
            return false;
        any = true;
    }
    return any;
}

// The sum of the directions from the homes of the chasers that fight the bot to `here`: what leads within 90 degrees of
// it leads away from them, as the layer's filter asks (AS.40)
inline Spot AwayFromHomes(FlightChasers const& chasers, Spot here)
{
    Spot away;
    for (std::size_t i = 0; i < chasers.count; ++i)
    {
        FlightChaser const& chaser = chasers.units[i];
        float const home = PlanarDistance(chaser.homeX, chaser.homeY, here.x, here.y);
        if (!chaser.fightsBot || home <= 0.0f)
            continue;
        away.x += (here.x - chaser.homeX) / home;
        away.y += (here.y - chaser.homeY) / home;
    }
    return away;
}

// Whether a place in water serves the flight from `here`: it leads away from the chasers' homes, and the bot is nearer
// to it than any of them
inline bool WaterServes(FlightChasers const& chasers, Spot here, Spot at)
{
    float const yards = PlanarDistance(here.x, here.y, at.x, at.y);
    for (std::size_t i = 0; i < chasers.count; ++i)
    {
        FlightChaser const& chaser = chasers.units[i];
        if (!chaser.fightsBot)
            continue;
        bool nearer = PlanarDistance(chaser.x, chaser.y, at.x, at.y) <= yards;
#ifdef AWARENESS_FLIGHT_MUTANTS
        nearer = nearer && flightMutant != FlightMutant::WaterPastChaser;
#endif
        if (nearer)
            return false;
    }
    Spot const away = AwayFromHomes(chasers, here);
    return away.x * (at.x - here.x) + away.y * (at.y - here.y) >= 0.0f;
}

// The nearest water that serves, ring by ring; reachable(angle, yards): whether the bot swims there and the straight
// way to it is open
template <typename Reachable>
std::optional<Spot> WaterToShed(FlightChasers const& chasers, Spot here, Reachable&& reachable)
{
    for (float yards = WATER_RING_YARDS; yards <= WATER_LOOK_YARDS; yards += WATER_RING_YARDS)
        for (std::size_t k = 0; k < WATER_DIRECTIONS; ++k)
        {
            float const angle = 6.2831853f * static_cast<float>(k) / static_cast<float>(WATER_DIRECTIONS);
            Spot const at{here.x + yards * std::cos(angle), here.y + yards * std::sin(angle)};
            if (WaterServes(chasers, here, at) && reachable(angle, yards))
                return at;
        }
    return std::nullopt;
}

// awareness-8 BA1a (BA.1): a flight looks round for a way this long, in so many directions
constexpr float FREE_WAY_YARDS = 50.0f;
constexpr std::size_t FREE_WAY_DIRECTIONS = 16;
// awareness-9 BE10 (BE.4): where the ground leads along no free way so far, a shorter one serves from this length on
constexpr float FREE_WAY_LEAST_YARDS = 25.0f;
// Ground that leads this much less than a way's length still leads along all of it
constexpr float FREE_WAY_SLACK_YARDS = 0.01f;
// A circle the bot stands in, or within this many yards of, shuts no way: it would shut them all
constexpr float FREE_WAY_INSIDE_YARDS = 1.0f;
// A heading leads away from the homes when it gains more than this, as in the layer's filter (GAIN_TOLERANCE)
constexpr float FREE_WAY_GAIN = 1e-3f;
// A creature's height band is this much wider for a way: its heights are the floor's at the ends of its pieces
constexpr float FREE_WAY_BAND_MARGIN_YARDS = 1.0f;

// The ground on which a creature notices the bot, and the creature's velocity in yd/s. It notices nobody farther above
// or below it than its band (Seen::bandYards)
struct WayCircle
{
    std::uint64_t guid = 0;
    float x = 0.0f;
    float y = 0.0f;
    float yards = 0.0f;
    float moveX = 0.0f;
    float moveY = 0.0f;
    float z = 0.0f;
    float bandYards = NO_BAND_YARDS;
};

// Whether the creature may notice the bot somewhere between these two heights
inline bool InBand(WayCircle const& circle, float low, float high)
{
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::WayAnyHeight)
        return true;
#endif
    return std::max(low - circle.z, circle.z - high) <= circle.bandYards + FREE_WAY_BAND_MARGIN_YARDS;
}

struct WayCircles
{
    std::array<WayCircle, PICTURE_SIZE> units{};
    std::size_t count = 0;

    std::span<WayCircle const> List() const { return {units.data(), count}; }
};

// The circles of the picture's creatures and pets that would attack the bot, as Covers has them; an evading one's lies
// at its home. A chaser's is among them: FreeWay leaves it out
inline WayCircles WayCirclesOf(Picture const& picture)
{
    WayCircles out;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        if (unit.type == UnitType::Player || !HasReach(unit))
            continue;
        bool const evades = unit.busy == Busy::Evading;
        out.units[out.count++] = WayCircle{unit.guid,
                                           evades ? unit.homeX : unit.x,
                                           evades ? unit.homeY : unit.y,
                                           unit.reachYards + unit.estimateRadius,
                                           evades ? 0.0f : unit.moveX,
                                           evades ? 0.0f : unit.moveY,
                                           evades ? unit.homeZ : unit.z,
                                           unit.bandYards};
    }
    return out;
}

// awareness-8 BA1b: the circles of the creatures whose band holds the height z. These shut a way before its ground is
// known; another one's shuts it only where the way's ground comes into its band (WayShut with heights)
inline WayCircles LevelWith(WayCircles const& circles, float z)
{
    WayCircles out;
    for (WayCircle const& circle : circles.List())
        if (InBand(circle, z, z))
            out.units[out.count++] = circle;
    return out;
}

// Whether a bot that runs `route` from its first place at `pace` yd/s comes into the circle of a creature that does not
// chase it, each moved on by its velocity meanwhile. `heights`: the floor's at the route's places, and a leg outside a
// creature's band does not count for it; none given: every circle counts at every height
inline bool WayShut(std::span<Spot const> route, FlightChasers const& chasers, std::span<WayCircle const> circles,
                    float pace, std::span<float const> heights = {})
{
    if (route.empty())
        return false;
    float const speed = pace > 0.0f ? pace : FLIGHT_RUN_YARDS;  // a rooted bot runs once the root ends
    for (WayCircle const& circle : circles)
    {
        bool chases = std::any_of(chasers.units.begin(), chasers.units.begin() + chasers.count,
                                  [&circle](FlightChaser const& chaser) { return chaser.guid == circle.guid; });
#ifdef AWARENESS_FLIGHT_MUTANTS
        chases = chases && flightMutant != FlightMutant::WayChasersShut;
#endif
        if (chases ||
            (PlanarDistance(route[0].x, route[0].y, circle.x, circle.y) <= circle.yards + FREE_WAY_INSIDE_YARDS &&
             (heights.empty() || InBand(circle, heights[0], heights[0]))))
            continue;
        // Seen from the moving creature each leg is still a straight line
        float seconds = 0.0f;
        Spot from = route[0];
        for (std::size_t i = 1; i < route.size(); ++i)
        {
            seconds += PlanarDistance(route[i - 1].x, route[i - 1].y, route[i].x, route[i].y) / speed;
            Spot const to{route[i].x - circle.moveX * seconds, route[i].y - circle.moveY * seconds};
            if (SegmentDistance(from.x, from.y, to.x, to.y, circle.x, circle.y) <= circle.yards &&
                (heights.empty() ||
                 InBand(circle, std::min(heights[i - 1], heights[i]), std::max(heights[i - 1], heights[i]))))
                return true;
            from = to;
        }
    }
    return false;
}

struct WayAsk
{
    Spot here;
    std::uint32_t mapId = 0;
    std::uint32_t takeMs = 0;
    float pace = FLIGHT_RUN_YARDS;
    bool passes = false;                      // a run past keeps its own route
    std::uint8_t step = 0;                    // the trail's next point (FlightTrailStep)
    float leastYards = FREE_WAY_LEAST_YARDS;  // no way shorter than this is taken
};

enum class WayKind : std::uint8_t
{
    None,   // the flight goes on as without a look
    Trail,  // back the way the bot came: the trail as it is
    Look,   // the way the look round found, as TrailAhead's points
    Short   // the same, but the ground ends it before FREE_WAY_YARDS (BE10)
};

struct FreeWayAnswer
{
    WayKind kind = WayKind::None;
    Trail trail;
    std::uint8_t ways = 0;  // of the straight ways, those that lead to no home and into no circle (the ground unasked)
    float turn = 0.0f;      // a Look's or Short's degrees off the trail's direction, 0 to 180
    float yards = 0.0f;     // a Short's length, whole yards
};

// The way back along the trail for FREE_WAY_YARDS, from the bot's place; shorter when the trail ends or is too old
struct WayBack
{
    std::array<Spot, TRAIL_POINTS + 1> route{};
    std::size_t count = 1;
    float yards = 0.0f;
};

inline WayBack WayBackOf(WayAsk const& ask, Trail const& trail)
{
    WayBack back;
    back.route[0] = ask.here;
    for (std::uint8_t i = ask.step; i < trail.count && trail.mapId == ask.mapId && back.yards < FREE_WAY_YARDS; ++i)
    {
        TrailPoint const& point = TrailBack(trail, i);
        if (ask.takeMs - point.ms > TRAIL_AGE_MS)
            break;
        Spot const from = back.route[back.count - 1];
        float const leg = PlanarDistance(from.x, from.y, point.x, point.y);
        if (leg <= 0.0f)
            continue;
        float const share = std::min(1.0f, (FREE_WAY_YARDS - back.yards) / leg);
        back.route[back.count++] = Spot{from.x + (point.x - from.x) * share, from.y + (point.y - from.y) * share};
        back.yards = share < 1.0f ? FREE_WAY_YARDS : back.yards + leg;
    }
    return back;
}

// Whether a leg of a way leads towards the homes of the chasers: the layer's filter walks none such and draws the bot
// to no point there (AS.40, AS.47)
inline bool LeadsHome(FlightChasers const& chasers, Spot from, Spot to)
{
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::WayHomeForgotten)
        return false;
#endif
    Spot const away = AwayFromHomes(chasers, from);
    float const yards = PlanarDistance(from.x, from.y, to.x, to.y);
    return std::hypot(away.x, away.y) > FREE_WAY_GAIN &&
           (to.x - from.x) * away.x + (to.y - from.y) * away.y <= FREE_WAY_GAIN * yards;
}

// awareness-8 BA1a (BA.1): the way a flight takes: back along the trail while that is free for FREE_WAY_YARDS, else the
// free straight way nearest to the trail's direction (without a trail, to straight away from the chasers' homes). Free:
// no leg leads to those homes, it comes into no circle of a creature that does not chase the bot, and the ground leads
// along it. ground(route) is asked last and only until one way passes: the yards it leads along the route, the bot's
// place first. awareness-9 BE10 (BE.4): where it ends each of them, the way is the longest straight stretch to where
// the ground ends, from ask.leastYards on and free over its own length; among equals (whole yards) the nearest to the
// trail's direction. A circle shortens no way, it shuts it: the flight is not led up to a creature
template <typename Ground>
FreeWayAnswer FreeWay(WayAsk const& ask, Trail const& trail, FlightChasers const& chasers,
                      std::span<WayCircle const> circles, Ground&& ground)
{
    FreeWayAnswer way;
    if (ask.passes)
        return way;
    auto const open = [&](std::span<Spot const> route)
    {
        for (std::size_t i = 1; i < route.size(); ++i)
            if (LeadsHome(chasers, route[i - 1], route[i]))
                return false;
        return !WayShut(route, chasers, circles, ask.pace);
    };
    auto const leads = [&](std::span<Spot const> route)
    {
#ifdef AWARENESS_FLIGHT_MUTANTS
        if (flightMutant == FlightMutant::WayGroundUnasked)
            return FREE_WAY_YARDS;
#endif
        return static_cast<float>(ground(route));
    };
    WayBack const back = WayBackOf(ask, trail);
    std::span<Spot const> const along(back.route.data(), back.count);
    if (back.yards >= FREE_WAY_YARDS && open(along) && leads(along) + FREE_WAY_SLACK_YARDS >= back.yards)
    {
        way.kind = WayKind::Trail;
        way.trail = trail;
    }
    Spot const last = back.route[back.count - 1];
    Spot toward{last.x - ask.here.x, last.y - ask.here.y};
    if (std::hypot(toward.x, toward.y) <= FLIGHT_TRAIL_YARDS)
        toward = AwayFromHomes(chasers, ask.here);
    float const bearing = std::atan2(toward.y, toward.x);
    // Direction k: 0, then one step to the left, one to the right, two to the left ...
    auto const straight = [&](std::size_t k, float yards)
    {
        float const turn = static_cast<float>((k + 1) / 2) * (k % 2 ? 1.0f : -1.0f);
        float const angle = bearing + 6.2831853f * turn / static_cast<float>(FREE_WAY_DIRECTIONS);
        return std::array<Spot, 2>{ask.here,
                                   Spot{ask.here.x + yards * std::cos(angle), ask.here.y + yards * std::sin(angle)}};
    };
    auto const take = [&](WayKind kind, std::size_t k, float yards)
    {
        std::array<Spot, 2> const route = straight(k, yards);
        way.kind = kind;
        way.trail = TrailAhead(ask.mapId, std::span<Spot const>(route), ask.takeMs);
        way.turn = static_cast<float>((k + 1) / 2) * 360.0f / static_cast<float>(FREE_WAY_DIRECTIONS);
    };
    std::array<std::optional<float>, FREE_WAY_DIRECTIONS> led;  // the ground's answers
    for (std::size_t k = 0; k < FREE_WAY_DIRECTIONS; ++k)
    {
        std::array<Spot, 2> const route = straight(k, FREE_WAY_YARDS);
        if (!open(route))
            continue;
        ++way.ways;
        if (way.kind != WayKind::None)
            continue;
        led[k] = leads(route);
        if (*led[k] + FREE_WAY_SLACK_YARDS >= FREE_WAY_YARDS)
            take(WayKind::Look, k, FREE_WAY_YARDS);
    }
    if (way.kind != WayKind::None || ask.leastYards >= FREE_WAY_YARDS)
        return way;
    for (std::size_t k = 0; k < FREE_WAY_DIRECTIONS; ++k)
    {
        // Only a longer way is taken over one nearer to the trail, and ground past a circle is not asked
        float least = std::max(ask.leastYards, way.yards + 1.0f);
#ifdef AWARENESS_FLIGHT_MUTANTS
        if (flightMutant == FlightMutant::WayShortestTaken)
            least = ask.leastYards;
#endif
        if (!led[k] && !open(straight(k, least)))
            continue;
        float const yards = std::floor((led[k] ? *led[k] : leads(straight(k, FREE_WAY_YARDS))) + FREE_WAY_SLACK_YARDS);
        bool longest = yards >= least;
#ifdef AWARENESS_FLIGHT_MUTANTS
        if (flightMutant == FlightMutant::WayShortestTaken)
            longest = longest && (way.kind == WayKind::None || yards < way.yards);
#endif
        if (!longest || !open(straight(k, yards)))
            continue;
        take(WayKind::Short, k, yards);
        way.yards = yards;
    }
    return way;
}

// awareness-8 BA1b: a flight's last look round. `from`: where the bot stood, the start of the way a Look names
struct FlightLook
{
    bool done = false;
    WayKind kind = WayKind::None;
    std::uint32_t atMs = 0;
    Spot from;
};

// The next look comes this long after the last at the soonest
constexpr std::uint32_t FLIGHT_LOOK_MS = 3000;

// Whether the flight may look: its first look at once; another only for a way the last one named (its caller asks
// whether that is shut or ended). A look that named none leaves the flight as one without a look
constexpr bool MayLook(FlightLook const& last, std::uint32_t nowMs)
{
    if (!last.done)
        return true;
    if (last.kind == WayKind::None)
        return false;
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::WayLookUnspaced)
        return true;
#endif
    return nowMs - last.atMs >= FLIGHT_LOOK_MS;
}

// awareness-9 BE10: whether a bot at (x, y) is at the end of the way the ground ends (a Short), within
// FLIGHT_TRAIL_YARDS of it along the way, however far aside: then the flight looks again, as where the way is shut
inline bool WayEnded(FlightLook const& last, Trail const& trail, float x, float y)
{
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::WayEndUnseen)
        return false;
#endif
    if (last.kind != WayKind::Short || !trail.count)
        return false;
    TrailPoint const& end = TrailBack(trail, static_cast<std::uint8_t>(trail.count - 1));
    Spot const way{end.x - last.from.x, end.y - last.from.y};
    float const yards = std::hypot(way.x, way.y);
    return ((x - last.from.x) * way.x + (y - last.from.y) * way.y) / yards >= yards - FLIGHT_TRAIL_YARDS;
}

// The step of the flight's trail at (x, y): a way ahead is passed beside its points, the trail back at them
inline std::uint8_t WayStep(FlightLook const& last, Trail const& trail, std::uint8_t step, float x, float y)
{
    return last.kind == WayKind::Look || last.kind == WayKind::Short
               ? PassTrailStep(trail, step, last.from.x, last.from.y, x, y)
               : FlightTrailStep(trail, step, x, y);
}

// The `Retreat way` row's id: the straight ways free, the degrees off the trail << 8, the kind << 16, a Short's
// yards << 24
inline std::uint32_t WayRowId(FreeWayAnswer const& way)
{
    return way.ways | static_cast<std::uint32_t>(std::lround(way.turn)) << 8 |
           static_cast<std::uint32_t>(way.kind) << 16 | static_cast<std::uint32_t>(way.yards) << 24;
}

// The flight's entries (AS.26, AS.40): the home of each chaser that fights the bot as the filter (AwayFrom: the bot
// flees; no range, so no distance meets it), farther than each one's strike reach, then within FLIGHT_TRAIL_YARDS of
// the trail's point `step` when there is one kept on `mapId` at most TRAIL_AGE_MS before the take. A creature that
// fights someone else gets none. passes: the bot's place in a run past, whose trail is TrailAhead's: while a point is
// left the filter is one place behind the bot, straight opposite that point, for the home lies ahead (AV.43). water:
// the place in water that sheds the chasers, in place of the trail (WM13)
inline void FlightEntriesOf(FlightEntries& out, FlightChasers const& chasers, Trail const& taken, std::uint8_t step,
                            std::uint32_t mapId, std::uint32_t takeMs, std::uint32_t endsAtMs,
                            Spot const* passes = nullptr, Spot const* water = nullptr)
{
    bool const named = step < taken.count && taken.mapId == mapId && takeMs - TrailBack(taken, step).ms <= TRAIL_AGE_MS;
    TrailPoint const point = named ? TrailBack(taken, step) : TrailPoint{};
    float const pointYards = named && passes ? PlanarDistance(point.x, point.y, passes->x, passes->y) : 0.0f;
    bool const behind = pointYards > 0.0f;
    bool homes = !behind;
#ifdef AWARENESS_FLIGHT_MUTANTS
    homes = homes || flightMutant == FlightMutant::PassHomeKept;
#endif
    FlightKind homeKind = FlightKind::AwayFrom;
    float homeRange = 0.0f;
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::HomeAsRange)
    {
        homeKind = FlightKind::FartherThan;
        homeRange = FLIGHT_LEASH_RADIUS_YARDS;
    }
#endif
    out.count = 0;
    if (!homes)
#ifdef AWARENESS_FLIGHT_MUTANTS
        if (flightMutant != FlightMutant::PassNothingBehind)
#endif
        {
            float const share = PASS_BEHIND_YARDS / pointYards;
            out.entries[out.count++] = FlightEntry{FlightAnchor::Point,
                                                   0,
                                                   passes->x - (point.x - passes->x) * share,
                                                   passes->y - (point.y - passes->y) * share,
                                                   FlightKind::AwayFrom,
                                                   0.0f,
                                                   FlightRank::Home,
                                                   endsAtMs};
        }
    std::size_t const count = std::min<std::size_t>(chasers.count, FIGHT_UNITS_MAX);
    for (std::size_t i = 0; i < count; ++i)
    {
        FlightChaser const& chaser = chasers.units[i];
        if (homes && chaser.fightsBot)
            out.entries[out.count++] = FlightEntry{
                FlightAnchor::Point, 0, chaser.homeX, chaser.homeY, homeKind, homeRange, FlightRank::Home, endsAtMs};
    }
    for (std::size_t i = 0; i < count; ++i)
    {
        FlightChaser const& chaser = chasers.units[i];
        if (chaser.fightsBot)
            out.entries[out.count++] =
                FlightEntry{FlightAnchor::Unit, chaser.guid,       0.0f,    0.0f, FlightKind::FartherThan,
                            chaser.reachYards,  FlightRank::Reach, endsAtMs};
    }
    if (water)
    {
        out.entries[out.count++] =
            FlightEntry{FlightAnchor::Point, 0,       water->x, water->y, FlightKind::Within, WATER_SPOT_YARDS,
                        FlightRank::Trail,   endsAtMs};
        return;
    }
    if (!named)
        return;
    out.entries[out.count++] = FlightEntry{
        FlightAnchor::Point, 0, point.x, point.y, FlightKind::Within, FLIGHT_TRAIL_YARDS, FlightRank::Trail, endsAtMs};
}

// How a flight ends; On while it goes on
enum class FlightOutcome : std::uint8_t
{
    On,
    Reset,  // no creature fights the bot any more
    Died,
    Ground,  // the ground leaves the fleeing bot no step (AS.39: no way, or no ground under it): it turns and the
             // fight is judged again. AT.7: a forecast after the take ends nothing (builds before AT6b wrote
             // `caught`, for a forecast that turned too)
    Bound,   // the take's forecast to the last reset and one leash timer more have passed (AS29): it turns as at ground
    Turned,  // AS29b (AS.46): staying keeps the reserve again (JudgeTurn, AZ12): the bot fights what follows it
    Spot,    // awareness-7 AZ21d: the bot runs and gets nowhere (OnOneSpot): it turns with the health it has left
    Count
};

constexpr char const* Word(FlightOutcome outcome)
{
    switch (outcome)
    {
        case FlightOutcome::On:
            return "on";
        case FlightOutcome::Reset:
            return "reset";
        case FlightOutcome::Died:
            return "died";
        case FlightOutcome::Ground:
            return "ground";
        case FlightOutcome::Bound:
            return "bound";
        case FlightOutcome::Turned:
            return "turned";
        case FlightOutcome::Spot:
            return "spot";
        default:
            return "?";
    }
}

// The ends after which the bot fights to the end: the fight has no other flight (FlightClosed)
constexpr bool ClosesFlights(FlightOutcome end) { return end == FlightOutcome::Bound || end == FlightOutcome::Spot; }

// AS29 (AS.42): a flight ends by reset only this long after the last creature stopped fighting the bot
constexpr std::uint32_t FLIGHT_QUIET_MS = 1000;

// The flight as its next step reads it, the chasers read again
struct FlightNow
{
    bool dead = false;
    std::uint8_t fighting = 0;  // creatures that fight the bot now; a joiner is a chaser under the same bound
    bool noGround = false;      // the layer's last step found no way on the ground, or no ground under the bot (AS.39)
    std::uint32_t takeMs = 0;
    std::uint32_t boundMs = 0;  // FlightBoundOf at the take
    std::uint32_t nowMs = 0;
    std::uint32_t foughtMs = 0;  // the take, or the last step at which a creature fought the bot
    bool turns = false;   // AS29b: the turn's answer at this step (JudgeTurn), when the step asked it (TurnAsked)
    bool onSpot = false;  // AZ21d: the bot runs on one spot (OnOneSpot)
};

// The bound of a flight (AS29): the take's forecast ms to the last reset plus one timer, the longest among the chasers;
// a forecast that never resets counts that timer in its place
inline std::uint32_t FlightBoundOf(FlightChasers const& chasers, std::uint32_t lastResetMs)
{
    std::uint32_t timer = 0;
    for (std::size_t i = 0; i < std::min<std::size_t>(chasers.count, FIGHT_UNITS_MAX); ++i)
        if (chasers.units[i].fightsBot)
            timer = std::max(timer, chasers.units[i].timerSeconds);
    std::uint32_t const timerMs = timer * 1000;
    return (lastResetMs == FLIGHT_NEVER_MS ? timerMs : lastResetMs) + timerMs;
}

// AT.7: the forecast is the take's gate and nothing else. A taken flight ends by a death, a reset, a turn, the ground,
// a spot it does not leave or its bound; a forecast that fails after the take (a creature that joins from far behind, a
// blow) ends nothing, and the bound ends every flight a creature keeps fighting
constexpr FlightOutcome FlightNext(FlightNow const& now)
{
    if (now.dead)
        return FlightOutcome::Died;
    // Nobody fights it: on for one quiet second, whatever the ground says, then reset
    if (now.fighting == 0)
        return now.nowMs - now.foughtMs >= FLIGHT_QUIET_MS ? FlightOutcome::Reset : FlightOutcome::On;
    // AS29b: a fight the bot would take ends the flight before ground that leaves no step (both fight; the word says
    // why)
    if (now.turns)
        return FlightOutcome::Turned;
    if (now.noGround)
        return FlightOutcome::Ground;
    if (now.nowMs - now.takeMs >= now.boundMs)
        return FlightOutcome::Bound;
    if (now.onSpot)
        return FlightOutcome::Spot;
    return FlightOutcome::On;
}

// AS29b (AS.46): a flight asks whether to turn when its chasers changed, else this often
constexpr std::uint32_t FLIGHT_TURN_ASK_MS = 1000;

constexpr bool TurnAsked(bool chasersChanged, std::uint32_t askedMs, std::uint32_t nowMs)
{
    return chasersChanged || nowMs - askedMs >= FLIGHT_TURN_ASK_MS;
}

// AZ12: a fight's facts as the judgement read them, kept to name what changed until the turn
struct FightStand
{
    std::uint8_t units = 0;
    std::uint8_t beside = 0;   // the members the leave counts (JudgedBeside)
    std::uint32_t theirs = 0;  // the units' price, thousandths
    double health = 0.0;       // the side's, as a share
};

inline FightStand StandOf(FightInput const& fight, FightAnswer const& answer)
{
    std::size_t const members = std::min<std::size_t>(fight.memberCount, FIGHT_MEMBERS_MAX);
    return FightStand{
        answer.chaserCount,
        static_cast<std::uint8_t>(std::count_if(fight.members.begin(), fight.members.begin() + members, JudgedBeside)),
        answer.theirs, SidePct(fight.healthPct, fight.petShare, fight.petPct) / 100.0};
}

// AZ12: what turned a flight since its fight was judged (the reason of the end's row)
enum class TurnWhy : std::uint8_t
{
    Fewer,    // fewer units
    Mate,     // more members beside the bot
    Cheaper,  // the same units cost less (hurt or held)
    Healed,   // the side's health rose
    Flight,   // none of these (a cooldown ready, a member healed)
    Count
};

constexpr char const* Word(TurnWhy why)
{
    switch (why)
    {
        case TurnWhy::Fewer:
            return "fewer";
        case TurnWhy::Mate:
            return "mate";
        case TurnWhy::Cheaper:
            return "cheaper";
        case TurnWhy::Healed:
            return "healed";
        case TurnWhy::Flight:
            return "flight";
        default:
            return "?";
    }
}

struct TurnAnswer
{
    bool turns = false;
    TurnWhy why = TurnWhy::Flight;
    FightAnswer fight;   // the leave's judgement of the fight now
    double share = 1.0;  // its StayShare
};

// With as many units and no more members: what gave more of the health staying keeps, the units' price or the health
inline TurnWhy TurnWhyOf(FightStand const& taken, FightStand const& now, double worth, double share)
{
    if (now.units < taken.units)
        return TurnWhy::Fewer;
    if (now.beside > taken.beside)
        return TurnWhy::Mate;
    double const then = taken.theirs / 1000.0 / worth;
    double const price = now.theirs / 1000.0 / worth;
    double const cheaper = (then * then - price * price) * share;
    double const healed = now.health - taken.health;
    if (std::max(cheaper, healed) <= 0.0)
        return TurnWhy::Flight;
    return cheaper >= healed ? TurnWhy::Cheaper : TurnWhy::Healed;
}

// AZ12: the turn asks the leave's own judgement (JudgeFight) on the whole fight as it is now, read as the leave reads
// it (Awareness::FightInputOf): the flight turns when staying is forecast to end above TURN_MARGIN. A leave needs an
// end at or below LEAVE_MARGIN, so no state gives leave and turn. The units a member holds count too: the leave counts
// them. The end is asked and not the verdict: a leave the forecast refuses is a stay as well. No turn where the leave
// does not judge (FightScope other than Judged; the flight's own mark, `fled`, is taken off), for a flight of the
// engine rule's leave (`unfightable`: a turn would loop with the engine's retry), or while the fight holds fewer units
// than `fighting`, the chasers that fight the bot now. `taken`: the fight as last judged before the flight. After a
// turn the bot may leave again, away from the fight's takes (FlightClosed)
inline TurnAnswer JudgeTurn(FightInput fight, FightStand const& taken, std::uint8_t fighting, bool unfightable)
{
    TurnAnswer answer;
    if (unfightable || fighting == 0 || fight.count < fighting)
        return answer;
    fight.fled = false;
    answer.fight = JudgeFight(fight);
    FightStand const now = StandOf(fight, answer.fight);
    double const worth = FoughtWorth(fight);
    answer.share = StayShare(fight, worth, now.health);
    double margin = TURN_MARGIN;
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::TurnNoMargin)
        margin = LEAVE_MARGIN;
    if (flightMutant == FlightMutant::TurnMembersWhole)
    {
        double side = worth;
        for (std::size_t i = 0; i < std::min<std::size_t>(fight.memberCount, FIGHT_MEMBERS_MAX); ++i)
            if (JudgedBeside(fight.members[i]))
                side += std::sqrt(MemberTerm(fight.members[i]));
        double const cost = answer.fight.theirs / 1000.0 / side;
        answer.fight.stayEnd = now.health - cost * cost;
    }
#endif
    answer.turns = answer.fight.scope == FightScope::Judged && answer.fight.stayEnd > margin;
    if (answer.turns)
        answer.why = TurnWhyOf(taken, now, worth, answer.share);
    return answer;
}

// AX2: a fight's next flight begins at least this far from each of its takes, so no fight loops on one spot
constexpr float FLIGHT_AGAIN_YARDS = 10.0f;

// Where a flight of the fight was taken
struct TakePlace
{
    std::uint32_t mapId = 0;
    float x = 0.0f;
    float y = 0.0f;
};

// The distance to the nearest take on this map; infinite with none
inline float YardsFromTakes(std::span<TakePlace const> takes, TakePlace const& at)
{
    float nearest = std::numeric_limits<float>::infinity();
    for (TakePlace const& take : takes)
        if (take.mapId == at.mapId)
            nearest = std::min(nearest, std::hypot(at.x - take.x, at.y - take.y));
    return nearest;
}

// The end the fight remembers: `bound` and `spot` stay, also after a later flight of the engine rule's leave
constexpr FlightOutcome KeptEnd(FlightOutcome kept, FlightOutcome end) { return ClosesFlights(kept) ? kept : end; }

// AX2: the fight's last flight, what its lesson reads: the side's health at the take, the leave's `theirs` there and
// the flight's own end (On while it runs)
struct LastFlight
{
    bool taken = false;
    float takePct = -1.0f;
    std::uint32_t still = 0;
    FlightOutcome end = FlightOutcome::On;
};

constexpr void NoteTake(LastFlight& last, float takePct, std::uint32_t still)
{
    bool keeps = false;
#ifdef AWARENESS_FLIGHT_MUTANTS
    keeps = last.taken && flightMutant == FlightMutant::FirstTakeKept;
#endif
    if (!keeps)
    {
        last.takePct = takePct;
        last.still = still;
    }
    last.taken = true;
    last.end = FlightOutcome::On;
}

// AX28a: a fight that opens while the flight still runs is fled from its open on: its lesson counts no health lost
// before it, and none gained between the two fights
inline void OpenInFlight(LastFlight& last, float startPct)
{
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::OpenKeepsTake)
        return;
#endif
    last.takePct = startPct;
}

// Whether the fight, now closed, was lost at that flight's take. A death: only when the flight ran until it. Alive: not
// after `ground` (nothing happened) or `turned` (the bot fought on and won); `reset`, `bound`, `spot` and a flight
// still under way stay a loss
constexpr bool LostAtTake(LastFlight const& last, bool died)
{
    if (!last.taken)
        return false;
    if (last.end == FlightOutcome::On || last.end == FlightOutcome::Died)
        return true;
    return !died && (last.end == FlightOutcome::Reset || ClosesFlights(last.end));
}

// The lesson's flight, once its `died` is set
constexpr void SetFlight(FightLesson& lesson, LastFlight const& last)
{
    lesson.fled = LostAtTake(last, lesson.died);
    lesson.takePct = last.takePct;
    lesson.still = last.still;
}

// AX2 (AX.5): whether the fight's last end (On: no flight ended in it) forbids another flight here. After `bound`
// and `spot` the bot fights to the end; after each other end it may leave again, away from the fight's takes
inline bool FlightClosed(FlightOutcome lastEnd, float yardsFromTake)
{
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::AgainAnywhere)
        return lastEnd == FlightOutcome::Bound;
    if (flightMutant == FlightMutant::BoundAsReset && lastEnd == FlightOutcome::Bound)
        lastEnd = FlightOutcome::Reset;
    if (flightMutant == FlightMutant::SpotAgain && lastEnd == FlightOutcome::Spot)
        lastEnd = FlightOutcome::Reset;
#endif
    return ClosesFlights(lastEnd) || (lastEnd != FlightOutcome::On && yardsFromTake < FLIGHT_AGAIN_YARDS);
}

// The take's guard: FlightClosed; the engine rule's leave (unfightable) passes after `bound` and `spot` and keeps
// the distance. None while a spell's movement carries the bot (AT.8): the next tick judges it landed
inline bool MayTakeFlight(FlightOutcome lastEnd, float yardsFromTake, bool unfightable, bool carried)
{
    bool const passes = unfightable && ClosesFlights(lastEnd);
    return !carried && !FlightClosed(passes ? FlightOutcome::Reset : lastEnd, yardsFromTake);
}

// What the moments of active fleeing read (§3.10 part 5)
struct FleeFacts
{
    bool fleeing = false;        // a flight is under way: from the take to its end
    bool chaserInReach = false;  // a chaser's strike-reach entry is broken: the bot stands within that reach
};

struct FleeMoments
{
    bool fleeing = false;
    bool inReach = false;

    bool operator==(FleeMoments const&) const = default;
};

// The two moments (AS.28's triggers `fleeing` and `fleeing in reach`), false outside a flight
constexpr FleeMoments MomentsOf(FleeFacts const& facts)
{
    return FleeMoments{facts.fleeing, facts.fleeing && facts.chaserInReach};
}

// The `Retreat` end row's id (AW17): the yards walked (whole, at most 65535) | the whole seconds since the take (at
// most 65535) << 16
constexpr std::uint32_t RetreatEndId(float yards, std::uint32_t ms)
{
    std::uint32_t const whole = yards <= 0.0f       ? 0u
                                : yards >= 65535.0f ? 65535u
                                                    : static_cast<std::uint32_t>(yards + 0.5f);
    return whole | (std::min<std::uint32_t>(ms / 1000, 0xFFFFu) << 16);
}

// Its amount: the health lost from the take to the lowest since, in whole % of the maximum (0 with no maximum)
constexpr std::int64_t RetreatLostPct(std::uint32_t startHealth, std::uint32_t lowestHealth, std::uint32_t maxHealth)
{
    if (maxHealth == 0 || lowestHealth >= startHealth)
        return 0;
    return static_cast<std::int64_t>((static_cast<std::uint64_t>(startHealth - lowestHealth) * 100 + maxHealth / 2) /
                                     maxHealth);
}

// AT5b: the `Retreat refused` row's amount, one int64: the forecast's health at the end of leaving, then of staying
// (whole % of the maximum, signed, each offset by 32768, 16 bits each), the units' price (thousandths, 16 bits) and the
// bot's worth (hundredths, 12 bits)
inline std::int64_t RetreatRefusedAmount(double leaveEnd, double stayEnd, std::uint32_t theirs, double worth)
{
    auto const pct = [](double share)
    { return static_cast<std::int64_t>(std::lround(std::clamp(share * 100.0, -32768.0, 32767.0))) + 32768; };
    std::int64_t const price = std::min<std::uint32_t>(theirs, 0xFFFF);
    std::int64_t const hundredths = std::lround(std::clamp(worth * 100.0, 0.0, 4095.0));
    return pct(leaveEnd) | (pct(stayEnd) << 16) | (price << 32) | (hundredths << 48);
}

// AS27b (F1 settled 2): the `Retreat moves` row written with every end. Its id: the turns of more than 90 degrees | the
// creatures pulled << 16, each at most 65535
constexpr std::uint32_t RetreatMovesId(std::uint32_t turns, std::uint32_t pulled)
{
    return std::min<std::uint32_t>(turns, 0xFFFFu) | (std::min<std::uint32_t>(pulled, 0xFFFFu) << 16);
}

// Its amount: the nearest the bot came to the centre of a creature whose radius a decided step entered while it did
// not fight the bot, whole yards (rounded down, 0 to 254); RETREAT_NONE_ENTERED when no step entered one (yards < 0)
constexpr std::int64_t RETREAT_NONE_ENTERED = 255;

constexpr std::int64_t RetreatNearestAmount(float yards)
{
    if (yards < 0.0f)
        return RETREAT_NONE_ENTERED;
    return yards >= 254.0f ? 254 : static_cast<std::int64_t>(yards);
}

// AS27b (F1 settled 2, 3): what the flight's ticks watch. The turn: the way walked in each FLIGHT_TURN_MS (at least
// FLIGHT_TURN_YARDS) against the last such way; more than 90 degrees between them is one turn. The slow: the bot's
// places in a ring, one each FLIGHT_SAMPLE_MS; the first moment its way (planar, place to place: a run out and back is
// not slow, the turn counts it) since its newest place at least FLIGHT_SLOW_MS old is under FLIGHT_SLOW_YARDS, while
// nothing held it in that window (the take counts as held)
constexpr std::uint32_t FLIGHT_TURN_MS = 1000;
constexpr float FLIGHT_TURN_YARDS = 1.0f;
constexpr std::uint32_t FLIGHT_SLOW_MS = 3000;
constexpr float FLIGHT_SLOW_YARDS = 3.0f;
constexpr std::uint32_t FLIGHT_SAMPLE_MS = 250;
// awareness-7 AZ21d: the bot runs on one spot when it is under FLIGHT_SPOT_YARDS from where it was FLIGHT_SPOT_MS ago
// (the straight distance, not the way walked) and ran all that time; so a pocket narrower than that always ends it. Set
// from two long runs' flights (awareness-7 NOTES, AZ21d): 9 s and 10 yd catch 90 of 92 such flights, 13 s and 10 s
// (medians) before their end, and cut 46 of the 1,078 that ran longer than the window and got away; 5 s and 10 yd cut
// 133
constexpr std::uint32_t FLIGHT_SPOT_MS = 9000;
constexpr float FLIGHT_SPOT_YARDS = 10.0f;
constexpr std::size_t FLIGHT_SAMPLES = 40;  // 10 s of places: the longest window and a late tick
static_assert(FLIGHT_SAMPLES * FLIGHT_SAMPLE_MS > std::max(FLIGHT_SLOW_MS, FLIGHT_SPOT_MS),
              "the ring holds the whole window");

struct FlightWatch
{
    std::array<TrailPoint, FLIGHT_SAMPLES> samples{};
    std::uint8_t next = 0;
    std::uint8_t count = 0;
    float turnX = 0.0f;  // the place the current way started at, and when
    float turnY = 0.0f;
    std::uint32_t turnMs = 0;
    float wayX = 0.0f;  // the last way's direction (unit length) once there is one
    float wayY = 0.0f;
    bool hasWay = false;
    std::uint32_t heldMs = 0;  // the last moment something held the bot
    std::uint32_t turns = 0;
    bool slow = false;          // the slow was seen (once per flight)
    std::uint32_t stillMs = 0;  // the last moment the bot did not run (OnOneSpot; the take counts as one)
#ifdef AWARENESS_FLIGHT_MUTANTS
    float takeX = 0.0f;
    float takeY = 0.0f;
#endif
};

inline FlightWatch WatchFrom(float x, float y, std::uint32_t takeMs)
{
    FlightWatch watch;
    watch.samples[0] = TrailPoint{x, y, takeMs};
    watch.next = 1;
    watch.count = 1;
    watch.turnX = x;
    watch.turnY = y;
    watch.turnMs = takeMs;
    watch.heldMs = takeMs;
    watch.stillMs = takeMs;
#ifdef AWARENESS_FLIGHT_MUTANTS
    watch.takeX = x;
    watch.takeY = y;
#endif
    return watch;
}

// AZ21d: whether the flight runs on one spot at this tick (the ring holds the ticks before it). still: the bot does not
// run now and is not meant to (something holds it, it casts, or it waits in the water that sheds its chasers); the
// window counts from the last such moment. Reads only the few places older than the window
inline bool OnOneSpot(FlightWatch& watch, float x, float y, std::uint32_t nowMs, bool still)
{
    if (still)
        watch.stillMs = nowMs;
    if (nowMs - watch.stillMs < FLIGHT_SPOT_MS)
        return false;
    TrailPoint const* from = nullptr;
    for (std::size_t k = watch.count; k > 0; --k)
    {
        TrailPoint const& at = watch.samples[(watch.next + FLIGHT_SAMPLES - k) % FLIGHT_SAMPLES];
        if (nowMs - at.ms < FLIGHT_SPOT_MS)
            break;
        from = &at;
    }
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::SpotFromTake)
        return std::hypot(x - watch.takeX, y - watch.takeY) < FLIGHT_SPOT_YARDS;
    if (from && flightMutant == FlightMutant::SpotWayWalked)
    {
        float walked = 0.0f;
        float lastX = x;
        float lastY = y;
        for (std::size_t k = 1; k <= watch.count; ++k)
        {
            TrailPoint const& at = watch.samples[(watch.next + FLIGHT_SAMPLES - k) % FLIGHT_SAMPLES];
            walked += std::hypot(lastX - at.x, lastY - at.y);
            lastX = at.x;
            lastY = at.y;
            if (&at == from)
                break;
        }
        return walked < FLIGHT_SPOT_YARDS;
    }
#endif
    return from && std::hypot(x - from->x, y - from->y) < FLIGHT_SPOT_YARDS;
}

// One tick of the flight at the bot's place; true at the moment the slow is first seen, `advanced` the window's yards
inline bool WatchStep(FlightWatch& watch, float x, float y, std::uint32_t nowMs, bool held, float& advanced)
{
    if (held)
        watch.heldMs = nowMs;
    if (nowMs - watch.turnMs >= FLIGHT_TURN_MS)
    {
        float const dx = x - watch.turnX;
        float const dy = y - watch.turnY;
        float const yards = std::hypot(dx, dy);
        if (yards >= FLIGHT_TURN_YARDS)
        {
            if (watch.hasWay && dx * watch.wayX + dy * watch.wayY < 0.0f)
                ++watch.turns;
            watch.wayX = dx / yards;
            watch.wayY = dy / yards;
            watch.hasWay = true;
        }
        watch.turnX = x;
        watch.turnY = y;
        watch.turnMs = nowMs;
    }
    TrailPoint const& newest = watch.samples[(watch.next + FLIGHT_SAMPLES - 1) % FLIGHT_SAMPLES];
    if (!watch.count || nowMs - newest.ms >= FLIGHT_SAMPLE_MS)
    {
        watch.samples[watch.next] = TrailPoint{x, y, nowMs};
        watch.next = static_cast<std::uint8_t>((watch.next + 1) % FLIGHT_SAMPLES);
        watch.count = static_cast<std::uint8_t>(std::min<std::size_t>(watch.count + 1u, FLIGHT_SAMPLES));
    }
    if (watch.slow || nowMs - watch.heldMs < FLIGHT_SLOW_MS)
        return false;
    float walked = 0.0f;
    float lastX = x;
    float lastY = y;
    for (std::size_t k = 0; k < watch.count; ++k)
    {
        TrailPoint const& at = watch.samples[(watch.next + FLIGHT_SAMPLES - 1 - k) % FLIGHT_SAMPLES];
        walked += std::hypot(lastX - at.x, lastY - at.y);
        lastX = at.x;
        lastY = at.y;
        if (nowMs - at.ms < FLIGHT_SLOW_MS)
            continue;
        advanced = walked;
        watch.slow = walked < FLIGHT_SLOW_YARDS;
        return watch.slow;
    }
    return false;
}
}  // namespace AwarenessRules

#endif
