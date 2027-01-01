/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PACEPASS_H
#define PLAYERBOTS_PACEPASS_H

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

#include "Pace.h"

// The pace (Pace.h) in one pass of an engine over its rows: which row steps back, and when the first one that did goes
// after all. Pure, so the selftest runs a pass with the engine's own queue rules.
namespace PacePass
{
// What a queued row carries beside its relevance
enum Mark : uint8
{
    MARK_NONE = 0,
    MARK_PREREQUISITE = 1 << 0,  // it goes out for another button (a form, a stance) and is no press of its own
    MARK_SELDOM = 1 << 1         // its trigger is checked every few seconds only: a wish would end between two checks
};

// Two pushes of one row: needed for another button by either; seldom only when both are
inline uint8 MergeMarks(uint8 one, uint8 other)
{
    return static_cast<uint8>(((one | other) & MARK_PREREQUISITE) | (one & other & MARK_SELDOM));
}

struct Row
{
    uint32 Id = 0;       // Pace::SpellButton, Pace::ItemButton; 0: a press without a button (a cancelled form)
    float Rank = 0.0f;   // the relevance before the multipliers
    uint8 Marks = 0;     // Mark
    bool Press = false;  // a cast or an item use. Not: a move, the auto attack, the auto shot, the wand
    bool Dated = false;  // it answers an event, which has a due time of its own (Reaction.h)
    bool Global = true;  // the press is on the bot's global cooldown (told while the fight's opening is free)
};

// Whether a row that ran counts for the pace. What went out for another button does not: the button follows it, and as
// the first press of a fight it is still free
inline bool Counts(Row const& row) { return row.Press && row.Id != 0 && !(row.Marks & MARK_PREREQUISITE); }

// Kept: what the engine needs to queue a held row again
template <typename Kept>
class Pass
{
public:
    // A pass the pace leaves alone: every row goes
    Pass() = default;

    // asks: whether a row may be held at all. noPause: the first held row goes where the pass would end without a
    // press; the combat engine's passes only
    Pass(Pace::State& state, Pace::Hesitation const& hesitation, uint8 engine, uint32 busyMs, bool asks, bool noPause,
         uint32 nowMs)
        : _state(&state), _hesitation(&hesitation), _nowMs(nowMs), _asks(asks)
    {
        Pace::BeginCheck(state, engine, busyMs, nowMs);
        bool const free = Pace::IsFree(state, nowMs);
        _inGap = !free && busyMs == 0;
        _handsWait = Pace::HandsWait(state, nowMs);
        _hands = noPause && free;
        _keeps = asks && _hands;
    }

    bool On() const { return _state != nullptr; }

    // For a row every multiplier has let through, before its other tests. load, cooldownOver: called only if needed
    template <typename LoadNow, typename CooldownOver>
    bool Goes(Row const& row, LoadNow&& load, CooldownOver&& cooldownOver)
    {
        if (!row.Press)
            return true;

        // After a hold (HoldEnd.h), also where the fight left the bot meanwhile
        if (_handsWait)
            return false;

        if (!_asks)
            return true;

        if (_inGap)
            return false;

        if (!row.Id || row.Dated || row.Marks != MARK_NONE || _hesitation->HeldShare <= 0.0f)
            return true;

        return Pace::Ask(*_state, *_hesitation, row.Id, row.Rank, load, _nowMs, cooldownOver);
    }

    // The combat engine's pass ends, the bot was free to press and nothing went out. Also before the combat flag, when
    // nothing is held yet: an opener that is overlooked must not leave the bot standing before its enemy
    bool Idle() const { return _hands && !_pressed; }

    // The same, and it has pressed nothing for so long since it became free
    bool IdleFor(uint32 ms) const { return Idle() && !Pace::Before(_nowMs, _state->FreeSinceMs + ms); }

    // Whether a held row that is possible is to be kept for the pass's end
    bool Keeps() const { return _keeps; }
    void Keep(uint32 id, Kept kept) { _kept.emplace_back(id, std::move(kept)); }
    bool HasKept() const { return !_kept.empty(); }

    // A row that is possible is about to run. A kept one goes before it when it would end the pass without a press.
    // grants: a move that only gives a permission, after which the pass goes on
    bool GoesBefore(Row const& next, bool grants) const { return HasKept() && !next.Press && !grants; }

    // The first kept row. release: it goes, now or after what it needs first (a form), and is held no longer
    std::optional<Kept> Take(bool release = true)
    {
        if (_kept.empty())
            return std::nullopt;

        if (release)
            Pace::Release(*_state, _kept.front().first, _nowMs);
        std::optional<Kept> first(std::move(_kept.front().second));
        _kept.erase(_kept.begin());
        return first;
    }

    // For the time the row's action runs
    Pace::GoingOut GoesOut(Row const& row) const { return Pace::GoingOut(_state, Counts(row) ? row.Id : 0); }

    // The row ran
    Pace::Pressed Went(Row const& row)
    {
        _pressed |= row.Press;
        return _state && Counts(row) ? Pace::Press(*_state, row.Id, row.Rank, _nowMs, row.Global) : Pace::Pressed();
    }

private:
    Pace::State* _state = nullptr;
    Pace::Hesitation const* _hesitation = nullptr;
    uint32 _nowMs = 0;
    bool _asks = false;
    bool _inGap = false;
    bool _handsWait = false;
    bool _hands = false;  // free to press, in the combat engine
    bool _keeps = false;
    bool _pressed = false;
    std::vector<std::pair<uint32, Kept>> _kept;
};
}  // namespace PacePass

#endif
