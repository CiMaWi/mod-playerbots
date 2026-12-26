/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_MOVETOLOOTRULES_H
#define _PLAYERBOT_MOVETOLOOTRULES_H

#include <algorithm>
#include <cstdint>

// The rules of MoveToLootAction: when a loot target is given up (no progress, beyond its reach, no way to it).
// Player-free for the selftest (tests/move-to-loot-rules-selftest.cpp)
namespace MoveToLootRules
{
constexpr std::uint32_t NO_PROGRESS_MS = 5000;  // give up on a target after 5 s without progress
constexpr float PROGRESS_YARDS = 0.5f;          // a smaller gain is distance jitter
constexpr float REACHED_MARGIN_YARDS = 2.0f;    // this near the contact distance the target is reached

// The yards the bot's own kill is fetched from (planner-5 PY15b, PY.11): a caster's range and some drift
constexpr float KILL_REACH_YARDS = 40.0f;

// The target watched (its raw guid, 0: none), the nearest distance reached, when it was reached and the last call
struct Watch
{
    std::uint64_t target = 0;
    float distance = 0.0f;
    std::uint32_t sinceMs = 0;
    std::uint32_t lastMs = 0;
};

// One call of the move to `target`, `distance` yards away: true (and the watch cleared) when the bot has got no
// nearer for NO_PROGRESS_MS since the target's first call. The clock runs between calls however far apart they come,
// so a target whose calls are seconds apart (another action claiming the ticks between) is given up too. With
// pauseRestarts (a chest the chest rule took, QT41, tried once, and the bot's own kill, planner PX.14: a fight on the
// way must not count against them) a call NO_PROGRESS_MS or more after the one before restarts the clock from where the
// bot stands then. While the steering walks the bot to its own kill (`steered`) the clock stands still (PX.14).
inline bool GiveUp(Watch& watch, std::uint64_t target, float distance, std::uint32_t nowMs, float contactYards,
                   bool pauseRestarts = false, bool steered = false)
{
    if (target != watch.target)
        watch = Watch{target, distance, nowMs, nowMs};
    else if (distance < watch.distance - PROGRESS_YARDS || (pauseRestarts && nowMs - watch.lastMs >= NO_PROGRESS_MS))
    {
        watch.distance = distance;
        watch.sinceMs = nowMs;
    }
    else if (steered)
        watch.sinceMs += nowMs - watch.lastMs;
    watch.lastMs = nowMs;

    if (distance <= contactYards + REACHED_MARGIN_YARDS || nowMs - watch.sinceMs < NO_PROGRESS_MS)
        return false;
    watch = Watch{};
    return true;
}

// A target farther than the yards it may be taken from (`lootYards`, Playerbots.LootDistance, or its `reach`: a chest
// the chest rule took, a node passed by) is out of the bot's reach: the bot was carried or walked away from it, and a
// path search to it can hold the map update for most of a second (planner PN41). The pickup's own bound
// (LootObjectStack::GetNearest) uses the same distance and limit, so a target is never beyond it when picked. While the
// steering walks the bot to its own kill (`steered`) its way round may lead past the reach: the kill is kept, no path
// is searched then (planner PX.14); it is judged again once the steering has ended.
inline bool Beyond(float distance, float lootYards, float reach, bool steered = false)
{
    return !steered && distance > std::max(lootYards, reach);
}

// The `reach` of a kill of the bot's (LootObjectStack::AddKill): a bot that runs its own life goes back for the corpse
// it dropped from where it fought, outside an instance; elsewhere 0, the loot distance alone
inline float KillReach(bool ownLife, bool instance) { return ownLife && !instance ? KILL_REACH_YARDS : 0.0f; }

// The bot's own kill, fetched before anything else is begun (planner PX.14): a corpse with a kill's reach. An object is
// none: a wait the steering makes on the way to a chest would hold the bot from its work for it
inline bool OwnKill(bool corpse, float reach) { return corpse && reach > 0.0f; }

// Which of two loot targets is fetched first: the bot's own kill before anything else, else the nearer one. A chest in
// sight led the bot away from its kill until the corpse lay beyond its reach (planner PX.14)
inline bool Sooner(bool ownKill, float distance, bool otherOwnKill, float otherDistance)
{
    return ownKill != otherOwnKill ? ownKill : distance < otherDistance;
}

// Whether the walk to a chest or a node ends here (planner PQ9): the layer makes the bot wait for the way (`waits`) or
// attacked for it (`fought`). The walk held the bot's rest and its order through one wait and fight after another. A
// corpse is fetched through both (PX4)
inline bool GivesWay(bool corpse, bool waits, bool fought) { return !corpse && (waits || fought); }

// How an order to move ended: NoWay the mesh has no way within the approach's bound; Walking the last move still runs
// or is repeated, or the steering walks the bot to its kill; Held no answer about the way (another refusal of the
// steering's, a passenger, no point in sight)
enum class Order : std::uint8_t
{
    Moved,
    NoWay,
    Walking,
    Held
};

// A move the steering refused: while it walks the bot to its own kill (`steered`: round a creature, a wait for one) the
// walk to the loot goes on under it (planner PX.14); any other refusal of its is no answer about the way
inline Order Refused(bool steered) { return steered ? Order::Walking : Order::Held; }

enum class Next : std::uint8_t
{
    Walk,       // the bot is on its way: the action keeps the turn, or the next one down chooses a fight (PX4)
    AskTarget,  // order the move to the target itself
    Drop,       // give the target up at once
    Keep        // ask again next tick
};

// After the order to the target itself
inline Next AfterTarget(Order order)
{
    switch (order)
    {
        case Order::Moved:
        case Order::Walking:
            return Next::Walk;
        case Order::NoWay:
            return Next::Drop;
        case Order::Held:
            break;
    }
    return Next::Keep;
}

// After the order to a point round the target. A target with a reach of its own (passed by, GatherPassBy) is fetched
// from afar, where no point round it need be in sight (the way rounded a rise): the order then goes to the target
// itself, which the bot saw when it was admitted (WR30), and only that one judges the way
inline Next AfterNear(Order order, float reach)
{
    bool const onItsWay = order == Order::Moved || order == Order::Walking;
    return !onItsWay && reach > 0.0f ? Next::AskTarget : AfterTarget(order);
}
}  // namespace MoveToLootRules

#endif
