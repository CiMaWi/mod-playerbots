/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FIGHTSHIFTRULES_H
#define _PLAYERBOT_FIGHTSHIFTRULES_H

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "AwarenessRules.h"
#include "FightPlaceRules.h"
#include "SteeringRanks.h"
#include "SteeringRules.h"

// Movement in a fight because of a creature that is not in it (awareness-4 INTERFACE.md §1, AU11): the bot leads its
// melee enemies out of a creature's reach or call, or a ranged bot keeps clear between its casts. A pure function of
// the facts, a small state and the time: rows for the steering layer out (Source::Shift), no log row and no order.
// Game-free, std only, fixed arrays. Proven by tests/fight-shift-selftest.cpp against the interface's twelve
// invariants.
//
// `Asks` is what only the engine can answer, asked lazily and in winning order:
//   AwarenessRules::WalkAnswer Ground(Point to)                       the straight way from the bot: Walk::Yes, its z
//   bool SeesGround(Point to, float z)                                from the bot's eye
//   bool Answers(std::uint64_t enemy, std::uint64_t creature)         CanAssistTo for the pair, without sight
//   bool Sees(Point place, float z, std::uint64_t creature)           sight between a place and a creature
//   bool Died(std::uint64_t enemy)                                    of an enemy that is not among the units
//   AwarenessRules::Picture const* Look()                             the bot's picture, asked once a cause is found;
//                                                                     none: no clear ground
//   bool SeesTarget()                                                 the reach region's anchor, for the hold
//
// Choices the interface leaves open:
// - A creature's keep-out "covers the reach region or the way to it" where the bot uses the region: the place it stands
//   at, or the straight way to the region's edge. A creature that covers only another part of it moves nobody.
// - A point and the way to it are tested against every creature's disc whatever the bot sees now: a wall it sees past
//   from there shields nothing. The height band is measured along the way, at the ground's height.
// - A bot inside a keep-out may walk out of it: its way enters one only where it comes nearer to the centre.
// - A search that asked TESTS_MAX times goes on at the next step with what it refused; the way back waits until every
//   clear candidate is refused. A search that found nothing rests SEARCH_REST_MS, and so does the look for a cause
//   that asked more than TESTS_MAX times for creatures no enemy sees. The step at the end of the bot's own cast asks up
//   to GAP_TESTS_MAX times (AU12b): the next cast may follow at once, and a search cut short would wait for its end.
// - After another move of the bot's a lead goes on only when its point passes its tests from where the bot stands now.
// - A lead may end ArriveYards short of its point (the layer's steps are no finer), so the tests of a place hold there
//   too, and the cause is left at either.
// - A creature in call of an enemy still on its way to the bot starts no lead when none is in call of where that enemy
//   will stand beside the bot: standing spares the walk.
namespace FightShiftRules
{
using Steering::Rank;
using SteeringRules::Anchor;
using SteeringRules::Entry;
using SteeringRules::Kind;
using SteeringRules::Point;
using SteeringRules::Unit;

// Tuning values
constexpr std::uint8_t SHIFTS_PER_FIGHT = 2;
constexpr float SHIFT_MAX_YARDS = 15.0f;
constexpr float CALL_MARGIN_YARDS = 3.0f;
constexpr float LEASH_YARDS = 30.0f;  // the core's CreatureLeashRadius, planar from the enemy's home
constexpr float LEASH_MARGIN_YARDS = 5.0f;
constexpr std::uint32_t BOUND_SLACK_MS = 2000;
// A pull's lead (GivePull): at its point the bot waits for the creature to come this near
constexpr float PULL_NEAR_YARDS = 5.0f;
constexpr float RING_YARDS = 3.0f;
constexpr float HOLD_NEAR_YARDS = 5.0f;   // the ranged hold: a creature's keep-out this near the bot
constexpr float RAISE_NEAR_YARDS = 3.5f;  // a keep-out this near the rest of a lead's way keeps its rank
constexpr float TRAIL_SPOT_YARDS = 2.5f;  // between two candidates of the way back
constexpr float SEARCH_MOVED_YARDS = 1.0f;
constexpr std::uint32_t SEARCH_REST_MS = 1000;
constexpr std::uint32_t TESTS_MAX = 12;      // ground and sight asks after which a call starts no further candidate
constexpr std::uint32_t GAP_TESTS_MAX = 48;  // ... at the step after the bot's own cast, the one gap it may get
constexpr std::uint32_t LEAD_DUE_MS = 2500;  // so long a melee bot's casts wait for a lead: a search takes up to 1.9 s
constexpr std::size_t LEAD_ENEMIES_MAX = 8;

constexpr std::size_t RINGS = 5;
static_assert(RINGS * RING_YARDS <= SHIFT_MAX_YARDS, "the rings stay within a shift");
constexpr std::size_t RING_SPOTS = 3 * RINGS * (RINGS + 1);  // ring k holds 6k
constexpr std::size_t TRAIL_SPOTS = 32;
constexpr std::size_t ROWS_MAX = SteeringRules::UNITS_MAX + 1;  // the goal, and at most one row per unit

// The selftest's wrong rules; outside its build Wrong is false at compile time
enum class Mutant : std::uint8_t
{
    None,
    SightNotAsked,
    ViewNotAsked,
    BackPreferred,
    EarlierCauseForgotten,
    LeftKeepsMargin,
    LeadsNoEnemy,
    AnswerNotAsked,
    SightFromEnemy,
    PathIsCause,
    HoldsAlways,
    NoBound,
    NoLeash,
    BeginsCasting,
    NoDrops,
    LeadsCaster,
    LeadsCasting,
    RankBelowReach,
    GroundNotAsked,
    ShiftsUncounted,
    WayNotTested,
    CauseStaysLifted,
    TargetElsewhere,
    ResumesPassed,
    ResumesUntested,
    HoldsUnseen,
    GapCutShort,
    PullNotAwaited,
    PullJoinIgnored,
    ShooterAwaits,
    CastsThoughDue,
    DueForEver
};

#ifdef FIGHT_SHIFT_RULES_MUTANTS
inline Mutant mutant = Mutant::None;
inline bool Wrong(Mutant which) { return mutant == which; }
#else
constexpr bool Wrong(Mutant) { return false; }
#endif

// What the rule needs of a unit beside SteeringRules::Unit
struct UnitFacts
{
    bool creature = true;  // not a player and not a pet
    bool hostile = true;   // AwarenessRules::Side::Enemy: a neutral creature answers no call (AZ10: JoinsBySight)
    bool onPath = false;   // on a waypoint path, a pause on it included
    bool casting = false;
    bool canMove = true;
    bool dead = false;
};

struct Facts
{
    std::uint32_t nowMs = 0;
    bool inFight = false;
    bool flees = false;
    bool canOrder = true;     // false: dead, told to stay, in a vehicle or water, no mesh
    bool foreignHas = false;  // a move or a stop that is not the layer's has the bot
    bool casting = false;     // its own cast or channel
    bool castEnded = false;   // ... ended since the last step
    bool hasFightRow = false;
    bool ranged = false;  // a ranged bot or a healer: it keeps clear between casts
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float speed = 0.0f;  // 0 when it cannot move
    float petYards = 0.0f;
    std::uint64_t attackId = 0;  // the unit the bot attacks; 0 for a healer or none
    std::uint64_t targetId = 0;  // the reach region's anchor (a healer's: the patient) and radius
    float reach = 0.0f;
    float callRadius = 10.0f;  // the core's CreatureFamilyAssistanceRadius
    // The near picture, and per unit what it does not hold
    Unit const* units = nullptr;
    UnitFacts const* more = nullptr;
    std::size_t unitCount = 0;
    AwarenessRules::Trail const* trail = nullptr;  // none: no way back
    std::uint32_t mapId = 0;
};

enum class Cause : std::uint8_t
{
    None,
    Reach,   // its default keep-out covers where the bot fights
    Assist,  // an enemy's call would bring it
    Pull     // none: the bot drew its one enemy out of a group, to a point its plan gave (GivePull)
};

enum class Pass : std::uint8_t
{
    None,
    Clear,
    Back,
    Given  // a pull's: no search
};

enum class End : std::uint8_t
{
    None,
    Arrived,
    Passed,       // another move of the bot's carried it past the point
    CauseGone,    // left the picture, died or runs home
    CauseJoined,  // it fights now
    EnemyLeft,    // a living enemy of the lead no longer fights the bot
    EnemiesDead,
    FightOver,
    Flight,
    Stopped,  // the bot may not be ordered any more
    Bound,
    Closed,  // after another move of the bot's the point no longer passes its tests
    Count
};

// The words of the decision rows (literals)
constexpr char const* Word(Cause cause)
{
    return cause == Cause::Reach ? "reach" : cause == Cause::Pull ? "pull" : "call";
}
constexpr char const* Word(Pass pass) { return pass == Pass::Clear ? "clear" : pass == Pass::Given ? "pull" : "back"; }
constexpr char const* Word(End end)
{
    switch (end)
    {
        case End::Arrived:
            return "arrived";
        case End::Passed:
            return "passed";
        case End::CauseGone:
            return "cause_gone";
        case End::CauseJoined:
            return "cause_joined";
        case End::EnemyLeft:
            return "enemy_left";
        case End::EnemiesDead:
            return "enemies_dead";
        case End::FightOver:
            return "fight_over";
        case End::Flight:
            return "flight";
        case End::Stopped:
            return "stopped";
        case End::Bound:
            return "bound";
        case End::Closed:
            return "closed";
        default:
            return "?";
    }
}

// What holds the next lead back, for its row
enum class Held : std::uint8_t
{
    None,      // no cause
    Order,     // it flees, cannot be ordered or cannot move
    Foreign,   // another move has the bot
    Casting,   // its own cast
    Rests,     // the search found nothing and rests
    Searches,  // it is not over
    Chaser,    // an enemy that would not follow, or none on the bot
    Spent,     // the fight had its leads
    Count
};
constexpr char const* Word(Held held)
{
    constexpr std::array<char const*, static_cast<std::size_t>(Held::Count)> WORDS{
        "none", "order", "foreign", "casting", "rests", "searches", "chaser", "spent"};
    return WORDS[static_cast<std::size_t>(held)];
}

// How long each has held it since the last step without a cause
struct Holdup
{
    Held last = Held::None;
    std::uint32_t lastMs = 0;
    std::array<std::uint32_t, static_cast<std::size_t>(Held::Count)> ms{};
};

struct Lead
{
    bool runs = false;
    bool yielded = false;  // a foreign move had the bot since it began
    bool waits = false;    // ... and has it since the last step
    Cause cause = Cause::None;
    Pass pass = Pass::None;
    std::uint64_t causeId = 0;
    Point from;
    Point at;
    std::uint32_t beganMs = 0;
    std::uint32_t endsMs = 0;
    bool there = false;  // a pull's: at its point since thereMs
    std::uint32_t thereMs = 0;
    std::uint32_t comesMs = 0;  // ... and so long there for its enemy to come up
    std::array<std::uint64_t, LEAD_ENEMIES_MAX> enemies{};
    std::uint8_t enemyCount = 0;
    Held heldBy = Held::None;  // what held it back the longest, and how long
    std::uint32_t heldMs = 0;
};

// A search for a point, over several steps while its asks run out
struct Search
{
    bool open = false;
    bool spent = false;  // nothing found: it rests until restMs
    Point from;
    float angle = 0.0f;  // the rings' first direction: away from the cause
    std::uint32_t restMs = 0;
    std::bitset<RING_SPOTS + TRAIL_SPOTS> refused;  // by an ask
};

struct State
{
    std::uint8_t shifts = 0;  // leads begun in this fight, and their causes
    std::array<std::uint64_t, SHIFTS_PER_FIGHT> causes{};
    Lead lead;
    Search search;
    bool due = false;         // the last look found a cause, and an enemy to lead
    std::uint32_t dueMs = 0;  // ... for the first time since the fight's begin or its last lead; 0: never
    Holdup holdup;
};

inline void NoteHeld(State& state, Held held, std::uint32_t nowMs)
{
    Holdup& holdup = state.holdup;
    if (held == Held::None)
    {
        holdup = Holdup{};
        return;
    }
    if (holdup.last != Held::None)
        holdup.ms[static_cast<std::size_t>(holdup.last)] += nowMs - holdup.lastMs;
    holdup.last = held;
    holdup.lastMs = nowMs;
}

// A lead has a cause and its search is not given up: a melee bot begins no cast now, which would hold the lead back to
// its end (awareness-8 BA10). LEAD_DUE_MS at most for each lead
inline bool LeadDue(State const& state, std::uint32_t nowMs)
{
    if (Wrong(Mutant::CastsThoughDue))
        return false;
    return state.due && !state.lead.runs && (nowMs - state.dueMs < LEAD_DUE_MS || Wrong(Mutant::DueForEver));
}

struct Result
{
    State state;
    std::size_t count = 0;
    std::size_t lost = 0;  // rows that found no room
    bool began = false;
    bool holds = false;      // the ranged hold
    bool firstStep = false;  // the search opened at this step
    End ended = End::None;
    Lead lead;                // the lead that began, runs or ended at this step
    std::uint32_t tests = 0;  // ground and sight asks
};

inline std::size_t Find(Facts const& f, std::uint64_t id)
{
    std::size_t u = 0;
    while (id && u < f.unitCount && f.units[u].id != id)
        ++u;
    return id ? u : f.unitCount;
}

// The layer orders stretches of ORDER_SECONDS, so it brings the bot no nearer to a point than half of one: the goal's
// range, and where a lead ends
inline float ArriveYards(float speed)
{
    return 0.5f * speed * SteeringRules::ORDER_SECONDS + SteeringRules::RANK_TOLERANCE_YARDS;
}

inline Point At(Unit const& unit) { return {unit.x, unit.y}; }
inline float Apart(Point a, Point b) { return SteeringRules::Length(SteeringRules::Sub(a, b)); }

// An enemy of the bot (P1): it targets or fights the bot
inline bool IsEnemy(Facts const& f, std::size_t u)
{
    return f.units[u].side == SteeringRules::Side::Enemy && !f.more[u].dead && SteeringRules::Fights(f.units[u]);
}

// A living creature that is in no fight
inline bool IsOutside(Facts const& f, std::size_t u)
{
    Unit const& unit = f.units[u];
    return unit.side == SteeringRules::Side::Enemy && f.more[u].creature && !f.more[u].dead &&
           unit.state == SteeringRules::UnitState::Free && !SteeringRules::Fights(unit);
}

// Its default keep-out as the layer makes it now; with `anywhere`, whatever its sight and height
inline bool KeepOut(Facts const& f, std::size_t u, bool anywhere, Point& centre, float& radius)
{
    if (!IsOutside(f, u))
        return false;
    if (!anywhere)
        return SteeringRules::KeepOutOf(f.units[u], f.petYards, centre, radius);
    Unit unit = f.units[u];
    unit.inSight = true;
    unit.heightToBot = 0.0f;
    return SteeringRules::KeepOutOf(unit, f.petYards, centre, radius);
}

// Where an enemy that follows the bot to `to` ends its chase
inline Point Projected(Unit const& enemy, Point to)
{
    Point const back = SteeringRules::Sub(At(enemy), to);
    float const yards = SteeringRules::Length(back);
    if (yards <= enemy.closesTo)
        return At(enemy);
    return SteeringRules::Add(to, SteeringRules::Scale(back, enemy.closesTo / yards));
}

// The place part of "would assist" (P2): AwarenessRules::WouldAssistByPlace for the enemy standing at (at, z)
inline bool InCall(Facts const& f, std::size_t creature, std::uint64_t enemyId, Point at, float z,
                   float margin = CALL_MARGIN_YARDS)
{
    Unit const& unit = f.units[creature];
    float const radius = f.callRadius + margin;
    if (!IsOutside(f, creature) || Apart(At(unit), at) > radius)
        return false;
    AwarenessRules::Seen neighbour;
    neighbour.guid = unit.id;
    neighbour.side = f.more[creature].hostile ? AwarenessRules::Side::Enemy : AwarenessRules::Side::Neither;
    neighbour.busy = f.more[creature].onPath ? AwarenessRules::Busy::OnPath : AwarenessRules::Busy::Idle;
    neighbour.x = unit.x;
    neighbour.y = unit.y;
    neighbour.z = unit.z;
    AwarenessRules::Seen target;
    target.guid = enemyId;
    target.x = at.x;
    target.y = at.y;
    target.z = z;
    return AwarenessRules::WouldAssistByPlace(neighbour, target, radius);
}

template <typename Asks>
bool WouldAssist(Facts const& f, Asks const& asks, std::size_t creature, Unit const& enemy, Point at, float z,
                 std::uint32_t& tests, float margin = CALL_MARGIN_YARDS)
{
    if (!InCall(f, creature, enemy.id, at, z, margin))
        return false;
    if (!Wrong(Mutant::AnswerNotAsked) && !asks.Answers(enemy.id, f.units[creature].id))
        return false;
    ++tests;
    return Wrong(Mutant::SightFromEnemy) ? asks.Sees(At(enemy), enemy.z, f.units[creature].id)
                                         : asks.Sees(at, z, f.units[creature].id);
}

// The end of the bot's way to its reach region: its own place when it is in it, or has none
inline Point WayEnd(Facts const& f)
{
    Point const bot{f.x, f.y};
    std::size_t const t = Find(f, f.targetId);
    if (t == f.unitCount)
        return bot;
    Point const to = SteeringRules::Sub(At(f.units[t]), bot);
    float const yards = SteeringRules::Length(to);
    return yards <= f.reach ? bot : SteeringRules::Add(bot, SteeringRules::Scale(to, (yards - f.reach) / yards));
}

// How far the keep-out of a creature that can be a cause stays from the bot's place and its way to the reach region;
// negative where it covers them
inline float ReachGap(Facts const& f, std::size_t u, Point end)
{
    Point centre;
    float radius = 0.0f;
    if ((f.more[u].onPath && !Wrong(Mutant::PathIsCause)) || !KeepOut(f, u, false, centre, radius))
        return std::numeric_limits<float>::max();
    Point const bot{f.x, f.y};
    return SteeringRules::SegmentMin(SteeringRules::Sub(bot, centre), SteeringRules::Sub(end, centre)) - radius;
}

// The enemies a lead would take: all of them, or none (count 0) when one of them is no melee chaser free to follow
struct Enemies
{
    std::array<std::uint8_t, LEAD_ENEMIES_MAX> at{};
    std::size_t count = 0;
};

inline bool Leadable(Facts const& f, Enemies& enemies)
{
    enemies = {};
    for (std::size_t u = 0; u < f.unitCount; ++u)
    {
        if (!IsEnemy(f, u))
            continue;
        Unit const& unit = f.units[u];
        bool const follows = f.more[u].creature && f.more[u].canMove && unit.allowedSpeed > 0.0f &&
                             (!unit.attacksFromRange || Wrong(Mutant::LeadsCaster)) &&
                             (!f.more[u].casting || Wrong(Mutant::LeadsCasting));
        if (!follows || enemies.count == LEAD_ENEMIES_MAX)
            return false;
        enemies.at[enemies.count++] = static_cast<std::uint8_t>(u);
    }
    if (!enemies.count && !Wrong(Mutant::LeadsNoEnemy))
        return false;
    std::size_t const attacked = Find(f, f.attackId);
    return !f.attackId || Wrong(Mutant::TargetElsewhere) || (attacked < f.unitCount && IsEnemy(f, attacked));
}

// What the call is widened by for a creature as a cause: nothing for one an earlier lead of this fight already left,
// which is stepped away from again only when an enemy stands within the call itself (AV.60)
inline float CauseMargin(Facts const& f, State const& state, std::size_t u)
{
    if (!Wrong(Mutant::LeftKeepsMargin))
        for (std::size_t i = 0; i < std::min<std::size_t>(state.shifts, SHIFTS_PER_FIGHT); ++i)
            if (state.causes[i] == f.units[u].id)
                return 0.0f;
    return CALL_MARGIN_YARDS;
}

// The cause of a lead: the creature whose keep-out covers the most, else the one nearest to the enemy that would call
// it; f.unitCount for none
template <typename Asks>
std::size_t FindCause(Facts const& f, Asks const& asks, State const& state, Enemies const& enemies, Cause& kind,
                      std::uint32_t& tests)
{
    Point const end = WayEnd(f);
    std::size_t cause = f.unitCount;
    float least = 0.0f;
    for (std::size_t u = 0; u < f.unitCount; ++u)
    {
        float const gap = ReachGap(f, u, end);
        if (gap < least)
        {
            least = gap;
            cause = u;
        }
    }
    kind = Cause::Reach;
    if (cause < f.unitCount)
        return cause;
    least = std::numeric_limits<float>::max();
    bool stands = true;
    Point const bot{f.x, f.y};
    for (std::size_t e = 0; e < enemies.count; ++e)
    {
        Unit const& enemy = f.units[enemies.at[e]];
        for (std::size_t u = 0; u < f.unitCount; ++u)
        {
            float const yards = Apart(At(f.units[u]), At(enemy));
            bool const pathed = f.more[u].onPath && !Wrong(Mutant::PathIsCause);
            if (!pathed && yards < least &&
                WouldAssist(f, asks, u, enemy, At(enemy), enemy.z, tests, CauseMargin(f, state, u)))
            {
                least = yards;
                cause = u;
            }
        }
    }
    if (cause == f.unitCount)
        return cause;
    for (std::size_t e = 0; stands && e < enemies.count; ++e)
    {
        Unit const& enemy = f.units[enemies.at[e]];
        for (std::size_t u = 0; stands && u < f.unitCount; ++u)
            stands = !WouldAssist(f, asks, u, enemy, Projected(enemy, bot), enemy.z, tests, CauseMargin(f, state, u));
    }
    kind = Cause::Assist;
    return stands ? f.unitCount : cause;
}

// The nearest place to the bot at which a lead to `to` may end
inline Point StopShort(Facts const& f, Point to)
{
    Point const bot{f.x, f.y};
    float const yards = Apart(bot, to);
    float const arrive = ArriveYards(f.speed);
    return yards <= arrive ? bot
                           : SteeringRules::Add(to, SteeringRules::Scale(SteeringRules::Sub(bot, to), arrive / yards));
}

// Whether the straight way to `to` enters or ends in a creature's keep-out. Without the ground's height there
// (`toZ` null) only the creatures in whose band the bot stands already count
inline bool EntersKeepOut(Facts const& f, Point to, float const* toZ)
{
    Point const bot{f.x, f.y};
    for (std::size_t u = 0; u < f.unitCount; ++u)
    {
        Point centre;
        float radius = 0.0f;
        if (!KeepOut(f, u, true, centre, radius))
            continue;
        Point const a = SteeringRules::Sub(bot, centre);
        Point const b = SteeringRules::Sub(to, centre);
        bool const ends = SteeringRules::Length(b) < radius || Apart(StopShort(f, to), centre) < radius;
        bool const crosses =
            SteeringRules::SegmentMin(a, b) < std::min(radius, SteeringRules::Length(a) - SteeringRules::KEPT_YARDS);
        if (!ends && (!crosses || Wrong(Mutant::WayNotTested)))
            continue;
        std::array<Point, 2> const way{bot, to};
        std::array<float, 2> const height{f.z, toZ ? *toZ : f.z};
        if (SteeringRules::HeightToWay(centre, f.units[u].z, radius, way.data(), height.data(), toZ ? 2 : 1) <=
            f.units[u].bandYards)
            return true;
    }
    return false;
}

// A creature an earlier lead of this fight left: the point and the enemies' places stay out of its reach and its call
inline bool NearEarlierCause(Facts const& f, State const& state, Enemies const& enemies, Point to)
{
    if (Wrong(Mutant::EarlierCauseForgotten))
        return false;
    for (std::size_t i = 0; i < std::min<std::size_t>(state.shifts, SHIFTS_PER_FIGHT); ++i)
    {
        std::size_t const u = Find(f, state.causes[i]);
        if (u == f.unitCount || f.more[u].dead || IsEnemy(f, u))
            continue;
        Point const at = At(f.units[u]);
        float const reach = f.units[u].aggroReach + SteeringRules::AGGRO_MARGIN_YARDS + f.petYards;
        float const call = f.callRadius + CALL_MARGIN_YARDS;
        if (Apart(at, to) <= std::max(f.units[u].aggroReach > 0.0f ? reach : 0.0f, call))
            return true;
        for (std::size_t e = 0; e < enemies.count; ++e)
            if (Apart(at, Projected(f.units[enemies.at[e]], to)) <= call)
                return true;
    }
    return false;
}

// The picture the clear ground is judged on, with the bot's own enemies in it
struct Judged
{
    AwarenessRules::Picture const* picture = nullptr;
    AwarenessRules::UnitMask own{};
};

template <typename Asks>
Judged LookAround(Facts const& f, Asks const& asks)
{
    Judged judged;
    judged.picture = asks.Look();
    for (std::size_t i = 0; judged.picture && i < judged.picture->count; ++i)
    {
        AwarenessRules::Seen const& seen = judged.picture->units[i];
        std::size_t const u = Find(f, seen.guid);
        // World PvP WP67a: a player whose reach the fight stands in already leaves no clear ground near it: its reach
        // keeps no shift from a creature's
        bool const over = seen.type == AwarenessRules::UnitType::Player && seen.reachYards > 0.0f &&
                          AwarenessRules::PlanarDistance(seen.x, seen.y, f.x, f.y) <= seen.reachYards;
        judged.own[i] = over || (u < f.unitCount && IsEnemy(f, u));
    }
    return judged;
}

// The part of a point's tests that asks nothing
inline bool PlacePasses(Facts const& f, State const& state, Enemies const& enemies, Pass pass, Judged const& around,
                        Point to)
{
    Point const stop = StopShort(f, to);
    if (EntersKeepOut(f, to, nullptr) || NearEarlierCause(f, state, enemies, to) ||
        NearEarlierCause(f, state, enemies, stop))
        return false;
    for (std::size_t e = 0; e < enemies.count; ++e)
    {
        Unit const& enemy = f.units[enemies.at[e]];
        Point const home{enemy.homeX, enemy.homeY};
        float const yards = std::max(Apart(Projected(enemy, to), home), Apart(Projected(enemy, stop), home));
        if (yards > LEASH_YARDS - LEASH_MARGIN_YARDS && !Wrong(Mutant::NoLeash))
            return false;
    }
    if (pass == Pass::Back)
        return true;
    if (!around.picture)
        return false;
    AwarenessRules::PointAnswer const judged = AwarenessRules::JudgePoint(*around.picture, to.x, to.y, &around.own);
    return judged.clear && (judged.inView || Wrong(Mutant::ViewNotAsked));
}

// The part that asks, for a point whose place passes
template <typename Asks>
bool AsksPass(Facts const& f, Asks const& asks, Enemies const& enemies, Pass pass, Point to, std::uint32_t& tests)
{
    ++tests;
    AwarenessRules::WalkAnswer const ground = asks.Ground(to);
    if (ground.walk != AwarenessRules::Walk::Yes && !Wrong(Mutant::GroundNotAsked))
        return false;
    if (EntersKeepOut(f, to, &ground.z))
        return false;
    if (pass == Pass::Clear && !Wrong(Mutant::SightNotAsked))
    {
        ++tests;
        if (!asks.SeesGround(to, ground.z))
            return false;
    }
    // The height where the lead may stop short: on the way's line, as the keep-outs measure it
    Point const stop = StopShort(f, to);
    float const yards = Apart(Point{f.x, f.y}, to);
    float const stopZ = yards > 0.0f ? ground.z + (f.z - ground.z) * Apart(stop, to) / yards : ground.z;
    for (std::size_t e = 0; e < enemies.count; ++e)
    {
        Unit const& enemy = f.units[enemies.at[e]];
        for (std::size_t u = 0; u < f.unitCount; ++u)
            if (WouldAssist(f, asks, u, enemy, Projected(enemy, to), ground.z, tests) ||
                WouldAssist(f, asks, u, enemy, Projected(enemy, stop), stopZ, tests))
                return false;
    }
    return true;
}

// A candidate of the clear pass: rings from the inside out, each from the direction away from the cause to both sides
inline Point RingSpot(Search const& search, std::size_t index)
{
    std::size_t ring = 1;
    while (index >= 6 * ring)
        index -= 6 * ring++;
    float const turn = static_cast<float>((index + 1) / 2) * (index % 2 ? 1.0f : -1.0f);
    float const angle = search.angle + turn * SteeringRules::TWO_PI / static_cast<float>(6 * ring);
    float const yards = RING_YARDS * static_cast<float>(ring);
    return {search.from.x + yards * std::cos(angle), search.from.y + yards * std::sin(angle)};
}

// The candidates of the way back: places on the way the bot came within a shift, the nearest first
inline std::size_t TrailSpots(Facts const& f, Search const& search, std::array<Point, TRAIL_SPOTS>& spots)
{
    if (!f.trail || f.trail->mapId != f.mapId)
        return 0;
    std::size_t count = 0;
    auto const add = [&](Point spot)
    {
        float const yards = Apart(spot, search.from);
        if (count == TRAIL_SPOTS || yards > SHIFT_MAX_YARDS)
            return;
        std::size_t at = count++;
        for (; at > 0 && Apart(spots[at - 1], search.from) > yards; --at)
            spots[at] = spots[at - 1];
        spots[at] = spot;
    };
    Point from = search.from;
    for (std::uint8_t step = 0; step < f.trail->count; ++step)
    {
        AwarenessRules::TrailPoint const& kept = AwarenessRules::TrailBack(*f.trail, step);
        if (f.nowMs - kept.ms > AwarenessRules::TRAIL_AGE_MS)
            break;
        Point const to{kept.x, kept.y};
        float const yards = Apart(from, to);
        // Two kept places farther apart than a walk leaves them (a jump, a teleport): nothing between them was walked
        std::size_t const parts = yards > 2.0f * AwarenessRules::TRAIL_STEP_YARDS
                                      ? 1
                                      : static_cast<std::size_t>(std::ceil(yards / TRAIL_SPOT_YARDS));
        for (std::size_t i = 1; i <= parts; ++i)
            add(SteeringRules::Add(from, SteeringRules::Scale(SteeringRules::Sub(to, from),
                                                              static_cast<float>(i) / static_cast<float>(parts))));
        from = to;
    }
    return count;
}

// One step of the search; true when it found a point
template <typename Asks>
bool SearchPoint(Facts const& f, Asks const& asks, State& state, Enemies const& enemies, Point& found, Pass& foundBy,
                 std::uint32_t& tests)
{
    Search& search = state.search;
    std::uint32_t const most = f.castEnded && !Wrong(Mutant::GapCutShort) ? GAP_TESTS_MAX : TESTS_MAX;
    Judged const around = LookAround(f, asks);
    std::array<Point, TRAIL_SPOTS> back;
    std::size_t const backs = TrailSpots(f, search, back);
    std::array<Pass, 2> passes{Pass::Clear, Pass::Back};
    if (Wrong(Mutant::BackPreferred))
        std::swap(passes[0], passes[1]);
    for (Pass const pass : passes)
    {
        std::size_t const count = pass == Pass::Clear ? RING_SPOTS : backs;
        for (std::size_t i = 0; i < count; ++i)
        {
            std::size_t const bit = pass == Pass::Clear ? i : RING_SPOTS + i;
            Point const to = pass == Pass::Clear ? RingSpot(search, i) : back[i];
            if (search.refused[bit] || !PlacePasses(f, state, enemies, pass, around, to))
                continue;
            if (tests >= most)
                return false;
            if (AsksPass(f, asks, enemies, pass, to, tests))
            {
                found = to;
                foundBy = pass;
                return true;
            }
            search.refused.set(bit);
        }
    }
    search.spent = true;
    search.restMs = f.nowMs + SEARCH_REST_MS;
    return false;
}

// Whether a lead's point still passes its tests from where another move of the bot's left it. Its own cause is none of
// the earlier ones
template <typename Asks>
bool StillPasses(Facts const& f, Asks const& asks, State const& state, std::uint32_t& tests)
{
    Lead const& lead = state.lead;
    Enemies enemies;
    for (std::uint8_t e = 0; e < lead.enemyCount; ++e)
        if (std::size_t const u = Find(f, lead.enemies[e]); u < f.unitCount)
            enemies.at[enemies.count++] = static_cast<std::uint8_t>(u);
    State earlier = state;
    if (earlier.shifts)
        --earlier.shifts;
    Judged const around = lead.pass == Pass::Clear ? LookAround(f, asks) : Judged{};
    return PlacePasses(f, earlier, enemies, lead.pass, around, lead.at) &&
           AsksPass(f, asks, enemies, lead.pass, lead.at, tests);
}

// Whether no unit could give this step anything to do: nothing to end, to begin or to hold. The caller spares the look
inline bool Idle(Facts const& f, State const& state)
{
    if (state.lead.runs || !f.inFight)
        return false;
    if (f.flees || !f.canOrder || f.foreignHas)
        return true;
    if (f.casting)
        return true;
    Search const& search = state.search;
    bool const rests = search.spent && !SteeringRules::Ended(search.restMs, f.nowMs) &&
                       Apart(Point{f.x, f.y}, search.from) <= SEARCH_MOVED_YARDS;
    bool const begins = state.shifts < SHIFTS_PER_FIGHT && f.speed > 0.0f && !rests;
    return !begins && (!f.ranged || f.hasFightRow);
}

// What holds a step without a look at the units back (Idle)
inline Held IdleHeld(Facts const& f, State const& state)
{
    return f.flees || !f.canOrder             ? Held::Order
           : f.foreignHas                     ? Held::Foreign
           : f.casting                        ? Held::Casting
           : state.shifts >= SHIFTS_PER_FIGHT ? Held::Spent
           : f.speed <= 0.0f                  ? Held::Order
                                              : Held::Rests;
}

// Begins a lead when everything holds
template <typename Asks>
void Begin(Facts const& f, Asks const& asks, Result& r)
{
    State& state = r.state;
    Search& search = state.search;
    Point const bot{f.x, f.y};
    if (search.open && (Apart(bot, search.from) > SEARCH_MOVED_YARDS ||
                        (search.spent && SteeringRules::Ended(search.restMs, f.nowMs))))
        search = Search{};
    Enemies enemies;
    Held const held = state.shifts >= SHIFTS_PER_FIGHT && !Wrong(Mutant::ShiftsUncounted) ? Held::Spent
                      : f.speed <= 0.0f                                                   ? Held::Order
                      : f.casting && !Wrong(Mutant::BeginsCasting)                        ? Held::Casting
                      : search.spent                                                      ? Held::Rests
                      : !Leadable(f, enemies)                                             ? Held::Chaser
                                                                                          : Held::None;
    if (held != Held::None)
    {
        NoteHeld(state, held, f.nowMs);
        state.due = state.due && (held == Held::Casting || held == Held::Rests);
        return;
    }
    Cause kind = Cause::None;
    std::uint32_t causeTests = 0;
    std::size_t const cause = FindCause(f, asks, state, enemies, kind, causeTests);
    if (cause == f.unitCount)
    {
        r.tests = causeTests;
        search = Search{};
        state.due = false;
        NoteHeld(state, Held::None, f.nowMs);
        if (causeTests > TESTS_MAX)
        {
            search.open = search.spent = true;
            search.from = bot;
            search.restMs = f.nowMs + SEARCH_REST_MS;
        }
        return;
    }
    if (!search.open)
    {
        search = Search{};
        search.open = true;
        search.from = bot;
        search.angle = std::atan2(f.y - f.units[cause].y, f.x - f.units[cause].x);
        r.firstStep = true;
    }
    state.due = true;
    if (!state.dueMs)
        state.dueMs = std::max(f.nowMs, 1u);
    Point at;
    Pass pass = Pass::None;
    bool const found = SearchPoint(f, asks, state, enemies, at, pass, r.tests);
    r.tests += causeTests;
    NoteHeld(state, search.spent ? Held::Rests : Held::Searches, f.nowMs);
    if (!found)
        return;
    search.open = false;
    state.due = false;
    state.dueMs = 0;
    Lead& lead = state.lead;
    lead = Lead{};
    auto const most = std::max_element(state.holdup.ms.begin(), state.holdup.ms.end());
    lead.heldMs = *most;
    lead.heldBy = *most ? static_cast<Held>(most - state.holdup.ms.begin()) : Held::None;
    state.holdup = Holdup{};
    lead.runs = true;
    lead.cause = kind;
    lead.pass = pass;
    lead.causeId = f.units[cause].id;
    lead.from = bot;
    lead.at = at;
    lead.beganMs = f.nowMs;
    lead.endsMs = f.nowMs + static_cast<std::uint32_t>(1000.0f * Apart(bot, at) / f.speed) + BOUND_SLACK_MS;
    for (std::size_t e = 0; e < enemies.count; ++e)
        lead.enemies[lead.enemyCount++] = f.units[enemies.at[e]].id;
    state.causes[state.shifts % SHIFTS_PER_FIGHT] = lead.causeId;
    ++state.shifts;
    r.began = true;
}

// The way back of a pull (awareness-supervised INTERFACE.md §5): a lead whose point its plan gave, for the one enemy
// the bot drew. It counts as one of the fight's. comesMs: how long the bot waits there for the enemy to come up, 0 for
// one that attacks from there
inline void GivePull(State& state, std::uint64_t enemy, Point bot, Point at, float speed, std::uint32_t comesMs,
                     std::uint32_t now)
{
    state.search = Search{};
    Lead& lead = state.lead;
    lead = Lead{};
    lead.runs = true;
    lead.cause = Cause::Pull;
    lead.pass = Pass::Given;
    lead.causeId = enemy;
    lead.from = bot;
    lead.at = at;
    lead.beganMs = now;
    lead.endsMs =
        now + static_cast<std::uint32_t>(1000.0f * Apart(bot, at) / std::max(speed, 1.0f)) + BOUND_SLACK_MS + comesMs;
    lead.comesMs = comesMs;
    lead.enemies[lead.enemyCount++] = enemy;
    state.causes[state.shifts % SHIFTS_PER_FIGHT] = enemy;
    ++state.shifts;
}

// Whether an enemy the lead does not have fights the bot
inline bool OthersFight(Facts const& f, Lead const& lead)
{
    auto const end = lead.enemies.begin() + lead.enemyCount;
    for (std::size_t u = 0; u < f.unitCount; ++u)
        if (IsEnemy(f, u) && std::find(lead.enemies.begin(), end, f.units[u].id) == end)
            return true;
    return false;
}

// Why the running lead ends at this step; its dead enemies drop out of it
template <typename Asks>
End EndOf(Facts const& f, Asks const& asks, Lead& lead)
{
    if (!f.inFight)
        return End::FightOver;
    if (f.flees)
        return End::Flight;
    if (!f.canOrder)
        return End::Stopped;
    std::uint8_t kept = 0;
    for (std::uint8_t e = 0; e < lead.enemyCount; ++e)
    {
        std::size_t const u = Find(f, lead.enemies[e]);
        if (u < f.unitCount ? f.more[u].dead : asks.Died(lead.enemies[e]))
            continue;
        if (u == f.unitCount || !IsEnemy(f, u))
            return End::EnemyLeft;
        lead.enemies[kept++] = lead.enemies[e];
    }
    lead.enemyCount = kept;
    if (!kept && !Wrong(Mutant::LeadsNoEnemy))
        return End::EnemiesDead;
    bool const pull = lead.cause == Cause::Pull;
    std::size_t const cause = Find(f, lead.causeId);
    if (cause == f.unitCount || f.more[cause].dead || f.units[cause].state == SteeringRules::UnitState::RunsHome)
        return End::CauseGone;
    if (pull ? OthersFight(f, lead) && !Wrong(Mutant::PullJoinIgnored) : !IsOutside(f, cause))
        return End::CauseJoined;
    Point const bot{f.x, f.y};
    if (Apart(bot, lead.at) <= ArriveYards(f.speed) + SteeringRules::RANK_TOLERANCE_YARDS)
    {
        if (!lead.there)
            lead.thereMs = f.nowMs;
        lead.there = true;
        // Its fight begins at the point: a bot that goes to meet the creature goes back towards the others
        std::uint32_t const comesMs = Wrong(Mutant::ShooterAwaits) ? std::max(lead.comesMs, 1000u) : lead.comesMs;
        if (!pull || Wrong(Mutant::PullNotAwaited) || Apart(bot, At(f.units[cause])) <= PULL_NEAR_YARDS ||
            f.nowMs - lead.thereMs >= comesMs)
            return End::Arrived;
    }
    Point const way = SteeringRules::Sub(lead.at, lead.from);
    if (lead.yielded && !Wrong(Mutant::ResumesPassed) &&
        SteeringRules::Dot(SteeringRules::Sub(bot, lead.at), way) >= 0.0f)
        return End::Passed;
    if (SteeringRules::Ended(lead.endsMs, f.nowMs) && !Wrong(Mutant::NoBound))
        return End::Bound;
    return End::None;
}

// The ranged hold (iv): between casts, in range and sight, with no row of the fight's and a creature's keep-out near,
// while a part of the reach region is free to step to
template <typename Asks>
bool HoldsRegion(Facts const& f, Asks const& asks)
{
    std::size_t const t = Find(f, f.targetId);
    if (!f.ranged || f.hasFightRow || f.casting || t == f.unitCount || f.reach <= 0.0f ||
        Apart(At(f.units[t]), Point{f.x, f.y}) > f.reach)
        return false;
    bool causeNear = Wrong(Mutant::HoldsAlways);
    for (std::size_t u = 0; !causeNear && u < f.unitCount; ++u)
        causeNear = ReachGap(f, u, Point{f.x, f.y}) < HOLD_NEAR_YARDS;
    if (!causeNear)
        return false;
    std::array<Point, FightPlaceRules::REACH_SAMPLES> samples;
    FightPlaceRules::ReachSamples(At(f.units[t]), f.reach, samples);
    std::array<bool, FightPlaceRules::REACH_SAMPLES> closed{};
    for (std::size_t u = 0; u < f.unitCount; ++u)
    {
        Point centre;
        float radius = 0.0f;
        if (KeepOut(f, u, false, centre, radius))
            for (std::size_t s = 0; s < samples.size(); ++s)
                closed[s] = closed[s] || Apart(samples[s], centre) < radius;
    }
    return std::find(closed.begin(), closed.end(), false) != closed.end() &&
           (asks.SeesTarget() || Wrong(Mutant::HoldsUnseen));
}

inline void Put(Result& r, Entry const& entry, Entry* out, std::size_t outMax)
{
    if (r.count < outMax)
        out[r.count++] = entry;
    else
        ++r.lost;
}

inline Entry UnitRow(Kind kind, std::uint64_t id)
{
    Entry entry;
    entry.kind = kind;
    entry.anchor = Anchor::Unit;
    entry.unitId = id;
    entry.rank = Steering::RankValue(Rank::DefaultKeepOut);
    return entry;
}

inline void Rows(Facts const& f, Result& r, Entry* out, std::size_t outMax)
{
    Lead const& lead = r.state.lead;
    Entry goal;
    goal.kind = Kind::Within;
    goal.rank = Steering::RankValue(Wrong(Mutant::RankBelowReach) ? Rank::FightPlace : Rank::FightShift);
    if (lead.runs)
    {
        goal.x = lead.at.x;
        goal.y = lead.at.y;
        goal.range = ArriveYards(f.speed);
    }
    else
    {
        // From where the target stands: a caster stands or closes in, so nothing rests on its chase
        Unit const& target = f.units[Find(f, f.targetId)];
        goal.x = target.x;
        goal.y = target.y;
        goal.range = f.reach;
    }
    Put(r, goal, out, outMax);
    if (lead.runs && lead.cause != Cause::Pull && !Wrong(Mutant::CauseStaysLifted))
        Put(r, UnitRow(Kind::DefaultRank, lead.causeId), out, outMax);
    for (std::size_t u = 0; u < f.unitCount && !Wrong(Mutant::NoDrops); ++u)
        if (IsEnemy(f, u))
            Put(r, UnitRow(Kind::DefaultDrop, f.units[u].id), out, outMax);
    // The fight source may have lifted another creature than the cause: on the lead's way its keep-out holds too
    for (std::size_t u = 0; u < f.unitCount && lead.runs && !Wrong(Mutant::CauseStaysLifted); ++u)
    {
        Point centre;
        float radius = 0.0f;
        if (f.units[u].id != lead.causeId && KeepOut(f, u, false, centre, radius) &&
            SteeringRules::SegmentMin(SteeringRules::Sub(Point{f.x, f.y}, centre),
                                      SteeringRules::Sub(lead.at, centre)) < radius + RAISE_NEAR_YARDS)
            Put(r, UnitRow(Kind::DefaultRank, f.units[u].id), out, outMax);
    }
}

// One step: the shift's rows into `out` (room for ROWS_MAX), none while it has nothing to say. `kept` is the state the
// last step returned
template <typename Asks>
Result Step(Facts const& f, State const& kept, Asks const& asks, Entry* out, std::size_t outMax)
{
    Result r;
    r.state = kept;
    Lead& lead = r.state.lead;
    if (lead.runs)
    {
        r.ended = EndOf(f, asks, lead);
        r.lead = lead;
        if (r.ended != End::None)
            lead = Lead{};
    }
    if (!f.inFight)
    {
        r.state = State{};
        return r;
    }
    if (f.flees || !f.canOrder)
        return r;
    if (f.foreignHas)
    {
        if (!lead.runs)
            NoteHeld(r.state, Held::Foreign, f.nowMs);
        lead.yielded = lead.waits = lead.runs;
        return r;
    }
    if (lead.waits)
    {
        lead.waits = false;
        if (lead.cause != Cause::Pull && !Wrong(Mutant::ResumesUntested) && !StillPasses(f, asks, r.state, r.tests))
        {
            r.ended = End::Closed;
            r.lead = lead;
            lead = Lead{};
        }
    }
    if (!lead.runs && r.ended == End::None)
    {
        Begin(f, asks, r);
        if (r.began)
            r.lead = lead;
    }
    r.holds = !lead.runs && HoldsRegion(f, asks);
    // A cast the fight source does not hold still for is broken by any row that keeps the layer active
    if ((lead.runs && (!f.casting || f.hasFightRow)) || r.holds)
        Rows(f, r, out, outMax);
    return r;
}
}  // namespace FightShiftRules

#endif
