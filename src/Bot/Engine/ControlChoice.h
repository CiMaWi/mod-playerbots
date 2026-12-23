/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CONTROLCHOICE_H
#define _PLAYERBOT_CONTROLCHOICE_H

#include <cstddef>
#include <cstdint>
#include <span>

// Which enemy player a bot controls next (PvP control VC8), free of core objects so tests/control-choice-selftest.cpp
// proves it. First the tests that no weight outvotes, as the kinds of control an enemy may get (UseOf), then a score
// among the enemies on which a ready control of that kind lands. The weights are measured: NOTES of the plan
// pvp/control, "Trials"
namespace ControlChoice
{
// What an enemy player shows. Nothing hidden: no cooldown, no talent
struct Enemy
{
    bool healer = false;
    bool ranged = false;     // it fights from a distance
    bool casting = false;    // a cast or a channel runs
    bool ownTarget = false;  // the bot fights it
    bool mateOn = false;     // a mate has it as target
    bool teamDot = false;    // periodic damage of the bot's team is on it
    bool held = false;       // it is under a control now
    bool claimed = false;    // a mate casts a control at it or has just pressed one
    bool leftAlone = false;  // no control for another reason; it still counts as the one about to die
    std::uint8_t healthPct = 100;
    bool attacked = false;  // the bot or a mate has it as target
    bool spent = false;     // its way out of a control was seen used and is not back
    float petWorth = 0.0f;  // above 0: an enemy's pet, worth so much; it comes after every player
};

// The controls an enemy may get
enum class Use : std::uint8_t
{
    None,
    Stay,   // only what holds it where it is and leaves it open to damage: a stun, a horror
    Solid,  // only what damage does not break
    Any
};

// What the control is for; the trace's words are the lower-case names
enum class Job : std::uint8_t
{
    None,
    Kill,    // it holds the enemy the bot fights
    Healer,  // it keeps a healer from its work
    Caster,
    Melee
};

struct Weights
{
    float healer = 3.0f;
    float healerInKill = 2.0f;  // more for a healer while another enemy is about to die
    float ranged = 1.0f;
    float casting = 1.0f;
    float spent = 0.0f;
    float healerFirstPct = 0.0f;  // with an attacked enemy at or below it a free healer goes before all
};
inline constexpr Weights WEIGHTS{};

// Another enemy at or below this health % is about to die: its healers matter most now
constexpr std::uint8_t KILL_PCT = 60;

// From where an enemy of the class stops a cast (Classes of SharedDefines.h): these five from afar, the others in
// melee. A death knight's one strangle in two minutes holds nobody back
constexpr float InterruptYards(std::uint8_t playerClass)
{
    constexpr std::uint8_t HUNTER = 3, PRIEST = 5, SHAMAN = 7, MAGE = 8, WARLOCK = 9;
    switch (playerClass)
    {
        case HUNTER:
        case PRIEST:
        case SHAMAN:
        case MAGE:
        case WARLOCK:
            return 30.0f;
        default:
            return 6.0f;
    }
}

constexpr Use UseOf(Enemy const& enemy)
{
    if (enemy.held || enemy.claimed || enemy.leftAlone)
        return Use::None;
    if (enemy.ownTarget)
        return Use::Stay;
    if (enemy.mateOn || enemy.teamDot)
        return Use::Solid;
    return Use::Any;
}

constexpr Job JobOf(Enemy const& enemy)
{
    if (enemy.ownTarget)
        return Job::Kill;
    if (enemy.healer)
        return Job::Healer;
    return enemy.ranged ? Job::Caster : Job::Melee;
}

struct Choice
{
    std::size_t index = NONE;
    Job job = Job::None;

    static constexpr std::size_t NONE = static_cast<std::size_t>(-1);
};

// The worth of a control on an enemy that is not the bot's target. killOpen: another enemy is about to die
constexpr float WorthOf(Enemy const& enemy, bool killOpen, Weights const& weights = WEIGHTS)
{
    if (enemy.petWorth > 0.0f)
        return enemy.petWorth - 10.0f;
    float worth = enemy.casting ? weights.casting : 0.0f;
    if (enemy.spent)
        worth += weights.spent;
    if (enemy.healer)
        worth += weights.healer + (killOpen ? weights.healerInKill : 0.0f);
    else if (enemy.ranged)
        worth += weights.ranged;
    return worth;
}

// The bot's own target first, then the enemy chosen before (`kept`) while a control still lands on it, then the one
// worth most, the earlier of two equals. `lands(index, use)` says whether a ready control of that kind lands on the
// enemy now; it is asked only where the answer matters. An enemy that is out of reach still counts for the kill
template <typename Lands>
Choice Choose(std::span<Enemy const> enemies, std::size_t kept, Lands&& lands, Weights const& weights = WEIGHTS)
{
    auto const open = [&](std::size_t i) { return UseOf(enemies[i]) != Use::None && lands(i, UseOf(enemies[i])); };
    for (std::size_t victim = 0; victim < enemies.size(); ++victim)
        if (enemies[victim].attacked && !enemies[victim].healer && enemies[victim].healthPct <= weights.healerFirstPct)
            for (std::size_t i = 0; i < enemies.size(); ++i)
                if (enemies[i].healer && open(i))
                    return Choice{i, Job::Healer};
    for (std::size_t i = 0; i < enemies.size(); ++i)
        if (enemies[i].ownTarget && open(i))
            return Choice{i, Job::Kill};
    if (kept < enemies.size() && open(kept))
        return Choice{kept, JobOf(enemies[kept])};

    Choice best;
    float bestWorth = 0.0f;
    for (std::size_t i = 0; i < enemies.size(); ++i)
    {
        Enemy const& enemy = enemies[i];
        if (enemy.ownTarget)
            continue;

        bool killOpen = false;
        for (std::size_t other = 0; other < enemies.size(); ++other)
            killOpen = killOpen || (other != i && enemies[other].healthPct <= KILL_PCT);
        float const worth = WorthOf(enemy, killOpen, weights);
        if ((best.index == Choice::NONE || worth > bestWorth) && open(i))
        {
            best = Choice{i, JobOf(enemy)};
            bestWorth = worth;
        }
    }
    return best;
}
}  // namespace ControlChoice

#endif
