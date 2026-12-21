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

#include "Define.h"
#include "ObjectGuid.h"
#include "StarterRules.h"

class Player;

// Conversation starters (living-conversation LC28a): an event of a bot reaches StarterRules where a real player
// perceives the bot or shares its group. The real players online are a short list kept at login and logout, so no
// bot is scanned; with none online an event costs one atomic load. Offered starters are a world-log row `Starter` and
// an entry in the listener's bounded queue (read by the chat module from LC28b on); a dropped one is a `StarterDrop`
// row with its reason. Thread-safe: events come from the map threads, the list changes on the world thread.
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
    // (Kind::Suggest) at its wish's say (CompanyRules::Step); its party's person hears it
    void OnWish(Player* bot, StarterRules::Kind kind);
    // Groups-2 GR18, the world thread: a random bot answers a person's invitation (Kind::Answer), whispered to that
    // person wherever it stands
    void OnAnswer(Player* bot, Player* person);
    // Groups-2 GR19b, the world thread: a bot's assembly asks a person to take a seat (Kind::Ask), whispered to it,
    // yelled at the earshot step
    void OnAsk(Player* bot, Player* person, bool yell);
    // Any thread: a real player is online (one atomic load)
    bool Online() const { return _online.load(std::memory_order_acquire) != 0; }
    // A copy of the starters offered to one real player, oldest first
    std::vector<StarterRules::Entry> Queued(ObjectGuid listener) const;

private:
    StarterMgr() = default;

    // One starter of a row: who hears it, the decision, the book, the queue and the rows
    // `to`: the one listener of a whisper (else a party member, or the first that perceives the bot)
    void Offer(Player* bot, StarterRules::Row const& row, StarterRules::Facts const& facts, Player* to = nullptr,
               StarterRules::Scope toScope = StarterRules::Scope::Whisper);

    std::atomic<uint32> _online{0};
    mutable std::mutex _lock;
    std::vector<ObjectGuid> _listeners;
    StarterRules::Book _book;
    std::unordered_map<ObjectGuid::LowType, StarterRules::Queue> _queues;
};

#endif
