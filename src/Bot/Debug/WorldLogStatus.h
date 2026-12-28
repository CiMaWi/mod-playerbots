/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WORLDLOGSTATUS_H
#define _PLAYERBOT_WORLDLOGSTATUS_H

#include <atomic>
#include <cstdint>

class Player;
class Unit;

// The world log's Status rows (an RPG status change and its reason) and the bot-side QuestAbandon row, declared
// Player-free so NewRpgInfo and the RPG actions need not include WorldLog.h. Defined in WorldLogHooks.cpp. WL7: the
// RPG status words and the trip ids.
namespace WorldLog
{
constexpr char const* STATUS_REASON_OTHER = "other";

// A Status row (src the reason, id the new status, amount the old) when the status changed and the world log is on;
// bot null (an RpgInfo of no bot) logs nothing. word: the status core's reason (RpgStatus, a literal); null "other"
void NoteStatus(Player* bot, int32_t oldStatus, int32_t newStatus, char const* word);
// QuestAbandon reasons (the row's src) besides the drop reasons (QuestDropReasonName): the abandon packet with no
// drop word set, a master's drop order, the quest log's cleanup (DropQuestAction)
constexpr char const* QUEST_ABANDON_CLIENT = "client";
constexpr char const* QUEST_ABANDON_MASTER = "master";
constexpr char const* QUEST_ABANDON_CLEANUP = "cleanup";

// A QuestAbandon row with its reason, for a quest the bot drops without the abandon packet (DropQuestAction)
void NoteQuestAbandon(Player* bot, uint32_t questId, char const* reason);

// An ArcTakeoff row: a bot, or a pet for its owner, was ordered onto an arc (MotionMaster::MoveArc). kind: jump or
// run_off (Acore::JumpArc::KindName); asker: who wanted it. What the arc foretells: the time in the air and the damage
// in points. Its ArcLanding row comes from the core's hook, and so do the take-offs of a way over a connection, asker
// "connection", and of a near move, asker "near".
void NoteArcTakeoff(Unit const* unit, char const* kind, char const* asker, uint32_t airMs, uint32_t damage);

// The reason of the abandon packets the bot sends while the scope lives (this thread): the packet's QuestAbandon row
// names it instead of QUEST_ABANDON_CLIENT. Questing WQ38: given the bot and the quest it drops, the scope also takes
// the share of the quest's credits done before the packet (the core clears the quest's counts before its abandon
// hook), for that row's amount
class QuestDropWord
{
public:
    explicit QuestDropWord(char const* reason, Player* bot = nullptr, uint32_t questId = 0);
    ~QuestDropWord();
    QuestDropWord(QuestDropWord const&) = delete;
    QuestDropWord& operator=(QuestDropWord const&) = delete;

private:
    char const* _previous;
    uint32_t _previousQuest;
    int32_t _previousShare;
};

// The words NewRpgInfo::StatusFromString accepts, by NewRpgStatus value (PlayerbotAIConfig.h; NewRpgBaseAction.cpp
// asserts the count)
constexpr int32_t RPG_STATUS_WORD_COUNT = 14;
inline constexpr char const* RPG_STATUS_WORDS[RPG_STATUS_WORD_COUNT] = {
    "idle", "go grind",    "go camp",   "wander random", "wander npc", "do quest", "travel flight",
    "rest", "outdoor pvp", "do gather", "travel",        "errands",    "do fish",  "do join"};

// A decision row's word for an RPG status; "other" outside the enum
inline char const* NewRpgStatusWord(int32_t status)
{
    return status >= 0 && status < RPG_STATUS_WORD_COUNT ? RPG_STATUS_WORDS[status] : STATUS_REASON_OTHER;
}

// Trip ids of one server run, from 1 (0 = no trip; skipped when the count wraps). Any thread: one relaxed increment.
class TripCounter
{
public:
    uint32_t Next()
    {
        uint32_t id = 0;
        while (!id)
            id = _last.fetch_add(1, std::memory_order_relaxed) + 1;

        return id;
    }

private:
    std::atomic<uint32_t> _last{0};
};

inline TripCounter tripCounter;

// The id of a new trip (the status core, RpgStatus::Start): its Travel events' world-log id and its decisions' ref
inline uint32_t NextTripId() { return tripCounter.Next(); }
}  // namespace WorldLog

#endif
