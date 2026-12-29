/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WORTHRULES_H
#define _PLAYERBOT_WORTHRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "PictureRules.h"

// Strength, worth, fight time and price, and `sides`; part of AwarenessRules.h
namespace AwarenessRules
{
// AW12: the strength of a unit and of a side, and `sides` (INTERFACE.md §3.8). A strength is kept in thousandths as a
// whole number, 1000 being one ordinary creature of the bot's level at full health; each unit's is rounded once and
// the sums are whole numbers, so no answer depends on the order of the units

// The one table of the rule: no other place holds a number of it, so a later fit changes the table and no logic
struct StrengthTable
{
    // Another player's base (AW.18): an enemy player, an ally outside the group, known danger's typical bot. The bot's
    // own is its learned worth (Self::worth, AW53), a group member's its own (MemberWorth, WS.43)
    double otherPlayer = 2.5;
    double levelStep = 1.2;       // times this for every level a unit stands above the bot, divided for every one below
    std::int16_t levelSpan = 20;  // the level difference is read between -levelSpan and +levelSpan
    std::array<double, static_cast<std::size_t>(Rank::Count)> rank{1.0, 2.0, 2.0, 20.0};  // a creature's base
    double pet = 0.0;                                                                     // a pet is part of its owner
    double healthExponent = 0.5;  // the health share enters by its square root
    // Tuning value: how near an ally of a kind standsBy names must stand to count before it fights; planar, to the
    // far side of its disc
    float helpYards = 30.0f;
    std::array<bool, static_cast<std::size_t>(Kind::Count)> standsBy{false, true, false, false, false};  // group only
};
constexpr StrengthTable STRENGTH{};

// AW53 (INTERFACE.md §3.9 parts 1 and 2): the bot's worth W is the strength whose fight costs it all its health from
// full, a fight of strength F costing (F / W)^2 of it. Learned from its own fights as two decayed sums (Worth), within
// [WORTH_FLOOR, WORTH_TOP]; at login (WORTH_START, above Self) as if one fight had cost WORTH_PRIOR of its health.
// Tuning values: the prior's weight and the decay (about ten fights of memory). The floor keeps one ordinary creature
// of its level takeable with the reserve (1 / sqrt(1 - RESERVE) = 1.22, rounded up); the top is AW.43's
constexpr double WORTH_PRIOR = 0.5;
constexpr double WORTH_DECAY = 0.9;
constexpr double WORTH_FLOOR = 1.25;
constexpr double WORTH_TOP = 4.0;
// The health a take keeps back (AW.34, AW.39): `target` weighs the unit that would attack at its health less this
// share, so it takes a fight it expects to end with a third of its health. Inside the careful stretch after a death
// the larger CARE_RESERVE (AW.36, tuning)
constexpr double RESERVE = 1.0 / 3.0;
constexpr double CARE_RESERVE = 0.5;

// A unit's strength by its health as a share of 1: its base, times levelStep for every level it stands above the bot
// (divided for every one below), times the share (held within 0 and 1) to healthExponent; rounded once
inline double StrengthFull(double base, int levelDiff)
{
    int const span = STRENGTH.levelSpan;
    return 1000.0 * base * std::pow(STRENGTH.levelStep, std::clamp(levelDiff, -span, span));
}

// The same before the rounding; the price (AT4a) reads it, so one unit prices exactly as its strength
inline double StrengthValue(double full, double share)
{
    return full * std::pow(std::clamp(share, 0.0, 1.0), STRENGTH.healthExponent);
}

inline std::uint32_t StrengthByShare(double base, int levelDiff, double share)
{
    return static_cast<std::uint32_t>(std::lround(StrengthValue(StrengthFull(base, levelDiff), share)));
}

// A unit's strength: the same by its health in percent
inline std::uint32_t Strength(double base, int levelDiff, float healthPct)
{
    return StrengthByShare(base, levelDiff, std::clamp(static_cast<double>(healthPct), 0.0, 100.0) / 100.0);
}

// What a take weighs of the unit that would attack: its base at its health less `reserve` (a share of full health)
inline std::uint32_t StrengthKept(double base, int levelDiff, float healthPct, double reserve)
{
    return StrengthByShare(base, levelDiff, std::clamp(static_cast<double>(healthPct), 0.0, 100.0) / 100.0 - reserve);
}

// Groups-guilds WS16c (WS.43): the one weighing of a group member, read by every side awareness judges (BaseOf) and
// by the party's fight strength (EliteQuest::FightStrength). A member's base is its learned worth in hundredths, at
// its health and level as any unit's; 0, a worth not known (a real player, a bot before its store), is the login
// prior WORTH_START. Another player outside the group stays STRENGTH.otherPlayer
inline double MemberWorth(std::uint32_t worthHundredths)
{
    return worthHundredths ? static_cast<double>(worthHundredths) / 100.0 : WORTH_START;
}

// One unit's strength by its health as a share of 1, whole and less RESERVE, `levelDiff` levels above the reader
struct Weighed
{
    std::uint32_t whole{0};
    std::uint32_t kept{0};
};

inline Weighed Weigh(double base, int levelDiff, double share)
{
    return {StrengthByShare(base, levelDiff, share), StrengthByShare(base, levelDiff, share - RESERVE)};
}

// A member weighed: its worth (MemberWorth) whole and less RESERVE
inline Weighed WeighMember(std::uint32_t worthHundredths, int levelDiff, double share)
{
    return Weigh(MemberWorth(worthHundredths), levelDiff, share);
}

// AX23 (AX.8): by how much a creature's health modifier is raised above the usual for its kind, at least 1. The
// spread within the usual (2, 4 for an elite or rare elite) is what the rank numbers and the learned worth were fitted
// on; a boss's rank number holds its health already
inline float HealthRaise(Rank rank, bool elite, float healthModifier)
{
    if (rank == Rank::Boss)
        return 1.0f;
    return std::max(1.0f, healthModifier / (elite ? 4.0f : 2.0f));
}

// A unit's base: a creature by its rank and the root of its healthRaise (AX23), a pet's, a group member's worth
// (MemberWorth), another player's
inline double BaseOf(Seen const& unit)
{
    if (unit.type == UnitType::Pet)
        return STRENGTH.pet;
    if (unit.type == UnitType::Creature)
        return STRENGTH.rank[std::min(static_cast<std::size_t>(unit.rank), STRENGTH.rank.size() - 1)] *
               std::sqrt(static_cast<double>(unit.healthRaise));
    return unit.kind == Kind::Group ? MemberWorth(unit.worthHundredths) : STRENGTH.otherPlayer;
}

// The same rule for every unit, whichever side it is on: a creature by its rank, a player, a pet; a dead unit is 0
inline std::uint32_t StrengthOf(Seen const& unit)
{
    return unit.busy == Busy::Dead ? 0 : Strength(BaseOf(unit), unit.levelDiff, unit.healthPct);
}

// The bot is a unit like the others: its learned worth as its base, level difference 0, its side's health (AS.59)
inline std::uint32_t StrengthOf(Self const& self) { return Strength(self.worth, 0, SidePct(self)); }

// The strength of a slot or THE_BOT; 0 for a ref that names no unit
inline std::uint32_t StrengthAt(Picture const& picture, std::int16_t ref)
{
    if (ref == THE_BOT)
        return StrengthOf(picture.self);
    return ref >= 0 && ref < picture.count ? StrengthOf(picture.units[ref]) : 0;
}

// The same less `reserve` (StrengthKept): the bot at its worth, a slot at its own base; 0 for a dead unit or no unit
inline std::uint32_t StrengthKeptAt(Picture const& picture, std::int16_t ref, double reserve)
{
    if (ref == THE_BOT)
        return StrengthKept(picture.self.worth, 0, SidePct(picture.self), reserve);
    if (ref < 0 || ref >= picture.count || picture.units[ref].busy == Busy::Dead)
        return 0;
    Seen const& unit = picture.units[ref];
    return StrengthKept(BaseOf(unit), unit.levelDiff, unit.healthPct, reserve);
}

// AV4a: the same at full health
inline double StrengthWholeAt(Picture const& picture, std::int16_t ref)
{
    if (ref == THE_BOT)
        return StrengthFull(picture.self.worth, 0);
    if (ref < 0 || ref >= picture.count || picture.units[ref].busy == Busy::Dead)
        return 0.0;
    return StrengthFull(BaseOf(picture.units[ref]), picture.units[ref].levelDiff);
}

// The worth's two decayed sums (kept by Awareness::Store from the login on, AW.40): the strength beaten, squared, and
// the health it cost, as shares. At login they hold the prior alone, so the worth is WORTH_START
struct Worth
{
    double beaten = WORTH_START * WORTH_START * WORTH_PRIOR;
    double spent = WORTH_PRIOR;
};

// W: the root of the two sums' ratio, held within [WORTH_FLOOR, WORTH_TOP]
inline double WorthOf(Worth const& worth)
{
    double const ratio = worth.spent > 0.0 ? worth.beaten / worth.spent : WORTH_TOP * WORTH_TOP;
    return std::clamp(std::sqrt(ratio), WORTH_FLOOR, WORTH_TOP);
}

// AU51a (§3.9): a unit beside the bot in its fight, as the caller reads it (AU51b: FightInputOf): a group member at
// its learned worth (MemberWorth), another player at STRENGTH.otherPlayer, each at its health; a dead one at 0
constexpr std::size_t FIGHT_MEMBERS_MAX = 8;

struct FightMember
{
    std::uint32_t worthHundredths = 0;  // a group member's learned worth; 0 not known (a real player): the prior
    float healthPct = 0.0f;             // its health; 0 dead
    bool inGroup = false;               // of the bot's group; else another player, at STRENGTH.otherPlayer
    bool fights = false;                // it fights the bot's enemies (the judgement: now; the lesson: it fought)
    bool standsBy = false;              // StandsBy the bot (STRENGTH.standsBy names group members only)
};

// Its strength squared at its health, e = W^2 h: the square of StrengthOf's W h^0.5, written as W W h so that a
// unit's term is exact (the square of a root is not)
inline double MemberTerm(FightMember const& member)
{
    double const base = member.inGroup ? MemberWorth(member.worthHundredths) : STRENGTH.otherPlayer;
    return base * base * (std::clamp(static_cast<double>(member.healthPct), 0.0, 100.0) / 100.0);
}

// A fight as it closed, what the worth reads of it (Awareness::OnFightClose fills it). AS.59: the healths are the
// side's (SidePct): the bot and the pet out and alive at the open, at its maximum health then; a pet that died or went
// in the fight counts with 0 health, so a pet lost in a fight the bot lives through makes it a dear won fight
struct FightLesson
{
    bool closed = false;      // it ended alive or died: not split by running or a logout
    bool died = false;        // it ended in the bot's death
    bool fled = false;        // AU3c: lost at its last flight's take (LostAtTake), a loss taught there
    float startPct = 100.0f;  // the side's health as the fight began
    float lowestPct = -1.0f;  // its lowest health in the fight; below 0 when not known
    float takePct = -1.0f;    // AU3c: the side's health at that take; below 0 when not known
    // An ally beside the bot whose strength is not known (AU51a, AU51b: a striker the picture does not weigh at any
    // judgement of the fight; a group member or another player is a member)
    bool beside = false;
    std::uint8_t enemies = 0;    // the fight's enemies
    bool creaturesOnly = true;   // every enemy a creature (no player, no pet)
    std::uint32_t strength = 0;  // F: the enemies' price (Price) as each entered (thousandths)
    std::uint32_t still = 0;     // AU3c: T, the price of what still stood at the take (the leave's `theirs`)
    bool instanced = false;      // AU51a (AU.11): fought in a dungeon, raid, battleground or arena
    bool inWater = false;        // WM12b: the bot was in water as it ended; read by the row alone
    // AU51a: the units beside the bot, the first memberCount, at their worth and health as they entered (the credit
    // counts those that fought)
    std::array<FightMember, FIGHT_MEMBERS_MAX> members{};
    std::uint8_t memberCount = 0;
    double gear = 1.0;   // AU23b, AX15: ConditionFactor as the fight began
    float raise = 1.0f;  // AX23: the healthRaise of the enemy that entered last; read for a fight against one
};

// What the worth learns from (§3.9 part 1, AU.8): a fight closed alive or died, with no ally of unknown strength
// beside the bot (AU51a: members beside it share the credit, LessonShare), outside an instance (AU.11) and with only
// creatures among its enemies. A won fight (alive, not `fled`) also begun at LEARN_FROM_PCT or more, with its lowest
// health known; a lost one (a death or a flight) from any start, when it cost LOSS_COST_MIN of the side's health or
// more (PLAN's C_MIN, tuning: a leave that cost almost nothing teaches nothing)
constexpr float LEARN_FROM_PCT = 90.0f;
constexpr double LOSS_COST_MIN = 0.05;

constexpr bool Lost(FightLesson const& fight) { return fight.died || fight.fled; }

// The health a lost fight cost, as a share of the side's: from the start to the flight's take (a flight that ended in
// a death too: the take is where the fight was lost), the whole start at a death; below 0 when the take's is not known
constexpr double LossCost(FightLesson const& fight)
{
    double const start = std::clamp(static_cast<double>(fight.startPct), 0.0, 100.0) / 100.0;
    if (!fight.fled)
        return start;
    return fight.takePct < 0.0f
               ? -1.0
               : std::max(0.0, start - std::clamp(static_cast<double>(fight.takePct), 0.0, 100.0) / 100.0);
}

constexpr bool LearnsFrom(FightLesson const& fight)
{
    if (!fight.closed || fight.beside || fight.instanced || fight.enemies == 0 || !fight.creaturesOnly)
        return false;
    if (Lost(fight))
        return LossCost(fight) >= LOSS_COST_MIN;
    return fight.startPct >= LEARN_FROM_PCT && fight.lowestPct >= 0.0f;
}

// AU51a (§3.9): the bot's share of a fight's credit, sigma = e_bot / the sum of e over the bot and the units that
// fought beside it (MemberTerm): the bot at the worth it fought with (AU23b: its gear's factor in) and the side's
// start, each unit at its worth and health as it entered. A won fight spent as the side's strength predicts costs unit
// j h_j F^2 / A, so a credit of F^2 sigma leaves each member's worth where it was (AU3c's I2, per member). A unit that
// only stood by takes no share; another player's goes to nobody: no credit is created. 1 with nobody, by branch: the
// lone lesson is as before
inline double LessonShare(Worth const& worth, FightLesson const& fight)
{
    double others = 0.0;
    std::size_t const count = std::min<std::size_t>(fight.memberCount, FIGHT_MEMBERS_MAX);
    for (std::size_t i = 0; i < count; ++i)
        if (fight.members[i].fights)
            others += MemberTerm(fight.members[i]);
    if (others <= 0.0)
        return 1.0;
    double const w = WorthOf(worth) * fight.gear;
    double const own = w * w * (std::clamp(static_cast<double>(fight.startPct), 0.0, 100.0) / 100.0);
    return own / (own + others);
}

// AT61 (§3.13 rule 2, AU.8): the bot's own time for a fight against one creature, what a way past is weighed against:
// the plain mean of its closed fights against one (won, died or fled: a fled fight closes after the flight, so its
// seconds hold the flight), FIGHT_SECONDS_FIRST before the first; from the login on (Awareness::Store, no table)
constexpr float FIGHT_SECONDS_FIRST = 10.0f;  // the worlds' median fight is 9.5 s

struct FightTime
{
    double seconds = 0.0;
    std::uint32_t fights = 0;
};

constexpr bool TimesFight(FightLesson const& fight)
{
    return fight.closed && fight.enemies == 1 && fight.creaturesOnly;
}

inline FightTime Timed(FightTime time, FightLesson const& fight, std::uint32_t ms)
{
    if (TimesFight(fight))
    {
        // AX23: an enemy of raised health takes that much longer; the mean is that of a usual one
        time.seconds += static_cast<double>(ms) / 1000.0 / std::max(1.0f, fight.raise);
        ++time.fights;
    }
    return time;
}

inline float FightSecondsOf(FightTime const& time)
{
    return time.fights ? static_cast<float>(time.seconds / time.fights) : FIGHT_SECONDS_FIRST;
}

// AV4a: what a fight costs a walk (awareness-supervised INTERFACE.md §2, AV.25), in seconds: the fight, then the rest
// that gives back `healthLost` (TargetAnswer), a share of the bot's health, at `pace`, that share a second. A bot that
// gives back next to nothing rests at MEAL_PACE_LEAST, so a fight it takes always has a price
constexpr float MEAL_PACE_LEAST = 1.0f / 600.0f;

inline float FightPriceOf(float fightSeconds, float healthLost, float pace)
{
    return fightSeconds + healthLost / std::max(pace, MEAL_PACE_LEAST);
}

// The sums after a fight: unchanged for a fight it does not learn from; else both decay and the health it cost is
// added. A won fight adds F^2 sigma to the strength beaten (sigma the bot's share, LessonShare: 1 alone). A lost one
// (PLAN §3.3) adds min((F^2 - T^2) sigma, W^2 cost) with W as it stood, T what still stood at the take (0 at a death):
// an upper bound on the worth, so a loss never raises it and one that went exactly as W predicted leaves it unchanged.
// AU23b (AU.25): F and T are divided by the gear's factor, so a fight in broken gear teaches the whole-geared worth
inline Worth Learned(Worth const& worth, FightLesson const& fight)
{
    if (!LearnsFrom(fight))
        return worth;
    double const w = WorthOf(worth);
    double const f = static_cast<double>(fight.strength) / 1000.0 / fight.gear;
    double const share = LessonShare(worth, fight);
    double cost = 0.0;
    double beaten = f * f * share;
    if (Lost(fight))
    {
        double const t = fight.fled ? static_cast<double>(fight.still) / 1000.0 / fight.gear : 0.0;
        cost = LossCost(fight);
        beaten = std::min(std::max(0.0, (f * f - t * t) * share), w * w * cost);
    }
    else
    {
        double const start = std::clamp(static_cast<double>(fight.startPct), 0.0, 100.0) / 100.0;
        double const lowest = std::clamp(static_cast<double>(fight.lowestPct), 0.0, 100.0) / 100.0;
        cost = std::max(0.0, start - lowest);
    }
    Worth next;
    next.beaten = WORTH_DECAY * worth.beaten + beaten;
    next.spent = WORTH_DECAY * worth.spent + cost;
    return next;
}

// AS.59: the `FightLesson` row of every closed fight. Its word: `learned` (a won fight), `lost` (AU3c: a death or a
// flight it learned from), else the first gate that kept the worth from learning: `fled` (a flight that taught
// nothing), `many` (more enemies than the store keeps), `split`, `logout`, `hurt` (a won fight begun below
// LEARN_FROM_PCT, a death below LOSS_COST_MIN), `instance` (AU51a, AU.11), `beside` (an ally of unknown strength),
// `player` (not creatures only), `unknown` (no enemy or no lowest health). A grouped fight that learned is `learned`
inline char const* LessonWord(FightLesson const& fight, bool many, bool split, bool logout)
{
    if (!many && Lost(fight) && LearnsFrom(fight))
        return "lost";
    if (fight.fled)
        return "fled";
    if (many)
        return "many";
    if (split)
        return "split";
    if (logout)
        return "logout";
    if (fight.died ? LossCost(fight) < LOSS_COST_MIN : fight.startPct < LEARN_FROM_PCT)
        return "hurt";
    if (fight.instanced)
        return "instance";
    if (fight.beside)
        return "beside";
    if (!fight.creaturesOnly)
        return "player";
    return LearnsFrom(fight) ? "learned" : "unknown";
}

// Its id: the side's start % | the side's lowest % << 7 | the pet's share % << 14 | died << 21 (7 bits each, then 1)
inline std::uint32_t LessonId(FightLesson const& fight, float petShare)
{
    auto pct = [](float value) { return static_cast<std::uint32_t>(std::lround(std::clamp(value, 0.0f, 100.0f))); };
    return pct(fight.startPct) | pct(std::max(0.0f, fight.lowestPct)) << 7 | pct(petShare * 100.0f) << 14 |
           std::uint32_t{fight.died} << 21 | std::uint32_t{fight.inWater} << 22;
}

// Its amount: F in thousandths (24 bits) | the worth after it in hundredths << 24 (9 bits) | the bot's own start %
// << 33 | its own lowest % << 40 (7 bits each): the own healths are the old rule's cost, for a replay
inline std::uint64_t LessonAmount(FightLesson const& fight, double worthAfter, float ownStartPct, float ownLowestPct)
{
    auto pct = [](float value) { return static_cast<std::uint64_t>(std::lround(std::clamp(value, 0.0f, 100.0f))); };
    std::uint64_t const worth = static_cast<std::uint64_t>(std::lround(std::clamp(worthAfter * 100.0, 0.0, 511.0)));
    return std::min<std::uint64_t>(fight.strength, 0xFFFFFF) | worth << 24 | pct(ownStartPct) << 33 |
           pct(ownLowestPct) << 40;
}

// A side's strength: the sum of its units'
inline std::uint32_t StrengthOf(Picture const& picture, UnitList const& list)
{
    std::uint32_t sum = 0;
    for (std::uint8_t i = 0; i < list.size; ++i)
        sum += StrengthAt(picture, list.refs[i]);
    return sum;
}

// AT4a (§3.3, AT.6): whether an enemy can act. One that flees (the engine's fleeing state, or its generators for
// fear, timed flight and running for help) or that a control effect holds costs nothing while that lasts
enum class Acting : std::uint8_t
{
    Acts,
    Flees,
    Held
};

constexpr char const* Word(Acting acting)
{
    switch (acting)
    {
        case Acting::Acts:
            return "acts";
        case Acting::Flees:
            return "flees";
        case Acting::Held:
            return "held";
        default:
            return "?";
    }
}

// AT5a: the engine's signs that an enemy cannot act (Awareness::StatesOf), one bit each: the fleeing unit state and
// the generators of fear, timed flight and running for help; a stun or confusion (state or aura), a fear aura, and a
// melee creature rooted out of the bot's reach; AX7c: Hex, a transform that pacifies and silences
enum class EnemyState : std::uint8_t
{
    Fleeing,
    FearMotion,
    TimedFlight,
    SeeksHelp,
    Stunned,
    Confused,
    Feared,
    RootedAway,
    Hexed,
    Count
};

constexpr std::uint16_t StateBit(EnemyState state)
{
    return static_cast<std::uint16_t>(1u << static_cast<unsigned>(state));
}

constexpr char const* Word(EnemyState state)
{
    switch (state)
    {
        case EnemyState::Fleeing:
            return "fleeing";
        case EnemyState::FearMotion:
            return "fear-motion";
        case EnemyState::TimedFlight:
            return "timed-flight";
        case EnemyState::SeeksHelp:
            return "seeks-help";
        case EnemyState::Stunned:
            return "stunned";
        case EnemyState::Confused:
            return "confused";
        case EnemyState::Feared:
            return "feared";
        case EnemyState::RootedAway:
            return "rooted-away";
        case EnemyState::Hexed:
            return "hexed";
        default:
            return "?";
    }
}

// A control effect holds the enemy before it counts as fleeing (a feared one runs by the fear's generator too)
constexpr Acting ActingOf(std::uint16_t states)
{
    std::uint16_t const held = StateBit(EnemyState::Stunned) | StateBit(EnemyState::Confused) |
                               StateBit(EnemyState::Feared) | StateBit(EnemyState::RootedAway) |
                               StateBit(EnemyState::Hexed);
    if (states & held)
        return Acting::Held;
    return states ? Acting::Flees : Acting::Acts;
}

// A unit as the fight's price reads it: its strength at full health and at its health (unrounded), whether it acts
struct PricedUnit
{
    double full = 0.0;
    double strength = 0.0;
    bool acts = true;
};

inline PricedUnit PricedOf(double base, int levelDiff, float healthPct, bool acts = true)
{
    double const full = StrengthFull(base, levelDiff);
    return {full, StrengthValue(full, std::clamp(static_cast<double>(healthPct), 0.0, 100.0) / 100.0), acts};
}

inline PricedUnit PricedOf(Seen const& unit)
{
    return unit.busy == Busy::Dead ? PricedUnit{} : PricedOf(BaseOf(unit), unit.levelDiff, unit.healthPct);
}

// The fight's price squared (thousandths squared), W^2 times the health it costs. Each acting enemy costs its strength
// for as long as it lives, killed one after another in the order by health share, lowest first: of all orders the one
// that costs least, so neither the input's order nor a rise of one enemy's health can lower it. The bot itself kills
// by CreatureTargetRules, whose last place is the most damage for the health left: the same order for enemies of equal
// maximum health and damage. An enemy that cannot act comes after them, for its own kill alone; when it acts again the
// fight is judged again
inline double PriceSquared(PricedUnit const* units, std::size_t count)
{
    std::array<PricedUnit, PICTURE_SIZE> sorted{};
    count = std::min(count, sorted.size());
    std::copy(units, units + count, sorted.begin());
    // Its kill's length is full x share, and share orders as strength / full; the full order makes ties exact
    auto const ratio = [](PricedUnit const& unit) { return unit.full > 0.0 ? unit.strength / unit.full : 0.0; };
    std::sort(sorted.begin(), sorted.begin() + count,
              [&ratio](PricedUnit const& a, PricedUnit const& b)
              {
                  if (a.acts != b.acts)
                      return a.acts;
                  if (ratio(a) != ratio(b))
                      return ratio(a) < ratio(b);
                  return a.full != b.full ? a.full < b.full : a.strength < b.strength;
              });
    double squared = 0.0;
    double killed = 0.0;  // the acting enemies' kills so far, each full x share (thousandths)
    for (std::size_t i = 0; i < count; ++i)
    {
        PricedUnit const& unit = sorted[i];
        if (unit.full <= 0.0 || unit.strength <= 0.0)
            continue;
        if (!unit.acts)
        {
            squared += unit.strength * unit.strength;
            continue;
        }
        killed += unit.strength * unit.strength / unit.full;
        squared += unit.full * killed;
    }
    return squared;
}

// The price as a strength (thousandths), comparable with `ours` (Takes) and written in rows as `theirs`; W cancels,
// so it needs no worth of the side it prices. One enemy prices exactly as its Strength, so a single fight's lesson
// and verdict stand as before
inline std::uint32_t Price(PricedUnit const* units, std::size_t count)
{
    std::size_t priced = 0;
    std::size_t last = 0;
    for (std::size_t i = 0; i < count; ++i)
    {
        if (units[i].full > 0.0 && units[i].strength > 0.0)
        {
            ++priced;
            last = i;
        }
    }
    if (priced == 1)
        return static_cast<std::uint32_t>(std::lround(units[last].strength));
    return static_cast<std::uint32_t>(std::lround(std::sqrt(PriceSquared(units, count))));
}

// A side's price on the picture (`target`): the picture knows no unit's state, so every unit acts but the one the
// bot would hold first (AX7c, `heldSlot`; NOT_IN_PICTURE: none)
inline std::uint32_t PriceOf(Picture const& picture, UnitList const& list, std::int16_t heldSlot = NOT_IN_PICTURE)
{
    std::array<PricedUnit, PICTURE_SIZE> units{};
    std::size_t count = 0;
    for (std::uint8_t i = 0; i < list.size && count < units.size(); ++i)
    {
        std::int16_t const ref = list.refs[i];
        if (ref == THE_BOT)
            units[count++] = PricedOf(picture.self.worth, 0, SidePct(picture.self));
        else if (ref >= 0 && ref < picture.count)
        {
            units[count] = PricedOf(picture.units[ref]);
            units[count++].acts = ref != heldSlot;
        }
    }
    return Price(units.data(), count);
}

// It stands by this place (§3.8 `target` step 3 and the point's support): a living ally of a kind standsBy names
// within helpYards, planar and to the far side of its disc, so an ally known less exactly never counts sooner
inline bool StandsBy(Seen const& unit, float x, float y)
{
    std::size_t const kind = static_cast<std::size_t>(unit.kind);
    return unit.side == Side::Ally && kind < STRENGTH.standsBy.size() && STRENGTH.standsBy[kind] &&
           unit.busy != Busy::Dead && PlanarDistance(unit.x, unit.y, x, y) + unit.estimateRadius <= STRENGTH.helpYards;
}

// The fight as it stands around a unit; strengths in thousandths
struct SidesAnswer
{
    bool holds = true;
    std::uint32_t ours = 0;    // the unit's strength and that of every unit beside it
    std::uint32_t theirs = 0;  // that of every unit against it
    UnitList helpers;          // the units beside it
    UnitList enemies;          // the units against it
};

// `sides` (§3.8): around a slot or THE_BOT, from the links alone (SidesAround). Whoever fights one of the unit's
// opponents is beside it, whatever its colour and distance, and nobody else is; a unit that only stands near is not
// in the fight. A unit in no fight holds with theirs 0. Reads nothing learned
inline SidesAnswer JudgeSides(Picture const& picture, std::int16_t unit)
{
    Sides const sides = SidesAround(picture, unit);
    SidesAnswer answer;
    answer.helpers = sides.beside;
    answer.enemies = sides.against;
    answer.ours = StrengthAt(picture, unit) + StrengthOf(picture, sides.beside);
    answer.theirs = StrengthOf(picture, sides.against);
    answer.holds = answer.ours >= answer.theirs;
    return answer;
}

constexpr char const* Word(SidesAnswer const& answer) { return answer.holds ? "holds" : "outweighed"; }
}  // namespace AwarenessRules

#endif
