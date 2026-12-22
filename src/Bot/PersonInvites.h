/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PERSONINVITES_H
#define PLAYERBOTS_PERSONINVITES_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ObjectGuid.h"
#include "QuestGroupRules.h"

// Groups-2 GR18 (plan 3.6, decisions GR.10 and GR.11): a person's invitation of a random bot, held until the bot's
// planner answers it. The world thread notes it (AcceptInvitationAction: the core's invite, or the core's refusal of
// an invitee already in a group of bots) with what the bot's map thread may not read of the person: its level, its
// group's seats, the quests in its log and how well the bot knows it (FriendMgr::Knows). The bot's next plan takes it
// and prices it (CompanyRules::Price, PlannerService's AnswerPersonInvite); one left unanswered past BOUND_MS is
// declined `busy`. One invitation per bot: a newer one replaces it. A bot that logs out leaves its note: the next
// late-check of another bot that finds none for itself drops the notes older than twice the bound (at most one sweep
// per bound), so the table does not stay non-empty. Thread-safe; one atomic load while none is held
class PersonInvites
{
public:
    // How long an invitation waits for the bot's plan (a client's own invitation dialog stays a minute)
    static constexpr uint32_t BOUND_MS = 60 * 1000;

    struct Note
    {
        ObjectGuid inviter;
        uint8_t personLevel = 0;
        std::vector<Planner::QuestGroupRules::Seat> party;  // the person's group as it stands, the person among them
        std::size_t botSeats = 0;                           // the bots in it (CompanyRules::BotSeats)
        uint32_t score = 0;                                 // FriendMgr::Knows(bot, person)
        std::vector<uint32_t> quests;                       // the quests open in the person's log
        bool grouped = false;  // the core refused the invite (the bot is in a group of bots): a take leaves it first
        uint32_t atMs = 0;     // getMSTime when noted (at least 1)
    };

    static PersonInvites& Instance()
    {
        static PersonInvites instance;
        return instance;
    }

    bool Any() const { return _count.load(std::memory_order_acquire) != 0; }

    void Put(uint32_t bot, Note note)
    {
        std::lock_guard<std::mutex> guard(_lock);
        _notes[bot] = std::move(note);
        _count.store(static_cast<uint32_t>(_notes.size()), std::memory_order_release);
    }

    // The bot's invitation, taken out (its plan answers it now)
    std::optional<Note> Take(uint32_t bot)
    {
        if (!Any())
            return std::nullopt;
        std::lock_guard<std::mutex> guard(_lock);
        return TakeLocked(bot);
    }

    // The bot's invitation once it waited BOUND_MS, taken out (declined `busy`)
    std::optional<Note> TakeLate(uint32_t bot, uint32_t nowMs)
    {
        if (!Any())
            return std::nullopt;
        std::lock_guard<std::mutex> guard(_lock);
        auto const found = _notes.find(bot);
        if (found == _notes.end())
        {
            Prune(nowMs);
            return std::nullopt;
        }
        if (nowMs - found->second.atMs < BOUND_MS)
            return std::nullopt;
        return TakeLocked(bot);
    }

private:
    // The notes nobody answered for twice the bound (their bot is gone); the lock is held
    void Prune(uint32_t nowMs)
    {
        if (nowMs - _prunedMs < BOUND_MS)
            return;
        _prunedMs = nowMs;
        for (auto it = _notes.begin(); it != _notes.end();)
            it = nowMs - it->second.atMs >= 2 * BOUND_MS ? _notes.erase(it) : std::next(it);
        _count.store(static_cast<uint32_t>(_notes.size()), std::memory_order_release);
    }

    std::optional<Note> TakeLocked(uint32_t bot)
    {
        auto const found = _notes.find(bot);
        if (found == _notes.end())
            return std::nullopt;
        Note note = std::move(found->second);
        _notes.erase(found);
        _count.store(static_cast<uint32_t>(_notes.size()), std::memory_order_release);
        return note;
    }

    std::atomic<uint32_t> _count{0};
    std::mutex _lock;
    uint32_t _prunedMs = 0;  // when the last sweep ran
    std::unordered_map<uint32_t, Note> _notes;
};

#endif
