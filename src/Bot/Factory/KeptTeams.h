/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_KEPTTEAMS_H
#define _PLAYERBOT_KEPTTEAMS_H

#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Define.h"
#include "KeptTeamRules.h"
#include "ObjectGuid.h"

class ArenaTeam;

// Main's ladder teams that stay online whole, so that somebody answers a player's arena queue
// (Playerbots.Ladder.KeptTeams of each size, by KeptTeamRules). Their members log in over the bot cap and the trim logs
// as many others out; while kept, no member logs out (PopulationPolicy::LogoutFacts::keptTeam). They take a quarter of
// the bot cap at most, half of it with those a player waits for. While the ladder drains, the kept teams stay as they
// are. World thread
class KeptTeams
{
public:
    static KeptTeams& Instance()
    {
        static KeptTeams instance;
        return instance;
    }

    void Update(uint32 diff);

    bool IsKept(ObjectGuid guid) const { return _members.contains(guid.GetCounter()); }

    // Logs in the offline team nearest to a rating, if it is closer than that, and keeps it for a while; without a
    // rating any offline team. Its id, 0: there is none
    uint32 Bring(uint8 type, std::optional<uint32> rating, uint32 closerThan, std::vector<uint32> const& avoid);

    // Of each size: teams kept, whole free ones, and the share of the checks that found fewer of these than wanted
    std::string StatusText() const;

private:
    struct SizeCount
    {
        uint32 Checks = 0;
        uint32 Short = 0;
        uint32 Whole = 0;
        uint32 Kept = 0;
    };

    KeptTeams() = default;

    static bool IsReady();
    std::vector<KeptTeamRules::Team> TeamsOf(uint8 type) const;
    void Check(uint8 type, uint32 now);
    void Login(ArenaTeam* team);
    void RebuildMembers();

    struct Keep
    {
        uint32 Until = 0;  // Unix time
        bool Brought = false;
    };

    std::unordered_map<uint32, Keep> _kept;  // by team id
    std::unordered_set<uint32> _members;     // low guids of the kept teams' members
    std::unordered_map<uint8, SizeCount> _counts;
    uint32 _timer = 0;
};

#endif
