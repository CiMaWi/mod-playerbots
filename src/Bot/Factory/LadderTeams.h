/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LADDERTEAMS_H
#define _PLAYERBOT_LADDERTEAMS_H

#include <array>
#include <cstddef>
#include <string>
#include <vector>

#include "AsyncCallbackProcessor.h"
#include "DatabaseEnvFwd.h"
#include "Define.h"
#include "ObjectGuid.h"
#include "PartnerRules.h"

class ArenaTeam;
class ChatHandler;
class Player;

// Main's ladder teams (Playerbots.Ladder.Role = 1, Playerbots.Ladder.Teams2v2/3v3/5v5): keeps the wanted number of
// teams of each size, away ones included, each of exactly the size's members, all random bots at the level cap in no
// other arena team. Every 30 s teams short of a member are refilled first, then new ones founded, the partners by
// PartnerRules. A ladder team keeps its members: only a player's invite or a deleted bot opens a place. World thread
class LadderTeams
{
public:
    static LadderTeams& Instance()
    {
        static LadderTeams instance;
        return instance;
    }

    // The main role with teams wanted
    static bool IsOn();

    void Update(uint32 diff);

    // True while a team is missing or short: the world's teams leave such a free bot to the ladder
    bool Wants(Player* bot) const;

    static std::string CountsText();

    // .playerbots ladder pool status|build
    static bool HandleStatusCommand(ChatHandler* handler, char const* args);
    static bool HandleBuildCommand(ChatHandler* handler, char const* args);

private:
    struct FreeBot
    {
        ObjectGuid Guid;
        bool Online = false;
    };

    // The free bots of one faction, in step with each other
    struct Pool
    {
        std::vector<FreeBot> Bots;
        std::vector<PartnerRules::Partner> Partners;
        std::vector<bool> Taken;
    };

    LadderTeams() = default;

    static bool IsShort();
    static std::vector<ArenaTeam*> ShortTeams();
    static bool IsFree(ObjectGuid guid);
    static Player* FindFounder(uint8 type);
    void Query();
    void OnCandidates(QueryResult result);
    // Fills a team up to its size, the online bots first (the matchmaker draws only teams that are online). relaxed:
    // any skill and any line-up, when nobody has fitted for some checks
    static std::vector<ObjectGuid> Fill(PartnerRules::Team& team, Pool& pool, PartnerRules::Field const& field,
                                        bool relaxed);
    // One pass over the teams short of a member; relaxed: only those of a size and faction whose rules found nobody for
    // some checks
    uint32 Refill(std::array<Pool, 2>& pools, bool relaxed);
    bool Found(std::size_t size, std::size_t faction, Pool& pool, bool relaxed);
    // What a try by the rules came to, where there were bots to choose from
    void NoteTry(std::size_t size, std::size_t faction, bool fits);
    bool MayRelax(std::size_t size, std::size_t faction) const;

    QueryCallbackProcessor _queries;
    bool _pending = false;
    bool _short = true;  // read at the first check
    uint32 _timer = 0;
    uint32 _founded = 0;
    uint32 _refilled = 0;
    struct Tries
    {
        bool Failed = false;
        bool Fits = false;
        uint32 Stuck = 0;  // checks in which free bots were there and none fitted, since the last that did
    };
    std::array<std::array<Tries, 2>, 3> _tries{};  // by size and faction
    std::string _note = "not checked yet";
};

#endif
