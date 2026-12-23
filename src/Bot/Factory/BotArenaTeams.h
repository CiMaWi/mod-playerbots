/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BOTARENATEAMS_H
#define _PLAYERBOT_BOTARENATEAMS_H

#include <string>
#include <unordered_map>
#include <vector>

#include "Define.h"
#include "ObjectGuid.h"
#include "PartnerRules.h"
#include "SharedDefines.h"

class ArenaTeam;
class Battleground;
class Player;

// playerbots_arena_team.purpose
enum class ArenaTeamPurpose : uint8
{
    None = 0,    // not the bots' own (no row)
    Ladder = 1,  // rotates between main and the arena servers, answers the players' queues (LadderTeams)
    World = 2    // lives in a world, changes members after losses (ArenaTeamFormation)
};

// The bots' own arena teams: what each is for, and what the partner rule knows of a bot, online or not (its spec, its
// losses in its team). Kept in playerbots_arena_team and playerbots_bot_arena. World thread only.
class BotArenaTeams
{
public:
    static BotArenaTeams& Instance()
    {
        static BotArenaTeams instance;
        return instance;
    }

    // Startup, with every arena team in memory (before LadderMgr drops the ones not hosted here). The first start with
    // an empty table gives each bot team its purpose from its shape. Once
    void Load();

    ArenaTeamPurpose PurposeOf(uint32 teamId) const;
    void SetPurpose(ArenaTeam const* team, ArenaTeamPurpose purpose);
    void Forget(uint32 teamId);
    void ForgetAll();
    // Drops the rows of teams that no longer exist (neither in memory nor away or moving), ends teams without a member
    // and gives those whose captain is gone another one. Nothing on an arena server, which does not host every team
    void Sweep();

    static char const* PurposeName(ArenaTeamPurpose purpose);
    // Teams of a purpose, those away on another server included
    uint32 Count(uint8 type, ArenaTeamPurpose purpose) const;
    // Those in memory, by id
    std::vector<ArenaTeam*> InMemory(uint8 type, ArenaTeamPurpose purpose) const;
    // How many teams of a purpose this server wants
    static uint32 Wanted(uint8 type, ArenaTeamPurpose purpose);
    // The share of the teams in memory of the same type and purpose with a lower rating, 0 .. 1
    float Percentile(ArenaTeam const* team) const;

    // Reads an online bot's spec and stores it when it changed
    void NoteSpec(Player* bot);
    // The same for every online member of the teams of a purpose
    void NoteSpecs(uint8 type, ArenaTeamPurpose purpose);
    // The stored spec, "class/spec" as the match records name it, or the class while none is stored
    std::string SpecOf(ObjectGuid guid) const;
    std::vector<std::string> SpecsOf(ArenaTeam* team) const;
    PartnerRules::Partner PartnerOf(ObjectGuid guid) const;
    PartnerRules::Team TeamOf(ArenaTeam* team, float percentile) const;
    // The teams of a type and purpose as they stand
    PartnerRules::Field FieldOf(uint8 type, ArenaTeamPurpose purpose) const;
    static PartnerRules::Settings Settings();

    // In no arena team of any size
    static bool IsTeamless(ObjectGuid guid);

    // A bot joined: its losses in the team start at 0
    void OnJoined(ObjectGuid guid, uint32 teamId);
    // World thread (ArenaMatchEndOperation): a rated match's bots, with their team and whether it won
    struct MatchPlayer
    {
        ObjectGuid Guid;
        uint32 TeamId = 0;
        bool Won = false;
    };
    void OnMatchEnd(std::vector<MatchPlayer> const& players);
    // Map thread (OnBattlegroundEnd): queues OnMatchEnd for a rated arena with a winner
    static void QueueMatchEnd(Battleground* bg, TeamId winner);
    uint32 LossStreak(ObjectGuid guid, uint32 teamId) const;
    uint32 Losses(ObjectGuid guid, uint32 teamId) const;

    // Takes a bot out of its team. A leaving captain hands the team over first (an online member, then the shortest
    // loss streak, then random); the last member's leave ends the team. The team is gone when this returns false
    bool RemoveMember(ArenaTeam* team, ObjectGuid guid);

private:
    struct TeamRow
    {
        uint8 Type = 0;
        ArenaTeamPurpose Purpose = ArenaTeamPurpose::None;
    };

    BotArenaTeams() = default;

    void FillFromShapes();
    void Save(uint32 teamId, TeamRow const& row) const;
    void End(ArenaTeam* team);
    static ObjectGuid Successor(ArenaTeam* team, ObjectGuid leaver);

    std::unordered_map<uint32, TeamRow> _teams;
    bool _loaded = false;
};

#endif
