/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ENEMYHARMSTEPRULES_H
#define _PLAYERBOT_ENEMYHARMSTEPRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "EnemyHarmRules.h"
#include "FightAreaRules.h"
#include "FightPlaceRules.h"

// Which of the harms around enemies (EnemyHarmRules.h) a bot steps out of, by its role (AZ9, AZ.7). A harm it steps
// out of becomes one of the fight step's areas, beside those on the ground; FightPlaceRules does the rest. Game-free.
// Proven by tests/enemy-harm-step-selftest.cpp under its mutants.
// - A ranged bot or a healer keeps out of every harm. Where the harms leave it no place in reach, CF.107 decides, and
//   a death that is not near counts as no damage there
// - A melee bot leaves a pulse only where a place in its reach stays free of all it leaves and of the ground areas. If
//   it does not get back to its target in PULSE_WAIT_MS, it stays in the pulses until it has another target
// - A tank stays in a pulse
// - Every role leaves the circle of a creature about to die: its life, by the side's forecast, ends DEATH_SLACK_SECONDS
//   after the bot could be out. A tank does so only when the deaths around it would kill it. Somebody else must damage
//   the creature, for nobody finishes it otherwise. If its health falls no more in DEATH_WAIT_MS, the bot goes back
// - An enemy that runs after the bot as fast as it keeps the bot in its circle: only its near death is stepped out of
namespace EnemyHarmRules
{
#ifdef ENEMY_HARM_STEP_RULES_MUTANTS
enum class StepMutant : std::uint8_t
{
    None,
    TankLeaves,       // a tank steps out as a melee bot does
    MeleeAlwaysOut,   // a melee bot leaves a pulse wherever it has a place to fight
    NearestFirst,     // of two pulses that do not both leave a place, the nearer is left
    SameMargin,       // a pulse is left and kept out of at the same free place: no slack for a target that moves
    PulseNeverLost,   // a melee bot kept from its target stays out for good
    DeathNeverLost,   // so does one that waits for a death nobody brings nearer
    DeathForgotten,   // the forecast is asked anew at every step, also outside
    AloneToo,         // a bot steps out of a death that only it can bring
    FollowerToo,      // a bot runs from an enemy that keeps up
    OneDeathCounts,   // a tank weighs each death alone
    SmallIsHarmless,  // a stated damage of about 1 counts as the pulse's own
    DeathByCircle     // a ranged bot stays in the circle until the death is near
};
inline StepMutant stepMutant = StepMutant::None;
inline bool Wrong(StepMutant which) { return stepMutant == which; }
#endif

constexpr float DEATH_SLACK_SECONDS = 2.0f;    // the forecast's error and the steps until the bot walks
constexpr float DEATH_RELEASE_SECONDS = 8.0f;  // a forecast this much longer again: the creature was healed
constexpr float FALLEN_SHARE = 0.9f;           // of its health is left: somebody still damages it ...
constexpr std::uint32_t DEATH_WAIT_MS = 4000;  // ... and if that takes longer than this, nobody finishes it
constexpr std::uint32_t PULSE_WAIT_MS = 5000;  // half the way round a circle of 10 yd takes 4.5 s
constexpr float REACH_GAIN_YARDS = 0.5f;       // this much nearer to its target, a melee bot gets back to it
constexpr float NEW_PLACE_YARDS = 1.0f;        // a free place is this far out before a pulse is left for it
constexpr float PLACEHOLDER_DAMAGE = 5.0f;     // a script sets the damage of a pulse that states so little

// What the bot does about one harm, kept while the harm is near
struct Kept
{
    std::uint64_t enemyId = 0;
    Kind kind = Kind::Pulse;
    bool out = false;     // the bot keeps out of it
    bool lost = false;    // a death: the bot waited for it in vain
    float health = 0.0f;  // the enemy's, when it last fell by a tenth while the bot waits, and when that was
    std::uint32_t healthMs = 0;
};

struct StepMemory
{
    std::uint64_t targetId = 0;
    bool pulseLost = false;  // leaving the pulses kept the bot from this target
    bool waits = false;      // a pulse keeps it from the target now; the nearest it came, and when
    float beyond = 0.0f;
    std::uint32_t beyondMs = 0;
    std::array<Kept, HARMS_MAX> kept{};
    std::size_t count = 0;
};

struct Stepper
{
    std::uint32_t nowMs = 0;
    SteeringRules::Point at;
    float speed = 0.0f;
    float health = 0.0f;
    FightPlaceRules::Role role = FightPlaceRules::Role::Melee;
    std::uint64_t targetId = 0;
    bool targetSeen = false;  // the two below hold
    SteeringRules::Point target;
    float reach = 0.0f;
};

struct Weighed
{
    std::array<FightAreaRules::Hit, HARMS_MAX> out{};  // the harms the bot keeps out of
    std::size_t count = 0;
    FightPlaceRules::AreaSource stays =
        FightPlaceRules::AreaSource::Ground;  // it stands in one it stays in; Ground: none
};

inline float KeepOut(float radius) { return radius + FightPlaceRules::DANGER_MARGIN_YARDS; }

inline float Apart(SteeringRules::Point a, SteeringRules::Point b) { return std::hypot(a.x - b.x, a.y - b.y); }

// One harm per enemy and kind: two pulses of one enemy are its wider circle and both damages
inline std::size_t OnePerEnemy(Harms const& harms, std::array<Harm, HARMS_MAX>& each)
{
    std::size_t n = 0;
    for (std::size_t i = 0; i < harms.count; ++i)
    {
        Harm harm = harms.each[i];
        if (harm.kind == Kind::Pulse)
        {
            bool placeholder = harm.damage <= PLACEHOLDER_DAMAGE;
#ifdef ENEMY_HARM_STEP_RULES_MUTANTS
            placeholder = placeholder && !Wrong(StepMutant::SmallIsHarmless);
#endif
            if (placeholder)
                harm.damagePerSecond = FightAreaRules::UNKNOWN_DPS;
        }
        std::size_t same = 0;
        while (same < n && (each[same].enemyId != harm.enemyId || each[same].kind != harm.kind))
            ++same;
        if (same == n)
        {
            each[n++] = harm;
            continue;
        }
        each[same].radius = std::max(each[same].radius, harm.radius);
        each[same].damagePerSecond =
            std::min(each[same].damagePerSecond + harm.damagePerSecond, FightAreaRules::UNKNOWN_DPS);
    }
    return n;
}

inline Kept KeptOf(StepMemory const& memory, Harm const& harm)
{
    for (std::size_t i = 0; i < memory.count; ++i)
        if (memory.kept[i].enemyId == harm.enemyId && memory.kept[i].kind == harm.kind)
            return memory.kept[i];
    Kept fresh;
    fresh.enemyId = harm.enemyId;
    fresh.kind = harm.kind;
    return fresh;
}

// The enemy dies before the bot has surely left its circle
inline bool DiesSoon(Stepper const& bot, Harm const& harm, float more = 0.0f)
{
    float const walk = std::max(KeepOut(harm.radius) - Apart(bot.at, {harm.x, harm.y}), 0.0f);
    return harm.lifeSeconds <= walk / std::max(bot.speed, 1.0f) + DEATH_SLACK_SECONDS + more;
}

// Whether the bot steps out of a death now; `kills`: the deaths around it would kill it
inline void WeighDeath(Stepper const& bot, Harm const& harm, bool kills, Kept& kept)
{
    bool held = kept.out;
#ifdef ENEMY_HARM_STEP_RULES_MUTANTS
    held = held && !Wrong(StepMutant::DeathForgotten);
#endif
    if ((held || kept.lost) && !DiesSoon(bot, harm, DEATH_RELEASE_SECONDS))
    {
        kept.out = kept.lost = false;
        return;
    }
    if (!held)
    {
        bool const tank = bot.role == FightPlaceRules::Role::Tank;
        bool stays = tank && !kills;
        bool fought = harm.fought;
#ifdef ENEMY_HARM_STEP_RULES_MUTANTS
        stays = stays && !Wrong(StepMutant::TankLeaves);
        fought = fought || Wrong(StepMutant::AloneToo);
#endif
        kept.out = !kept.lost && !stays && fought && DiesSoon(bot, harm);
        kept.health = harm.health;
        kept.healthMs = bot.nowMs;
        return;
    }
    if (harm.health <= kept.health * FALLEN_SHARE)
    {
        kept.health = harm.health;
        kept.healthMs = bot.nowMs;
    }
    bool over = bot.nowMs - kept.healthMs >= DEATH_WAIT_MS;
#ifdef ENEMY_HARM_STEP_RULES_MUTANTS
    over = over && !Wrong(StepMutant::DeathNeverLost);
#endif
    if (over)
    {
        kept.out = false;
        kept.lost = true;
    }
}

// Whether a point of the bot's reach lies `more` yards outside every ground area and every circle of `out`
inline bool PlaceFree(Stepper const& bot, FightPlaceRules::Area const* ground, std::size_t groundCount,
                      Weighed const& out, Harm const& harm, float more)
{
    std::array<SteeringRules::Point, FightPlaceRules::REACH_SAMPLES> samples;
    FightPlaceRules::ReachSamples(bot.target, bot.reach, samples);
    auto const free = [&](SteeringRules::Point at)
    {
        for (std::size_t g = 0; g < groundCount; ++g)
            if (Apart(at, {ground[g].x, ground[g].y}) < KeepOut(ground[g].radius))
                return false;
        for (std::size_t o = 0; o < out.count; ++o)
            if (Apart(at, {out.out[o].x, out.out[o].y}) < KeepOut(out.out[o].radius) + more)
                return false;
        return Apart(at, {harm.x, harm.y}) >= KeepOut(harm.radius) + more;
    };
    return std::any_of(samples.begin(), samples.end(), free);
}

// Whether leaving the pulses keeps a melee bot from its target
inline void WatchReach(Stepper const& bot, Weighed const& pulses, StepMemory& memory)
{
    float const beyond = bot.targetSeen ? Apart(bot.at, bot.target) - bot.reach : 0.0f;
    // The layer takes no direction whose walk over the horizon meets a circle
    float const walk = bot.speed * SteeringRules::HORIZON_SECONDS;
    bool beside = false;
    for (std::size_t o = 0; o < pulses.count; ++o)
        beside = beside || Apart(bot.at, {pulses.out[o].x, pulses.out[o].y}) <= KeepOut(pulses.out[o].radius) + walk;
    if (beyond <= 0.0f || !beside)
    {
        memory.waits = false;
        return;
    }
    if (!memory.waits || beyond <= memory.beyond - REACH_GAIN_YARDS)
    {
        memory.waits = true;
        memory.beyond = beyond;
        memory.beyondMs = bot.nowMs;
        return;
    }
    bool lost = bot.nowMs - memory.beyondMs >= PULSE_WAIT_MS;
#ifdef ENEMY_HARM_STEP_RULES_MUTANTS
    lost = lost && !Wrong(StepMutant::PulseNeverLost);
#endif
    memory.pulseLost = lost;
}

// The harms the bot keeps out of at this step. `ground`: the step's areas on the ground
inline Weighed Weigh(Stepper const& bot, Harms const& harms, FightPlaceRules::Area const* ground,
                     std::size_t groundCount, StepMemory& memory)
{
    using FightPlaceRules::AreaSource;
    using FightPlaceRules::Role;
    std::array<Harm, HARMS_MAX> each{};
    std::size_t const count = OnePerEnemy(harms, each);
    if (memory.targetId != bot.targetId)
    {
        memory.targetId = bot.targetId;
        memory.pulseLost = false;
        memory.waits = false;
    }
    std::array<Kept, HARMS_MAX> kept{};
    std::array<std::size_t, HARMS_MAX> pulses{};
    std::size_t pulseCount = 0;
    float deaths = 0.0f;
    for (std::size_t i = 0; i < count; ++i)
    {
        kept[i] = KeptOf(memory, each[i]);
#ifdef ENEMY_HARM_STEP_RULES_MUTANTS
        if (Wrong(StepMutant::FollowerToo))
            each[i].follows = false;
#endif
        if (each[i].kind == Kind::Pulse)
            pulses[pulseCount++] = i;
        else if (DiesSoon(bot, each[i]) && Apart(bot.at, {each[i].x, each[i].y}) < KeepOut(each[i].radius))
            deaths += each[i].damage;
    }

    bool const fromAfar = bot.role == Role::Ranged || bot.role == Role::Healer;
    bool melee = bot.role == Role::Melee;
#ifdef ENEMY_HARM_STEP_RULES_MUTANTS
    melee = melee || (bot.role == Role::Tank && Wrong(StepMutant::TankLeaves));
#endif
    Weighed result;
    auto const leave = [&result](Harm const& harm, float dps)
    {
        result.out[result.count++] = {harm.x, harm.y, harm.radius,
                                      dps,    harm.z, harm.kind == Kind::Pulse ? AreaSource::Pulse : AreaSource::Death};
    };
    // The worst first, whatever the bot's own place, so that a step does not change which of two pulses it leaves
    std::sort(pulses.begin(), pulses.begin() + pulseCount,
              [&](std::size_t a, std::size_t b)
              {
#ifdef ENEMY_HARM_STEP_RULES_MUTANTS
                  if (Wrong(StepMutant::NearestFirst))
                      return Apart(bot.at, {each[a].x, each[a].y}) < Apart(bot.at, {each[b].x, each[b].y});
#endif
                  if (each[a].damagePerSecond != each[b].damagePerSecond)
                      return each[a].damagePerSecond > each[b].damagePerSecond;
                  return each[a].enemyId < each[b].enemyId;
              });
    if (!pulseCount)
        memory.pulseLost = false;
    for (std::size_t p = 0; p < pulseCount; ++p)
    {
        Harm const& harm = each[pulses[p]];
        Kept& own = kept[pulses[p]];
        bool out = fromAfar && !harm.follows;
        if (melee && !harm.follows && !memory.pulseLost)
        {
            float more = own.out ? 0.0f : NEW_PLACE_YARDS;
#ifdef ENEMY_HARM_STEP_RULES_MUTANTS
            more = Wrong(StepMutant::SameMargin) ? 0.0f : more;
#endif
            out = !bot.targetSeen || PlaceFree(bot, ground, groundCount, result, harm, more);
#ifdef ENEMY_HARM_STEP_RULES_MUTANTS
            out = out || Wrong(StepMutant::MeleeAlwaysOut);
#endif
        }
        own.out = out;
        if (out)
            leave(harm, harm.damagePerSecond);
    }
    if (melee)
        WatchReach(bot, result, memory);

    for (std::size_t i = 0; i < count; ++i)
    {
        Harm const& harm = each[i];
        if (harm.kind != Kind::Death)
            continue;
        float damage = deaths;
#ifdef ENEMY_HARM_STEP_RULES_MUTANTS
        damage = Wrong(StepMutant::OneDeathCounts) ? harm.damage : damage;
#endif
        WeighDeath(bot, harm, damage >= bot.health, kept[i]);
        bool keeps = fromAfar && !harm.follows;
#ifdef ENEMY_HARM_STEP_RULES_MUTANTS
        keeps = keeps && !Wrong(StepMutant::DeathByCircle);
#endif
        if (kept[i].out)
            leave(harm, FightAreaRules::UNKNOWN_DPS);
        else if (keeps)
            leave(harm, 0.0f);
    }

    memory.count = count;
    memory.kept = kept;
    for (std::size_t i = 0; i < count; ++i)
    {
        Harm const& harm = each[i];
        bool const pulse = harm.kind == Kind::Pulse;
        if (kept[i].out || (fromAfar && !harm.follows) || Apart(bot.at, {harm.x, harm.y}) >= harm.radius ||
            (!pulse && !DiesSoon(bot, harm)))
            continue;
        result.stays = std::max(result.stays, pulse ? AreaSource::Pulse : AreaSource::Death);
    }
    return result;
}

// The step's areas: those on the ground and the harms the bot keeps out of, the nearest edges first. Returns the count
inline std::size_t Join(SteeringRules::Point bot, FightPlaceRules::Area const* ground, std::size_t groundCount,
                        Weighed const& weighed, FightPlaceRules::Area* out)
{
    std::array<FightAreaRules::Hit, FightPlaceRules::AREAS_MAX + HARMS_MAX> hits{};
    std::size_t n = 0;
    for (; n < std::min(groundCount, FightPlaceRules::AREAS_MAX); ++n)
        hits[n] = {ground[n].x, ground[n].y, ground[n].radius, ground[n].damagePerSecond, ground[n].z};
    for (std::size_t i = 0; i < weighed.count; ++i)
        hits[n++] = weighed.out[i];
    return FightAreaRules::Merge(bot, hits.data(), n, std::numeric_limits<float>::max(), out);
}
}  // namespace EnemyHarmRules

#endif
