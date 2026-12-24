/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_FLAGRULES_H
#define PLAYERBOTS_FLAGRULES_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

// What a bot does at a battleground flag: whom it stops, how long it stays by a place its side has assaulted, and how
// far it lets itself be drawn away. Free of game types (tests/bg-flag-selftest.cpp).
namespace FlagRules
{
// From here most classes can still land a direct hit on someone at the flag
constexpr float CAPTURE_REACH = 30.0f;
constexpr float GUARD_LEASH = 30.0f;
// The capture's cast, with a second try after an interrupt
constexpr uint32_t CAST_WINDOW_MS = 15000;
constexpr uint32_t HOLD_TIMES = 2;
// Friends who stay by the one casting; the others go on to the next goal
constexpr size_t GUARDS_PER_CAPTURE = 2;

struct Enemy
{
    bool Visible = false;
    bool Capturing = false;
    bool Controlled = false;  // held in a crowd control that damage breaks
    float ToBot = 0.0f;
    std::optional<float> ToFlag;  // from the flag the bot stands at, if it stands at one
};

// The enemy to attack at a flag: the nearest one casting the capture, else the nearest within `around` of the flag
inline std::optional<size_t> PickEnemy(std::vector<Enemy> const& enemies, float around)
{
    std::optional<size_t> best;
    for (size_t i = 0; i < enemies.size(); ++i)
    {
        Enemy const& enemy = enemies[i];
        bool const stops = enemy.Capturing && enemy.ToBot <= CAPTURE_REACH;
        bool const guards = !enemy.Controlled && enemy.ToFlag && *enemy.ToFlag < around;
        if (!enemy.Visible || (!stops && !guards))
            continue;
        if (!best || (enemy.Capturing && !enemies[*best].Capturing) ||
            (enemy.Capturing == enemies[*best].Capturing && enemy.ToBot < enemies[*best].ToBot))
            best = i;
    }
    return best;
}

enum class PlaceNow : uint8_t
{
    NotOurs,
    Assaulted,  // by our side, its time running
    Ours
};

struct Hold
{
    bool Active = false;
    bool Assaulted = false;  // the capture went through
    uint32_t Match = 0;
    uint32_t Place = 0;
    uint32_t SinceMs = 0;
    uint32_t CaptureMs = 0;  // how long the place needs to become ours
    uint32_t Deaths = 0;
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
};

// A renewed cast starts the window again; an assault that already runs keeps its time
inline void Take(Hold& hold, Hold const& next)
{
    if (hold.Active && hold.Assaulted && hold.Match == next.Match && hold.Place == next.Place &&
        hold.Deaths == next.Deaths)
        return;
    hold = next;
    hold.Active = true;
    hold.Assaulted = false;
}

// Asked by every way to a new goal. False ends the hold.
inline bool KeepsGoal(Hold& hold, PlaceNow place, uint32_t match, uint32_t deaths, uint32_t nowMs)
{
    if (!hold.Active)
        return false;

    uint32_t const heldMs = nowMs - hold.SinceMs;
    bool keeps = hold.Match == match && hold.Deaths == deaths;
    switch (place)
    {
        case PlaceNow::Ours:
            keeps = false;
            break;
        case PlaceNow::Assaulted:
            hold.Assaulted = true;
            keeps = keeps && heldMs < hold.CaptureMs * HOLD_TIMES;
            break;
        case PlaceNow::NotOurs:
            keeps = keeps && !hold.Assaulted && heldMs < CAST_WINDOW_MS;
            break;
    }
    if (!keeps)
        hold = Hold();
    return keeps;
}

// `before` counts the friends at the flag who are asked first
inline bool StaysAsGuard(size_t before) { return before < GUARDS_PER_CAPTURE; }

inline bool MayFollow(float enemyToFlag) { return enemyToFlag <= GUARD_LEASH; }
}  // namespace FlagRules

#endif
