/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_COMPANYWISHES_H
#define PLAYERBOTS_COMPANYWISHES_H

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

#include "CompanyRules.h"

// Groups-2 GR16 (GR.9, plan 3.5): each company member's wish in the game. The member's map thread notes the wish its
// plan gives (NotePlan) and steps it at its planner ticks (Tick, CompanyRules::Step); the person's word comes from the
// world thread (the bridge rows wish_hold and wish_go, the test player's `wish` verb: Answer). Keyed by the member's
// guid, no game types; a member that is no company member any more is forgotten (Forget) or pruned after PRUNE_MS
// without a tick. One atomic load while no company member has an entry; O(1) under the mutex otherwise
namespace CompanyWishes
{
// The own need's option whose wish is going (Goals::GoalKind as a number, its reason): it passes the company gate
// (Situation::wishGoing); kind 0: none
struct Errand
{
    std::uint8_t kind = 0;
    std::string reason;
};

// One step's outcome for the caller's rows and acts
struct Ticked
{
    CompanyRules::WishState before = CompanyRules::WishState::None;
    CompanyRules::Wish wish;
    bool say = false;
    Errand errand;  // the option behind the wish (an own need's kind and reason)
};

// A member's arrival back with its person ends a going own need (the errand's way back)
constexpr float BACK_YARDS = 30.0f;
constexpr std::uint32_t PRUNE_MS = 10 * 60 * 1000;
constexpr std::size_t PRUNE_AT = 256;

class Board
{
public:
    static Board& Instance()
    {
        static Board board;
        return board;
    }

    bool Any() const { return _count.load(std::memory_order_acquire) != 0; }

    // The member's map thread, at a plan it took: the wish that plan gives (`now`), the option behind it and whether
    // the going own need still runs (kept in the plan or the running goal: the wish then stays itself)
    void NotePlan(std::uint64_t member, CompanyRules::WishNow const& now, Errand errand, bool needRuns)
    {
        std::lock_guard<std::mutex> guard(_lock);
        Entry& entry = Find(member);
        bool const keeps = needRuns && entry.wish.state == CompanyRules::WishState::Going &&
                           CompanyRules::ClassOf(entry.wish.kind) == CompanyRules::WishClass::OwnNeed;
        if (keeps)
            return;
        entry.current = now;
        if (now.kind != CompanyRules::WishKind::None)
            entry.errand = std::move(errand);
    }

    // The member's map thread, each planner tick of a company member: one step of its wish. `back`: the member stands
    // within BACK_YARDS of its person. A going own need whose plan no longer gives it (the errand is done) is on its
    // way back: it stays itself until the member is back, then ends done
    Ticked Tick(std::uint64_t member, std::uint32_t now, bool back, CompanyRules::Clocks const& clocks)
    {
        std::lock_guard<std::mutex> guard(_lock);
        Entry& entry = Find(member);
        entry.lastTick = now;
        CompanyRules::Tick tick;
        tick.now = now;
        tick.word = std::exchange(entry.word, CompanyRules::Word::None);
        tick.current = entry.current;
        bool const going = entry.wish.state == CompanyRules::WishState::Going;
        bool const ownNeed = CompanyRules::ClassOf(entry.wish.kind) == CompanyRules::WishClass::OwnNeed;
        if (going && ownNeed && !CompanyRules::Detail::Same(entry.wish, entry.current))
            entry.returning = true;
        if (going && entry.returning)
        {
            tick.current = {entry.wish.kind, entry.wish.target, entry.wish.urgency};
            tick.acted = back;
        }
        tick.acted = std::exchange(entry.acted, false) || tick.acted;
        CompanyRules::Stepped const out = CompanyRules::Step(entry.wish, tick, clocks);
        Ticked ticked{entry.wish.state, out.wish, out.say, entry.errand};
        if (out.wish.state != CompanyRules::WishState::Going)
            entry.returning = false;
        if (entry.returning && out.wish.state == CompanyRules::WishState::Going)
            entry.current = {out.wish.kind, out.wish.target, out.wish.urgency};
        entry.wish = out.wish;
        return ticked;
    }

    // The member's map thread: the going act of a leave or a group's choice ended; the next step ends the wish done
    void Acted(std::uint64_t member)
    {
        std::lock_guard<std::mutex> guard(_lock);
        if (auto const found = _entries.find(member); found != _entries.end())
            found->second.acted = true;
    }

    // World thread: the person's word on the member's wish. False: the member has no open wish (refusal no_wish)
    bool Answer(std::uint64_t member, CompanyRules::Word word)
    {
        std::lock_guard<std::mutex> guard(_lock);
        auto const found = _entries.find(member);
        if (found == _entries.end() || !CompanyRules::Detail::Open(found->second.wish.state))
            return false;
        found->second.word = word;
        return true;
    }

    bool Open(std::uint64_t member) const
    {
        if (!Any())
            return false;
        std::lock_guard<std::mutex> guard(_lock);
        auto const found = _entries.find(member);
        return found != _entries.end() && CompanyRules::Detail::Open(found->second.wish.state);
    }

    // The member's map thread at its plan's submit: the own need whose wish is going (CompanyRules::Passes)
    Errand Going(std::uint64_t member) const
    {
        if (!Any())
            return {};
        std::lock_guard<std::mutex> guard(_lock);
        auto const found = _entries.find(member);
        if (found == _entries.end() || !CompanyRules::Passes(found->second.wish))
            return {};
        return found->second.errand;
    }

    void Forget(std::uint64_t member)
    {
        std::lock_guard<std::mutex> guard(_lock);
        _entries.erase(member);
        _count.store(static_cast<std::uint32_t>(_entries.size()), std::memory_order_release);
    }

private:
    struct Entry
    {
        CompanyRules::Wish wish;
        CompanyRules::WishNow current;
        Errand errand;
        CompanyRules::Word word = CompanyRules::Word::None;
        bool acted = false;
        bool returning = false;
        std::uint32_t lastTick = 0;
    };

    // Under the lock: the member's entry, made on first use; past PRUNE_AT entries the ones without a tick for
    // PRUNE_MS go first
    Entry& Find(std::uint64_t member)
    {
        auto found = _entries.find(member);
        if (found != _entries.end())
            return found->second;
        if (_entries.size() >= PRUNE_AT)
        {
            std::uint32_t newest = 0;
            for (auto const& [guid, entry] : _entries)
                newest = std::max(newest, entry.lastTick);
            for (auto it = _entries.begin(); it != _entries.end();)
                it = newest - it->second.lastTick >= PRUNE_MS ? _entries.erase(it) : std::next(it);
        }
        Entry& made = _entries[member];
        _count.store(static_cast<std::uint32_t>(_entries.size()), std::memory_order_release);
        return made;
    }

    mutable std::mutex _lock;
    std::unordered_map<std::uint64_t, Entry> _entries;
    std::atomic<std::uint32_t> _count{0};
};
}  // namespace CompanyWishes

#endif
