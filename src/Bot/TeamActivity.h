/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TEAMACTIVITY_H
#define _PLAYERBOT_TEAMACTIVITY_H

#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "Define.h"
#include "TeamActivityRules.h"

class ArenaTeam;
class Player;

// The one place that knows whether an arena team is free: the matchmaker reserves teams, the ladder moves claim them,
// real players' contacts pin them; whoever wants a team asks here first. In memory only. World thread, except
// IsQueueBlocked (bot AI, map threads)
class TeamActivity
{
public:
    using State = TeamActivityRules::State;
    using Use = TeamActivityRules::Use;

    static TeamActivity& Instance()
    {
        static TeamActivity instance;
        return instance;
    }

    // What the team does now; reason (optional) says it in words
    State StateOf(ArenaTeam* team, std::string* reason = nullptr) const;
    // Whether the team may be taken for a use, else why not
    bool MayTake(ArenaTeam* team, Use use, std::string* reason = nullptr) const;

    // The matchmaker: from its pick until the match is over or the team left the queue. False when a move holds it
    bool Reserve(uint32 teamId);
    void Unreserve(uint32 teamId);
    // The ladder: from the order until the team is hosted again. False when the matchmaker holds it
    bool StartMove(uint32 teamId);
    void EndMove(uint32 teamId);
    bool IsMoving(uint32 teamId) const;

    // The teams that stay online whole (KeptTeams): their members do not queue on their own, so the team stays free
    void SetKept(std::unordered_set<uint32> teamIds);

    // Map threads: a member of a claimed or kept team does not queue on its own, nor any arena team member while
    // drained
    bool IsQueueBlocked(Player* bot) const;
    void SetDraining(bool draining) { _draining.store(draining, std::memory_order_relaxed); }
    bool IsDraining() const { return _draining.load(std::memory_order_relaxed); }

    // AcquaintanceMgr's event drain: a real player whispered, talked in a party, traded, dueled or grouped with the
    // bot. Pins the bot's team for Playerbots.Ladder.ContactMinutes
    void NoteContact(uint32 botLowGuid, uint32 now);
    // A member is with a real player now (group, battleground or arena, duel, trade), had a direct contact with one
    // within Playerbots.Ladder.ContactMinutes, or a GM pinned the team. A pinned team never departs
    bool IsPinned(ArenaTeam* team, std::string* reason = nullptr) const;
    // A GM's pin until a Unix time; 0 removes it
    void Pin(uint32 teamId, uint32 until);
    // Contacts still counting
    uint32 ContactCount();

    // What the player does with a real one now, the live part of the pin (group, duel, trade, battleground); null:
    // nothing
    static char const* WithRealPlayer(Player* player);

    // World thread: why an online member could not queue for an arena now; null: it could
    static char const* MemberBusyReason(Player* member);
    // Invited from a queue (STATUS_WAIT_JOIN)
    static bool HasBattlegroundInvite(Player* player);
    // The core's leave-queue path for every queue the player is in but not invited from; reason goes into the log line
    static void LeaveBattlegroundQueues(Player* player, char const* reason);

private:
    TeamActivity() = default;

    TeamActivityRules::Facts FactsOf(ArenaTeam* team) const;
    std::string Describe(ArenaTeam* team, State state) const;
    bool Take(uint32 teamId, TeamActivityRules::Claims::Kind kind);
    void Release(uint32 teamId, TeamActivityRules::Claims::Kind kind);
    bool Holds(uint32 teamId, TeamActivityRules::Claims::Kind kind) const;
    void Prune(uint32 now);

    mutable std::mutex _lock;
    TeamActivityRules::Claims _claims;  // guarded by _lock
    std::atomic<bool> _anyClaim{false};
    std::unordered_set<uint32> _kept;  // guarded by _lock
    std::atomic<bool> _anyKept{false};
    std::atomic<bool> _draining{false};
    // Bots a real player had a direct contact with (low guid, Unix time) and GM pins (team id, end time)
    std::unordered_map<uint32, uint32> _contacts;
    std::unordered_map<uint32, uint32> _gmPins;
};

#endif
