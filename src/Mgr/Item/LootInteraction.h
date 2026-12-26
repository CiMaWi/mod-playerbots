/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_LOOTINTERACTION_H
#define PLAYERBOTS_LOOTINTERACTION_H

#include <algorithm>
#include <cstdint>

namespace LootInteraction
{
constexpr uint32_t PhaseMs = 15000;

// A response's window stays open a human time before its release (planner PN40, PN.51): the bot kneels once per corpse,
// one corpse after another. The hold is the shortest one, a drawn share of the spread and a little per item stored
// (at most HoldItemsCounted items): 1 to 3 s
constexpr uint32_t HoldMinMs = 1000;
constexpr uint32_t HoldSpreadMs = 1000;
constexpr uint32_t HoldPerItemMs = 250;
constexpr uint32_t HoldItemsCounted = 4;

// Between a release and the next window the bot stands a drawn moment (planner-5 PY6): nobody clicks faster
constexpr uint32_t StandMinMs = 400;
constexpr uint32_t StandMaxMs = 900;

inline uint32_t HoldMs(uint32_t drawnMs, uint32_t stored)
{
    return HoldMinMs + std::min(drawnMs, HoldSpreadMs) + std::min(stored, HoldItemsCounted) * HoldPerItemMs;
}

enum class Phase : uint8_t
{
    Idle,
    Preparing,
    Requested,
    AwaitingRelease
};

struct Transaction
{
    uint64_t Guid = 0;
    uint32_t Generation = 0;
    Phase Current = Phase::Idle;
    bool Expired = false;
    bool Worked = false;
    bool Deferred = false;
    bool Left = false;
    bool Holding = false;     // the response came: the window is held open until ReleaseAt
    uint32_t ReleaseAt = 0;   // getMSTime of the held window's release
    uint32_t ReleasedAt = 0;  // getMSTime the last window closed; Clear keeps it and the stand
    uint32_t StandMs = 0;

    void Released(uint32_t now, uint32_t standMs)
    {
        ReleasedAt = now;
        StandMs = standMs;
    }
    // No window opens while the bot still stands after the last one (the clock wraps)
    bool Standing(uint32_t now) const { return now - ReleasedAt < StandMs; }
    uint32_t StandLeft(uint32_t now) const { return Standing(now) ? StandMs - (now - ReleasedAt) : 0; }

    bool Pending() const { return Current == Phase::Requested || Current == Phase::AwaitingRelease; }
    bool AllowsAttempt(uint64_t guid) const
    {
        return !Guid || (Guid == guid && Current == Phase::Preparing && !Expired && !_paused);
    }

    void Observe(uint32_t now, bool paused)
    {
        if (!Guid || Expired)
            return;

        uint32_t const elapsed = now - _sampledAt;
        if (!_paused)
        {
            if (elapsed >= _remainingMs)
                Expired = true;
            else
                _remainingMs -= elapsed;
        }
        _sampledAt = now;
        _paused = paused;
    }

    bool Prepare(uint64_t guid, uint32_t now)
    {
        if (!guid || !AllowsAttempt(guid))
            return false;
        if (Guid)
            return true;

        Guid = guid;
        ++Generation;
        Current = Phase::Preparing;
        _sampledAt = now;
        _remainingMs = PhaseMs;
        return true;
    }

    bool Begin(uint64_t guid, uint32_t now)
    {
        Observe(now, _paused);
        if (!Prepare(guid, now))
            return false;
        Current = Phase::Requested;
        return true;
    }

    bool Open(uint64_t guid, uint32_t now)
    {
        Observe(now, _paused);
        if (Guid != guid || Current != Phase::Requested || Expired)
            return false;
        Current = Phase::AwaitingRelease;
        _remainingMs = PhaseMs;
        return true;
    }

    void Clear()
    {
        Guid = 0;
        Current = Phase::Idle;
        Expired = false;
        Worked = false;
        Deferred = false;
        Left = false;
        Holding = false;
        ReleaseAt = 0;
        _paused = false;
    }

private:
    uint32_t _sampledAt = 0;
    uint32_t _remainingMs = 0;
    bool _paused = false;
};

// The held window's release is due once its hold has passed (the clock wraps)
inline bool ReleaseDue(Transaction const& state, uint32_t now)
{
    return state.Holding && static_cast<int32_t>(now - state.ReleaseAt) >= 0;
}

// Queues the held window's release once due (once); the core closes the window and ConsumeClosed ends the transaction
template <class Release>
bool ReleaseWhenDue(Transaction& state, uint32_t now, Release&& release)
{
    if (!ReleaseDue(state, now))
        return false;
    state.Holding = false;
    release();
    return true;
}

enum class Attempt : uint8_t
{
    Failed,
    Prepared,
    Requested
};

// Both preparation steps consume the scheduled tick, without reporting a request to direct callers.
template <class Adapter>
Attempt Execute(Adapter& adapter)
{
    if (!adapter.Admit())
        return Attempt::Failed;
    if (adapter.PrepareMotion())
        return Attempt::Prepared;
    if (!adapter.Request())
    {
        adapter.Defer();
        return Attempt::Failed;
    }

    adapter.Begin();
    return Attempt::Requested;
}

// What a marked corpse is asked for (dungeons-4 WJ7b). A creature keeps its guid over a respawn: Death (its respawn
// time, set at each death) tells the corpses apart
struct CorpseLook
{
    int64_t Death = 0;
    bool Waits = false;      // a group roll runs on it, or its items are another member's to take first
    bool Skinnable = false;  // emptied: open to a skinner
};

// A loot target the bot opened and left an item in for lack of room (upkeep WU36): it stays in the bot's loot list as
// left and is not attempted again until the bot's free bag slots rise above their count at the leave (a slot freed,
// a bag added or an item destroyed for space); it leaves the list when its object is gone. The count is read only
// for a left target, so a target that was never left costs nothing more. An object with nothing the bot takes is
// marked empty (planner PQ16): done for it until the object is gone or spawned anew, a corpse as StandsOn says.
struct LeftForRoom
{
    bool Left = false;
    bool Empty = false;  // the object held nothing for the bot: no freed slot changes that
    uint32_t FreeAtLeave = 0;
    bool Corpse = false;  // an empty one that is a corpse: marked as long as it stays what Look saw
    CorpseLook Look;

    void Leave(uint32_t freeSlots)
    {
        Left = true;
        Empty = false;
        Corpse = false;
        FreeAtLeave = freeSlots;
    }
    void LeaveEmpty()
    {
        Left = true;
        Empty = true;
        Corpse = false;
    }
    void LeaveCorpse(CorpseLook const& look)
    {
        Left = true;
        Empty = true;
        Corpse = true;
        Look = look;
    }
    // A corpse's mark ends when the roll or the other member's turn it was made under ends, when the corpse can be
    // skinned, and with that death
    bool StandsOn(CorpseLook const& now) const
    {
        return !Corpse || (now.Death == Look.Death && !now.Skinnable && (!Look.Waits || now.Waits));
    }
    // An empty game object's mark ends once it is seen not spawned: the next spawn is a new one
    bool EmptyEnds(bool spawned) const { return Left && Empty && !Corpse && !spawned; }
    bool Blocks(uint32_t freeSlots) const { return Left && (Empty || freeSlots <= FreeAtLeave); }
};

// The free slots a response leaves: the items it stored are still queued packets when it ends, and each may take a
// slot (one that stacks errs towards an earlier attempt, never a later one)
inline uint32_t FreeAfterStore(uint32_t freeSlots, uint32_t stored)
{
    return freeSlots > stored ? freeSlots - stored : 0;
}

// The slots a response's own queued stores still owe (planner PW16): the loop weighs one item at a time against the
// live bag, which cannot see the stores it queued (each runs later), so after one destroy every later item saw the same
// free slot. An item taking newSlots fits when the live free slots, less the slots earlier queued stores of this
// response will take, cover it. One that stacks (newSlots 0) always fits; with nothing reserved the live check is exact
// (it also covers a free slot in a special bag that the general count does not see)
inline bool FitsAfterQueued(uint32_t liveFree, uint32_t reserved, uint32_t newSlots)
{
    return newSlots == 0 || reserved == 0 || liveFree >= reserved + newSlots;
}

// A window with nothing the bot takes: every slot it could take was refused, or there was none. A corpse with a dungeon
// key left for a person is looked at again (the person may go); any other loot (an item's, a hide) is never marked
inline bool NothingFor(bool object, bool corpse, bool keyLeft, uint32_t offered, uint32_t refused)
{
    return refused == offered && (object || (corpse && !keyLeft));
}

// The response disposition and matching core close share this seam with the offline adapter. A target left for room
// stays as left; one with nothing the bot takes and no gold (nothing: NothingFor, planner-5 PY5) is marked done for it,
// and so is a game object that gave something and keeps items the bot refuses (refused, planner PQ16), unless it is
// worked several times (again: a vein, a herb, a fishing pool); another game object with nothing stored keeps its time
// backoff; anything else is done and removed. The transaction's own window is held open holdMs (ReleaseWhenDue releases
// it); a stale or unsolicited response's window is released at once, as nothing else would close it
template <class Defer, class Leave, class LeaveEmpty, class Remove, class Release>
void CompleteResponse(Transaction& state, uint64_t guid, uint32_t gold, uint32_t stored, bool gameObject,
                      bool leftForRoom, bool nothing, bool refused, bool again, uint32_t now, uint32_t holdMs,
                      Defer&& defer, Leave&& leave, LeaveEmpty&& leaveEmpty, Remove&& remove, Release&& release)
{
    bool const empty = !leftForRoom && ((gameObject && refused && !again) || (nothing && !stored && !gold));
    bool const deferred = !empty && !leftForRoom && !stored && gameObject;
    bool const own = state.Guid == guid && state.Current == Phase::AwaitingRelease;
    if (own)
    {
        state.Worked = gold != 0 || stored != 0;
        state.Deferred = deferred;
        state.Left = leftForRoom;
    }
    if (leftForRoom)
        leave();
    else if (empty)
        leaveEmpty();
    else if (deferred)
        defer();
    else
        remove();
    if (!own)
        release();
    else if (!state.Holding)
    {
        state.Holding = true;
        state.ReleaseAt = now + holdMs;
    }
}

template <class Finish>
bool ConsumeClosed(Transaction const& state, uint64_t window, uint32_t& completed, Finish&& finish)
{
    if (state.Current != Phase::AwaitingRelease || window == state.Guid)
        return false;
    if (state.Worked && !state.Expired)
        ++completed;
    finish(state.Expired    ? "timeout"
           : state.Worked   ? "closed"
           : state.Left     ? "left"
           : state.Deferred ? "deferred"
                            : "empty");
    return true;
}

template <class Adapter>
bool ConsumeExpiry(Transaction const& state, Adapter& adapter)
{
    if (!state.Expired)
        return false;
    adapter.Cancel("timeout");
    return true;
}
}  // namespace LootInteraction

#endif
