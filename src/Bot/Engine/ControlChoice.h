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
// Whom of ours an enemy has selected; of two in danger the later word goes first
enum class Attacked : std::uint8_t
{
    Nobody,
    Mate,
    Self,
    Healer  // a mate that heals
};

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
    Attacked attacks = Attacked::Nobody;
    bool danger = false;  // the one it attacks is about to die, and the bot thinks of helping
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
    Guard,   // it holds an enemy off the one of ours he attacks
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
    float attacks = 0.3f;  // times the rank of whom it attacks; with the two above still under a healer
};
inline constexpr Weights WEIGHTS{};

// Another enemy at or below this health % is about to die: its healers matter most now
constexpr std::uint8_t KILL_PCT = 60;

// A mate in danger: from when on, and when the bot last saw one so. One draw of its skill for each
// (ControlStrategy.cpp)
struct Occasion
{
    std::uint32_t beganMs = 0;
    std::uint32_t seenMs = 0;
};

// A danger that comes back within it is the same occasion: each heal lifts the mate over the line for a moment
constexpr std::uint32_t OCCASION_GAP_MS = 5000;

// When the occasion seen at nowMs began; notes the look
constexpr std::uint32_t BeganAt(Occasion& occasion, std::uint32_t nowMs)
{
    if (!occasion.seenMs || nowMs - occasion.seenMs > OCCASION_GAP_MS)
        occasion.beganMs = nowMs;
    occasion.seenMs = nowMs ? nowMs : 1;
    return occasion.beganMs;
}

// The world log's words
constexpr char const* WordOf(Job job)
{
    switch (job)
    {
        case Job::Guard:
            return "guard";
        case Job::Kill:
            return "kill";
        case Job::Healer:
            return "healer";
        case Job::Caster:
            return "caster";
        case Job::Melee:
            return "melee";
        default:
            return "none";
    }
}

constexpr char const* WordOf(Attacked attacked)
{
    switch (attacked)
    {
        case Attacked::Mate:
            return "mate";
        case Attacked::Self:
            return "self";
        case Attacked::Healer:
            return "healer";
        default:
            return "nobody";
    }
}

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

// It is about to kill one of ours: held before anything else. An enemy healer kills nobody
constexpr bool Guards(Enemy const& enemy) { return enemy.danger && !enemy.healer && enemy.attacks != Attacked::Nobody; }

constexpr Job JobOf(Enemy const& enemy)
{
    if (Guards(enemy))
        return Job::Guard;
    if (enemy.ownTarget)
        return Job::Kill;
    if (enemy.healer)
        return Job::Healer;
    if (enemy.attacks != Attacked::Nobody)
        return Job::Guard;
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
    float worth = enemy.casting ? weights.casting : 0.0f;
    if (enemy.healer)
        worth += weights.healer + (killOpen ? weights.healerInKill : 0.0f);
    else
        worth += (enemy.ranged ? weights.ranged : 0.0f) + weights.attacks * static_cast<float>(enemy.attacks);
    return worth;
}

// Who is about to kill one of ours first (Guards), by whom he attacks; then the bot's own target, then the enemy chosen
// before (`kept`) while a control still lands on it, then the one worth most, the earlier of two equals. `lands(index,
// use)` says whether a ready control of that kind lands on the enemy now; it is asked only where the answer matters. An
// enemy that is out of reach still counts for the kill
template <typename Lands>
Choice Choose(std::span<Enemy const> enemies, std::size_t kept, Lands&& lands, Weights const& weights = WEIGHTS)
{
    auto const open = [&](std::size_t i) { return UseOf(enemies[i]) != Use::None && lands(i, UseOf(enemies[i])); };
    std::size_t guard = Choice::NONE;
    auto const before = [&](std::size_t i, std::size_t than)
    {
        if (enemies[i].attacks != enemies[than].attacks)
            return enemies[i].attacks > enemies[than].attacks;
        return than != kept &&
               (i == kept || WorthOf(enemies[i], false, weights) > WorthOf(enemies[than], false, weights));
    };
    for (std::size_t i = 0; i < enemies.size(); ++i)
        if (Guards(enemies[i]) && (guard == Choice::NONE || before(i, guard)) && open(i))
            guard = i;
    if (guard != Choice::NONE)
        return Choice{guard, Job::Guard};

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
