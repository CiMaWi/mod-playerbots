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
    bool onHealer = false;   // it is no healer and attacks one of the bot's team
    bool leftAlone = false;  // no control for another reason; it still counts as the one about to die
    std::uint8_t healthPct = 100;

    // For the choice by purpose (Chris's order, VC.10)
    bool victim = false;        // the team wants to kill it now
    bool saves = false;         // it may have an answer ready: its own defence or escape, or one for the victim
    bool ending = false;        // a cast that matters runs and is about to end
    bool heavy = false;         // that cast is a heal on a hurt unit or a control on one of ours
    bool bursts = false;        // it shows a big damage buff
    float urgency = 0.0f;       // 0..1: how much the one it attacks needs relief
    float wayOut = 0.0f;        // 0..1: how sure it is to end a control at once (its medallion or racial)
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
    float onHealer = 0.0f;  // trial
    bool ownFirst = true;   // trial
};
inline constexpr Weights WEIGHTS{};

// What a control is for, in the order of what usually matters most
enum class Purpose : std::uint8_t
{
    None,
    Healing,   // it keeps a healer from healing
    Defence,   // it keeps the one who should die from a defence or an escape
    Pressure,  // it relieves one of ours
    Cast,      // it stops a cast just before its end
    Damage     // it only lowers the damage of the enemy
};
inline constexpr char const* PURPOSE_NAMES[] = {"none", "healing", "defence", "pressure", "cast", "damage"};

struct PurposeWeights
{
    float healing = 1.0f;
    float defence = 1.0f;
    float pressure = 1.0f;
    float cast = 1.0f;
    float damage = 1.0f;
    float wayOut = 0.0f;  // how much less a control is worth that the enemy ends at once
};

// Another enemy at or below this health % is about to die: its healers matter most now
constexpr std::uint8_t KILL_PCT = 60;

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
    Purpose purpose = Purpose::None;

    static constexpr std::size_t NONE = static_cast<std::size_t>(-1);
};

// The worth of a control on an enemy that is not the bot's target. killOpen: another enemy is about to die
constexpr float WorthOf(Enemy const& enemy, bool killOpen, Weights const& weights = WEIGHTS)
{
    float worth = (enemy.casting ? weights.casting : 0.0f) + (enemy.onHealer ? weights.onHealer : 0.0f);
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
    auto const open = [&](std::size_t i)
    { return UseOf(enemies[i]) != Use::None && static_cast<float>(lands(i, UseOf(enemies[i]))) > 0.0f; };
    auto const own = [&]
    {
        for (std::size_t i = 0; i < enemies.size(); ++i)
            if (enemies[i].ownTarget && open(i))
                return Choice{i, Job::Kill};
        return Choice{};
    };
    if (weights.ownFirst)
        if (Choice const choice = own(); choice.index != Choice::NONE)
            return choice;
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
        float worth = WorthOf(enemy, killOpen, weights);
        if (UseOf(enemy) != Use::None)
            if (float const gain = static_cast<float>(lands(i, UseOf(enemy))); gain != 1.0f)
                worth = (1.0f + worth) * gain;
        if ((best.index == Choice::NONE || worth > bestWorth) && open(i))
        {
            best = Choice{i, JobOf(enemy)};
            bestWorth = worth;
        }
    }
    return best.index == Choice::NONE && !weights.ownFirst ? own() : best;
}

struct Reason
{
    Purpose purpose = Purpose::None;
    float worth = 0.0f;
};

// The purpose that a control of the enemy serves best, and its worth. window: the team bursts somebody now; killOpen:
// another enemy is about to die
constexpr Reason ReasonFor(Enemy const& enemy, bool window, bool killOpen, PurposeWeights const& weights)
{
    Reason best;
    auto const offer = [&](Purpose purpose, float worth)
    {
        if (worth > best.worth)
            best = {purpose, worth};
    };
    if (enemy.healer)
        offer(Purpose::Healing, weights.healing * (window ? 6.0f : killOpen ? 5.0f : 2.5f));
    if (enemy.saves)
        offer(Purpose::Defence, weights.defence * (!enemy.victim ? 3.5f : window ? 5.0f : 4.0f));
    if (enemy.urgency > 0.0f)
        offer(Purpose::Pressure, weights.pressure * (2.5f + 3.0f * enemy.urgency));
    if (enemy.ending)
        offer(Purpose::Cast, weights.cast * (enemy.heavy ? 4.5f : 2.2f));
    offer(Purpose::Damage, weights.damage * (1.0f + (enemy.bursts ? 1.0f : 0.0f) + (enemy.ranged ? 0.5f : 0.0f)));
    return best;
}

// The enemy on which a control serves the best purpose. `lands(index, use, reason)` as in Choose
template <typename Lands>
Choice ChooseByPurpose(std::span<Enemy const> enemies, std::size_t kept, bool window, Lands&& lands,
                       PurposeWeights const& weights = {})
{
    Choice best;
    float bestWorth = 0.0f;
    for (std::size_t i = 0; i < enemies.size(); ++i)
    {
        Enemy const& enemy = enemies[i];
        if (UseOf(enemy) == Use::None)
            continue;
        bool killOpen = false;
        for (std::size_t other = 0; other < enemies.size(); ++other)
            killOpen = killOpen || (other != i && enemies[other].healthPct <= KILL_PCT);
        Reason const reason = ReasonFor(enemy, window, killOpen, weights);
        // no flips between equals
        float const holds = 1.0f - weights.wayOut * enemy.wayOut;
        float const worth = reason.worth * holds + (i == kept && reason.worth > 0.0f ? 0.5f : 0.0f);
        if (worth > bestWorth && lands(i, UseOf(enemy), reason))
        {
            best = Choice{i, JobOf(enemy), reason.purpose};
            bestWorth = worth;
        }
    }
    return best;
}
}  // namespace ControlChoice

#endif
