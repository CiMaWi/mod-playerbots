/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_MATCHMAKER_H
#define _PLAYERBOT_MATCHMAKER_H

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "Define.h"
#include "ObjectGuid.h"

class ArenaTeam;
class ChatHandler;
class Group;
class Player;
struct PvPDifficultyEntry;

// One resident team the pick may draw
struct MatchmakerCandidate
{
    uint32 TeamId = 0;
    uint32 Mmr = 0;
    bool Busy = false;  // a member is offline, in a battleground or its queue, a dungeon or raid, the LFG or a move
    bool Pinned = false;
    bool World = false;  // no ladder team: drawn only when no ladder team can be
};

struct MatchmakerSettings
{
    uint32 MmrWidth = 150;
    uint32 Window = 200;
    uint32 WindowGrowth = 5;  // per second of wait
};

struct MatchmakerPick
{
    int32 Index = -1;      // into the candidates; -1: none could be drawn
    uint32 Window = 0;     // the MMR window drawn from (0: unrated, no window)
    uint32 Eligible = 0;   // candidates inside the window
    bool Widened = false;  // the window doubled: the nearest team is farther than the wait allows
};

// Main (Playerbots.Ladder.Role = 1, DM.6): answers each arena queue of a real player's group, of
// every size, with one resident ladder team, else a team of the world, queued a few seconds later, drawn around the
// group's MMR. The OnAddGroup hook only
// records the request; the pick, the group formation, the queue and the leftovers run in Update on the world thread.
// Nothing is persisted.
// In a living world without it (Playerbots.ArenaTeam.WorldMatchesPerHour), now and then a free world team queues and is
// answered in the same way.
class Matchmaker
{
public:
    static Matchmaker& Instance()
    {
        static Matchmaker instance;
        return instance;
    }

    // Draws one candidate, a ladder team if one can be: never a busy, pinned or recent one (oldest first; when only
    // recent ones are left, all but the newest may be drawn), rated inside an MMR window that grows with the wait (an
    // empty window doubles until it holds a candidate), weighted by 1 / (1 + (distance / MmrWidth)^2); unrated
    // uniformly. roll is in [0, 1). Pure
    static MatchmakerPick Pick(uint32 mmr, bool rated, uint32 waitSeconds,
                               std::vector<MatchmakerCandidate> const& candidates, std::vector<uint32> const& recent,
                               MatchmakerSettings const& settings, float roll);

    // AllBattlegroundScript::OnAddGroup: records a real player's group queue; never touches the queue
    void OnAddGroup(Player* leader, Group* group, uint8 arenaType, bool rated, uint32 matchmakerRating);
    // World thread; returns at once while no request is pending
    void Update(uint32 diff);

    static bool HandleStatusCommand(ChatHandler* handler, char const* args);
    static bool HandleCandidatesCommand(ChatHandler* handler, char const* args);
    // Checks Pick on made-up candidates (no game state)
    static bool HandleSelftestCommand(ChatHandler* handler, char const* args);

private:
    enum class Phase : uint8
    {
        Waiting,  // the delay, or no candidate yet
        Forming,  // the team's group is being formed
        Queued,
        Playing
    };

    struct Incoming
    {
        ObjectGuid Leader;
        std::vector<ObjectGuid> RealMembers;
        uint8 ArenaType = 0;
        bool Rated = false;
        uint32 Mmr = 0;
        bool World = false;  // a world team asks, no player
    };

    // A world team that looks for a match
    struct Challenge
    {
        uint32 TeamId = 0;
        uint8 ArenaType = 0;
        std::vector<ObjectGuid> Members;  // the captain first
        uint32 SinceMs = 0;
        bool Asked = false;  // in the queue, its request pending or playing
    };

    struct Request
    {
        Incoming Source;
        std::string LeaderName;
        uint32 QueuedAtMs = 0;
        uint32 DelayMs = 0;  // from PhaseSinceMs to the next pick
        uint32 PhaseSinceMs = 0;
        Phase Current = Phase::Waiting;
        uint32 Picks = 0;
        uint32 PickSerial = 0;
        uint32 TeamId = 0;
        uint32 BroughtTeamId = 0;  // logs in for this request, no free team being there
        uint32 BroughtAtMs = 0;
        ObjectGuid Captain;
        std::vector<ObjectGuid> Members;
        std::string Note;
    };

    struct PickRecord
    {
        uint32 Serial = 0;
        uint32 At = 0;  // Unix time
        std::string Player;
        uint32 TeamId = 0;
        std::string TeamName;
        bool Rated = false;
        uint32 PlayerMmr = 0;
        uint32 TeamMmr = 0;
        uint32 Window = 0;
        uint32 Eligible = 0;
        uint32 WaitSeconds = 0;
        std::string Outcome;
    };

    // A candidate's team and the members who would play: the captain first if free
    struct CandidateTeam
    {
        ArenaTeam* Team = nullptr;
        std::vector<ObjectGuid> Members;
    };

    Matchmaker() = default;

    static MatchmakerSettings Settings();
    static char const* PhaseName(Phase phase);
    // The bots' teams of a size with their state; reasons (optional) says why a team is busy or pinned
    static MatchmakerPick PickAmong(uint32 mmr, bool rated, uint32 waitSeconds,
                                    std::vector<MatchmakerCandidate> const& candidates,
                                    std::vector<uint32> const& recent, MatchmakerSettings const& settings, float roll,
                                    bool world);
    // bracket (optional): the members' level bracket; ungrouped: only members in no group
    static void BuildCandidates(PvPDifficultyEntry const* bracket, bool ungrouped, uint8 arenaType,
                                std::vector<MatchmakerCandidate>& candidates, std::vector<CandidateTeam>& teams,
                                std::vector<std::string>* reasons);

    void TakeIncoming(uint32 now);
    bool Step(Request& request, uint32 now);
    void TryPick(Request& request, Player* leader, uint32 now);
    // Whether the request waits for an offline team that logs in: none is free, or only one farther away than it
    bool WaitsForLogin(Request& request, Player* leader, std::vector<MatchmakerCandidate> const& candidates,
                       MatchmakerPick const& pick, uint32 now);
    void Release(Request& request, bool dequeue);
    // Takes the members out of the queue, dissolves the group formed for the match and frees the team
    static void ReleaseTeam(uint32 teamId, std::vector<ObjectGuid> const& members, bool dequeue);
    static bool WorldMatchesOn();
    void StartWorldMatch(uint32 now);
    // False when the challenge is over
    bool StepChallenge(Challenge& challenge, uint32 now);
    void SetOutcome(uint32 serial, std::string const& outcome);
    std::vector<uint32> RecentFor(Request const& request) const;

    std::mutex _incomingLock;
    std::vector<Incoming> _incoming;  // guarded by _incomingLock
    std::atomic<bool> _hasIncoming{false};
    // World thread only
    std::vector<Request> _requests;
    std::vector<Challenge> _challenges;
    uint32 _worldTimer = 0;
    std::unordered_map<ObjectGuid, std::vector<uint32>> _recent;  // per real player, oldest first
    std::deque<PickRecord> _picks;
    uint32 _pickSerial = 0;
    uint32 _checkTimer = 0;
};

#endif
