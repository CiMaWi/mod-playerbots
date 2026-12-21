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
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

#include "CompanyRules.h"

// Groups-2 GR16 (GR.9, plan 3.5): each company member's wish in the game. The member's map thread notes the wish its
// plan gives (NotePlan) and steps it at its planner ticks (Tick, CompanyRules::Step); the person's word comes from the
// world thread (the bridge rows wish_hold and wish_go, the test player's `wish` verb: Answer). Keyed by the member's
// guid, no game types. A wish belongs to its company (the member's group): another group's entry starts fresh and
// passes no gate, so a member whose company ended keeps an inert entry until a wish leave forgets it (Forget) or,
// past PRUNE_AT entries, PRUNE_MS without a tick prunes it. One atomic load while no member has an entry; O(1) under
// the mutex otherwise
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
    // the going own need still runs (kept in the plan or the running goal: the wish then stays itself). `group`: the
    // member's company's group
    void NotePlan(std::uint64_t member, std::uint32_t group, CompanyRules::WishNow const& now, Errand errand,
                  bool needRuns)
    {
        std::lock_guard<std::mutex> guard(_lock);
        Entry& entry = Find(member, group);
        bool const keeps = needRuns && entry.wish.state == CompanyRules::WishState::Going &&
                           CompanyRules::ClassOf(entry.wish.kind) == CompanyRules::WishClass::OwnNeed;
        if (keeps)
            return;
        entry.current = now;
        entry.currentErrand = now.kind != CompanyRules::WishKind::None ? std::move(errand) : Errand{};
    }

    // The member's map thread, each planner tick of a company member: one step of its wish. `back`: the member stands
    // within BACK_YARDS of its person. A going own need whose plan no longer gives it (the errand is done) is on its
    // way back: it stays itself until the member is back, then ends done; the plan's own wish is kept meanwhile and
    // arises after it. The option behind the wish is the plan's while the plan gives the same wish (an errand bundle
    // goes on from the repair to the sale); another top of the plan leaves the going option its own
    Ticked Tick(std::uint64_t member, std::uint32_t group, std::uint32_t now, bool back,
                CompanyRules::Clocks const& clocks)
    {
        std::lock_guard<std::mutex> guard(_lock);
        Entry& entry = Find(member, group);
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
        if (out.wish.state != CompanyRules::WishState::Going)
            entry.returning = false;
        if (CompanyRules::Detail::Same(out.wish, entry.current))
            entry.errand = entry.currentErrand;
        // A wish that ended done (its act, a dismissal) was the last plan's: only a new plan gives it again
        if (out.wish.state == CompanyRules::WishState::Done && entry.wish.state != CompanyRules::WishState::Done &&
            CompanyRules::Detail::Same(out.wish, entry.current))
            entry.current = {};
        Ticked ticked{entry.wish.state, out.wish, out.say, entry.errand};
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

    // Groups-2 GR20: the member's wish as the bridge tells it (its record, and the reason of the option behind it);
    // none without an entry. Any thread
    struct Told
    {
        CompanyRules::Wish wish;
        std::string reason;
    };
    std::optional<Told> TellOf(std::uint64_t member) const
    {
        if (!Any())
            return std::nullopt;
        std::lock_guard<std::mutex> guard(_lock);
        auto const found = _entries.find(member);
        if (found == _entries.end())
            return std::nullopt;
        return Told{found->second.wish, found->second.errand.reason};
    }

    bool Open(std::uint64_t member) const
    {
        if (!Any())
            return false;
        std::lock_guard<std::mutex> guard(_lock);
        auto const found = _entries.find(member);
        return found != _entries.end() && CompanyRules::Detail::Open(found->second.wish.state);
    }

    // The member's map thread at its plan's submit: the own need whose wish is going (CompanyRules::Passes) in this
    // company (`group`); none outside it
    Errand Going(std::uint64_t member, std::uint32_t group) const
    {
        if (!Any())
            return {};
        std::lock_guard<std::mutex> guard(_lock);
        auto const found = _entries.find(member);
        if (found == _entries.end() || found->second.group != group || !CompanyRules::Passes(found->second.wish))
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
        CompanyRules::WishNow current;  // the wish the member's last plan gave
        Errand currentErrand;           // the option behind it
        Errand errand;                  // the option behind `wish`
        std::uint32_t group = 0;        // the company's group
        CompanyRules::Word word = CompanyRules::Word::None;
        bool acted = false;
        bool returning = false;
        std::uint32_t lastTick = 0;
    };

    // Under the lock: the member's entry in this company, made on first use and made again for another group; past
    // PRUNE_AT entries the ones without a tick for PRUNE_MS go first
    Entry& Find(std::uint64_t member, std::uint32_t group)
    {
        auto found = _entries.find(member);
        if (found != _entries.end())
        {
            if (found->second.group != group)
            {
                found->second = Entry{};
                found->second.group = group;
            }
            return found->second;
        }
        if (_entries.size() >= PRUNE_AT)
        {
            std::uint32_t newest = 0;
            for (auto const& [guid, entry] : _entries)
                newest = std::max(newest, entry.lastTick);
            for (auto it = _entries.begin(); it != _entries.end();)
                it = newest - it->second.lastTick >= PRUNE_MS ? _entries.erase(it) : std::next(it);
        }
        Entry& made = _entries[member];
        made.group = group;
        _count.store(static_cast<std::uint32_t>(_entries.size()), std::memory_order_release);
        return made;
    }

    mutable std::mutex _lock;
    std::unordered_map<std::uint64_t, Entry> _entries;
    std::atomic<std::uint32_t> _count{0};
};
}  // namespace CompanyWishes

#endif
