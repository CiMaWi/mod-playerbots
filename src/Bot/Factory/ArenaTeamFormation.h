/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ARENATEAMFORMATION_H
#define _PLAYERBOT_ARENATEAMFORMATION_H

#include <ctime>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Define.h"
#include "ObjectGuid.h"
#include "PartnerRules.h"

class ArenaTeam;
class ChatHandler;
class Player;

// The world's bot arena teams (BotArenaTeams' purpose World, Playerbots.ArenaTeam.*), formed by the partner score of
// PartnerRules.h: a roster may hold more members than the team size, each queue takes a random set of it, after a loss
// the member with the longest loss streak may leave, and teams short of members recruit bots without a team. Teams low
// on the ladder are forgiving (rare leaves, wide skill tolerance), teams at the top strict. Every membership change
// runs on the world thread (the periodic pass, or the login assignment operation).
// Also the owner of the line-up strengths learned from fast test matches (comp-strength.json, CompStrength.h), which
// the ladder teams (LadderTeams) use too. Without the file class synergy alone speaks.
class ArenaTeamFormation
{
public:
    static ArenaTeamFormation& Instance()
    {
        static ArenaTeamFormation instance;
        return instance;
    }

    // Formation.Enable on, bot arena teams not being deleted
    static bool IsActive();
    // Most members a bot team of this type holds (the core allows type * 2)
    static uint32 MaxRoster(uint32 type);
    // Fewest members the pass keeps (never below the team size): fewer recruit, more may lose one
    static uint32 MinRoster(uint32 type);

    // World thread, every tick: the pass runs every UpdateSeconds
    void Update(uint32 diff);

    // World thread (login assignment, a leaver): adds the bot to the best-fitting candidate team other than
    // excludedTeamId and the team it left last; true when it joined one
    bool JoinBestTeam(Player* bot, std::vector<ArenaTeam*> const& candidates, uint32 excludedTeamId);
    // World thread: a world team lost a rated match: one of its members may leave at the next pass
    void NoteLoss(uint32 teamId);
    // World thread: a new team the bot founded (log)
    void OnFounded(Player* bot, ArenaTeam const* team);

    // Captain (map thread, read only): the standing group should get a fresh random pair before this queue
    bool ShouldRepick(Player* captain, ArenaTeam const* team) const;
    // The group formed for the team's next match has not played yet (any thread)
    bool IsPairFresh(uint32 teamId, uint32 teamSeasonGames) const;
    // World thread (ArenaGroupFormationOperation): a pair was formed for the next match
    void OnPairFormed(uint32 teamId, uint32 teamSeasonGames);

    // .playerbots arena teams: every bot team with its roster (never a skill value)
    static bool HandleTeamsCommand(ChatHandler* handler, char const* args);
    // .playerbots arena comps [reload | on | off | selftest | teams]: the line-up strengths and the bot teams' line-ups
    static bool HandleCompsCommand(ChatHandler* handler, char const* args);

    // CompLearning.Enable on, and strengths loaded that hold for this server's level cap
    bool CompStrengthOn() const;
    // Those of a team size, nullptr without them; valid until the next Update
    CompStrength::SizeTable const* StrengthsOf(uint32 size) const;

private:
    ArenaTeamFormation() = default;

    struct Candidate
    {
        ObjectGuid Guid;
        PartnerRules::Partner Partner;
        // The team the bot left last: it does not recruit the bot back
        uint32 LeftTeamId = 0;
        bool Taken = false;
    };

    void RunPass();
    void TryLeave(ArenaTeam* team, time_t now);
    void Recruit(ArenaTeam* team, std::vector<Candidate>& pool, uint32& joinsLeft, time_t now, uint32 target);
    bool WantsRecruitAboveMin(ArenaTeam const* team, time_t now) const;
    void BuildPool(std::vector<Candidate>& pool) const;
    void OnJoined(Player* bot, ArenaTeam* team, time_t now);
    float LadderPercentile(uint32 teamId) const;
    // The team the bot left last, or 0
    uint32 LeftTeamOf(ObjectGuid guid) const;

    // World thread: reads the line-up strengths (CompLearning.File); a failed read keeps the previous ones
    bool LoadComps(std::string& message);
    // World thread: reads the file again when its modification time differs from the last read's
    void ReloadChangedComps();
    static std::string CompsPath();
    // One line per arena type and purpose: teams, different line-ups, the most common ones
    std::vector<std::string> LineUpLines() const;

    uint32 _timer = 0;
    uint32 _pass = 0;
    uint32 _leaves = 0;
    uint32 _joins = 0;
    // World teams that lost a match since the last pass
    std::unordered_set<uint32> _lost;
    // guid -> the team the bot left last (world thread). The bot never joins that team again, only others, until it
    // leaves another one. In memory only: a restart forgets it.
    std::unordered_map<ObjectGuid::LowType, uint32> _leftTeam;
    std::unordered_map<uint32, time_t> _teamChangedAt;
    std::unordered_map<uint32, float> _percentiles;
    // team id -> the team's season games when the pair for its next match was formed (written on the world thread,
    // read by captains on map threads)
    std::unordered_map<uint32, uint32> _pairFormedAtGames;
    mutable std::mutex _pairLock;

    std::shared_ptr<CompStrength::Table const> _comps;
    std::string _compsSource;
    bool _compsTried = false;
    uint32 _compsCheckTimer = 0;
    // The path and modification time (file clock ticks) of the last read; an empty path when the file was missing
    std::string _compsStampPath;
    int64 _compsStamp = 0;
};

#endif
