/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FRIENDMGR_H
#define _PLAYERBOT_FRIENDMGR_H

#include <memory>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Define.h"
#include "FriendRules.h"

class ChatHandler;
class Group;

// The friendship store of random bots (groups and guilds WS11a, WS.14; rules FriendRules.h): `playerbots_friendship`,
// beside AcquaintanceMgr, which keeps real players' acquaintances with bots (never a bot pair). World thread only: all
// rows are loaded with one query at startup; changed pairs are written and erased pairs deleted in one asynchronous
// transaction every FlushSeconds. What feeds it: time in the same group (one pass over the groups at the acquaintance
// sampler's cadence, the cost per group and its bot pairs) and a purpose finished together (`done`, GroupPurposeMgr);
// and once per pair, who knew whom before they joined (Befriend).
// The stored state changes hands only in Load, Flush, an erase and the console's set. WS11b: a copy for other threads,
// Friends::View(), is published at Load, at a flush when the book changed since the last publish (also an erase
// alone) and at the console's set; between flushes it lags the book by up to FlushSeconds.
class FriendMgr
{
public:
    static FriendMgr& Instance()
    {
        static FriendMgr instance;
        return instance;
    }

    // World thread, startup: one synchronous query for all rows; expired or malformed rows are deleted at the first
    // flush
    void Load();
    // World thread, once per world tick: the group pass at its cadence, the flush every FlushSeconds
    void Update(uint32 diff);
    // World thread, server shutdown: queues the last flush behind the earlier ones
    void Shutdown();
    // World thread. A deleted bot (BotStores): drops its pairs from memory, so no flush writes them back
    void ForgetBot(uint32 bot);
    // World thread. A purpose of the group ended `done`: every pair of its random bots (offline members too) gets the
    // goal's points. Called before the group is released
    void AddGoal(uint32 groupId);
    // World thread. Two bots of a circle that is no rivalry (Population's draw): friends from before they set out, at
    // twice the friend score, met now. From then on the pair fades and counts to the cap as any other
    void Befriend(uint32 a, uint32 b);

    // Readers, world thread only. The bot's pairs that have not faded out, (partner, effective score), strongest first
    std::vector<std::pair<uint32, uint32>> FriendsOf(uint32 bot) const;
    // How well the bot knows the other, 0 = unknown: the friendship store's effective score when the other is a random
    // bot, else the acquaintance store's score of the other (a real player) with the bot. The two scales differ: a
    // caller compares with its store's threshold (Playerbots.Friends.FriendScore for bots)
    static uint32 Knows(uint32 bot, uint32 other);

    // .playerbots friends [<bot>]: the store's counters, or the bot's pairs and then its view's line
    static bool HandleListCommand(ChatHandler* handler, char const* args);
    // .playerbots friends set <bot> <bot> <minutes> (GM): the pair's grouped minutes, met now; 0 erases it
    static bool HandleSetCommand(ChatHandler* handler, char const* args);
    // .playerbots friends check <bot> pairs=N seconds=S goals=G: a FIXTURE check, seconds within one sample interval
    static bool HandleCheckCommand(ChatHandler* handler, char const* args);

private:
    FriendMgr() = default;

    static FriendRules::Tuning TuningNow();
    void Sample(uint32 diff);
    void MeetGroup(Group* group, uint32 now, uint32 seconds, FriendRules::Tuning const& tuning);
    // Takes the book's changes into the dirty and delete lists
    void Apply(FriendRules::Changes& changes);
    void Flush();
    // The book's view for other threads (PerfMonitor `Friends view`, O(all pairs))
    void PublishView();

    FriendRules::Book _book;
    FriendRules::Changes _changes;
    std::unordered_set<uint64> _dirty;
    std::unordered_set<uint64> _deletes;
    uint32 _flushElapsed = 0;
    uint32 _groupElapsed = 0;
    // Scratch of one pass, empty between ticks (no Group* is kept)
    std::vector<Group*> _groups;
    std::unordered_set<Group*> _seen;
    std::vector<uint32> _members;
    uint64 _rowsWritten = 0;
    uint64 _rowsDeleted = 0;
    uint64 _passes = 0;
    uint32 _lastPassMicroseconds = 0;
    uint32 _lastPassGroups = 0;
    // The book changed since the last view was published
    bool _viewStale = false;
    uint64 _viewSequence = 0;
};

namespace Friends
{
// Any thread (WS11b): the friend view the world thread published last; never null (empty before Load). A reader
// keeps its copy alive and applies Playerbots.Friends.FriendScore itself
std::shared_ptr<FriendRules::FriendView const> View();
}  // namespace Friends

#endif
