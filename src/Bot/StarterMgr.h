/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_STARTERMGR_H
#define PLAYERBOTS_STARTERMGR_H

#include <atomic>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "CompanyWishes.h"
#include "Define.h"
#include "ObjectGuid.h"
#include "StarterInbox.h"
#include "StarterRules.h"

class Player;

// Conversation starters (living-conversation LC28a): an event of a bot reaches StarterRules where a real player
// perceives the bot or shares its group. The real players online are a short list kept at login and logout, so no
// bot is scanned; with none online an event costs one atomic load. Offered starters are a world-log row `Starter` and
// an entry in the listener's bounded queue (StarterInbox; read by the chat module, groups-2 GR21 = LC28b's module
// part); a dropped one is a `StarterDrop` row with its reason. Thread-safe: events come from the map threads, the list
// changes on the world thread. Lock order: _lock, then the inbox's; a reader takes only one of them at a time.
class StarterMgr
{
public:
    static StarterMgr& Instance()
    {
        static StarterMgr instance;
        return instance;
    }

    void OnLogin(Player* player);
    void OnLogout(Player* player);
    // An event of a starter type (EventTypes.h), source, id and amount as the event row has them; a first visit comes
    // as EventType::Visit
    void OnEvent(Player* bot, EventLog::EventType type, std::string_view source, uint32 id, int64 amount);
    // Groups-2 GR16, the bot's map thread: a company member says its wish (Kind::Wish) or the group's choice
    // (Kind::Suggest) at its wish's say (CompanyRules::Step); its party's person hears it. what: the wish's kind word
    void OnWish(Player* bot, StarterRules::Kind kind, std::string_view what = {});
    // Groups-3 GC13: the rows of one step of a bot's wish (`decision company wish` at a say, `wish_state` at a change),
    // and at a say its starter (OnWish: Suggest for a group's choice, else Wish). `group`: the company's or party's.
    // The bot's map thread, or the world thread between map updates
    static void OnWishStep(Player* bot, uint32 group, CompanyWishes::Ticked const& step);
    // Groups-2 GR18, the world thread: a random bot answers a person's invitation (Kind::Answer), whispered to that
    // person wherever it stands. reply: the reply word of its `decision company invite` row
    void OnAnswer(Player* bot, Player* person, std::string_view reply = {});
    // Groups-2 GR19b, the world thread: a bot's assembly asks a person to take a seat (Kind::Ask), whispered to it,
    // yelled at the earshot step, said once in guild chat at the guild step (WGU6e)
    void OnAsk(Player* bot, Player* person, StarterRules::Scope where, std::string_view detail = {});
    // Any thread: a real player is online (one atomic load)
    bool Online() const { return _online.load(std::memory_order_acquire) != 0; }
    // A copy of the starters offered to one real player, oldest first
    std::vector<StarterRules::Entry> Queued(ObjectGuid listener) const;
    // Groups-2 GR21, any thread: the starters offered to one real player after the reader's mark (Entry::Seq)
    std::vector<StarterRules::Entry> Since(ObjectGuid listener, uint64 afterSeq) const;
    // Any thread: a reader has taken starters (Since) since the server started, so a starter is worded for its player
    bool HasReader() const { return _read.load(std::memory_order_relaxed); }
    // Groups-2 GR21, any thread: a copy of the real players online (a short list)
    std::vector<ObjectGuid> Listeners() const;

private:
    StarterMgr() = default;

    // One starter of a row: who hears it, the decision, the book, the queue and the rows
    // `to`: the one listener of a whisper (else a party member, or the first that perceives the bot)
    void Offer(Player* bot, StarterRules::Row const& row, StarterRules::Facts const& facts, Player* to = nullptr,
               StarterRules::Scope toScope = StarterRules::Scope::Whisper, std::string_view detail = {});

    std::atomic<uint32> _online{0};
    mutable std::atomic<bool> _read{false};
    mutable std::mutex _lock;
    std::vector<ObjectGuid> _listeners;
    StarterRules::Book _book;
    StarterRules::Inbox _inbox;
};

#endif
