/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPTESTARENAJOB_H
#define _PLAYERBOT_PVPTESTARENAJOB_H

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "BgStartState.h"
#include "Common.h"
#include "ObjectGuid.h"
#include "PvpTestRecord.h"
#include "PvpTestSettings.h"
#include "PvpTestUtil.h"
#include "SharedDefines.h"

class Battleground;

// loadouts WLO3b: the battlegrounds the harness forces (map=ws|ab|ey|av|ic|sa, test only; never drawn by map=random).
// The match goes by the arena's recipe, with the battleground's own template and queue and no arena type.
struct ForcedGround
{
    char const* Key;
    BattlegroundTypeId Type;
    size_t Roster;  // of a full side
};

constexpr std::array<ForcedGround, 6> ForcedGrounds = {{{"ws", BATTLEGROUND_WS, 10},
                                                        {"ab", BATTLEGROUND_AB, 15},
                                                        {"ey", BATTLEGROUND_EY, 15},
                                                        {"av", BATTLEGROUND_AV, 40},
                                                        {"ic", BATTLEGROUND_IC, 40},
                                                        {"sa", BATTLEGROUND_SA, 15}}};

bool IsForcedGround(BattlegroundTypeId type);
// nullptr: the key names no battleground of the harness
ForcedGround const* FindForcedGround(std::string const& key);

// What a forced arena match is asked for; the arena type stays a parameter so 3v3 and 5v5 can follow
struct PvpTestArenaParams
{
    std::string SideA;
    std::string SideB;
    uint8 ArenaType = 2;
    PvpTestLevels Levels;  // level=; not given: the level cap
    // BATTLEGROUND_AA: the map is drawn from the seed
    BattlegroundTypeId Map = BATTLEGROUND_AA;
    bool Rated = false;
    uint32 Seed = 0;
    // The record's identity: set by the manager; a single arena command has no plan and index 0
    std::string MatchId;
    std::string PlanId;
    uint32 PlanIndex = 0;
    // What is forced on each side for this match only (PvpTestSettings.h), and the comp the plan drew each side for
    // ("class/spec" per slot, empty when no comp was asked); both end up in the record
    PvpTestSidesSettings Settings;
    std::vector<std::string> CompA;
    std::vector<std::string> CompB;
    // battlegrounds VB11a: how each side of a battleground plays (SidePlan::Order), unset = by the side plan as it is
    std::optional<std::string> PlanA;
    std::optional<std::string> PlanB;
    std::optional<uint8> OldStyle;  // the old play's strategy, both sides, in place of the match's draw
    // test bench VT15b: the state the match is put into when its gates open, unset = the start as it is
    std::optional<BgStart::State> Start;
    // G0e: trace=1: the match keeps its match trace, and the bots leave a natural trace (when that tracer is on and
    // Playerbots.Natural.Trace.SampleEvery chooses the match)
    bool Trace = false;
    // G0j-b: copyA= / copyB=: the side's bots play as lab copies of this template (LabCopyMgr; its guid, 0 = none),
    // pinned at the gather and unpinned at the tear-down
    uint32 CopyA = 0;
    uint32 CopyB = 0;
};

// One forced arena match between two bot sides, ticked from the world thread. Stages: Resolve (in the command) ->
// Gather -> Start -> Monitor -> TearDown -> Done. Holds no Player* or Battleground* across ticks.
// The stage pattern is adapted from mod-dungeon-clear's DcTestRunJob; the gather and group steps from
// BGJoinAction::gatherArenaTeam (BattleGroundJoinAction.cpp).
class PvpTestArenaJob
{
public:
    enum class Stage
    {
        Resolve,
        Gather,
        Start,
        Monitor,
        TearDown,
        Done
    };

    PvpTestArenaJob(PvpTestArenaParams const& params, PvpTestSide sideA, PvpTestSide sideB, ObjectGuid issuer);
    // Drops the arena's harness mark (PvpTestMgr::TakeHarnessArena) if its end did not take it
    ~PvpTestArenaJob();

    // Builds the two sides from team names or name rosters; returns false with the reason in error
    static bool Resolve(PvpTestArenaParams const& params, PvpTestSide& sideA, PvpTestSide& sideB, std::string& error);

    void Update(uint32 diff);
    // Ends the job early: the bots leave the arena and their groups
    void Abort(std::string const& reason);

    bool IsDone() const { return _stage == Stage::Done; }
    Stage GetStage() const { return _stage; }
    PvpTestResult const& GetResult() const { return _result; }
    std::string Describe() const;
    std::string ResultLine() const;
    ObjectGuid GetIssuer() const { return _issuer; }
    std::string const& GetPlanId() const { return _params.PlanId; }
    uint32 GetPlanIndex() const { return _params.PlanIndex; }
    // The match record with every field filled from what the job knows now (also for failed and stopped matches)
    PvpTestMatchRecord BuildRecord() const;
    // Side A, then side B
    std::vector<ObjectGuid> AllMembers() const;

    static char const* StageName(Stage stage);

private:
    void EnterStage(Stage stage);
    void UpdateGather();
    bool GatherMember(PvpTestSide& side, size_t index);
    bool FormGroup(PvpTestSide& side);
    bool StartArena(std::string& error);
    void CaptureRoster();
    static std::array<uint32, PVP_TEAMS_COUNT> ScoreOf(Battleground const* bg);
    void CaptureScores(Battleground const* arena);
    // At the gates: what the bots fight in (the PvP set goes on after the roster is captured)
    void CaptureGear();
    // The name of a bot that never entered the match, empty when all did
    std::string NeverEntered() const;
    void SetCounting(bool on);
    bool GatherTemplates(std::vector<std::string>& waiting);
    bool ApplyCopies(std::string& error);
    void RestoreCopies();
    void UpdateMonitor(bool slowTick);
    void UpdateStart(Battleground* bg);
    void WatchPillars(Battleground* arena);
    void SendAcceptFallback();
    void UpdateTearDown();
    void FinishTearDown(bool timedOut);
    void Fail(std::string const& reason);

    PvpTestArenaParams _params;
    PvpTestSide _sideA;
    PvpTestSide _sideB;
    ObjectGuid _issuer;
    Stage _stage = Stage::Resolve;
    uint32 _stageMs = 0;
    uint32 _tickMs = 0;
    uint32 _totalMs = 0;
    uint32 _fightStartMs = 0;
    // VT6: the world ticks of the fight
    uint32 _fightTicks = 0;
    bool _fightStarted = false;
    // VT15b: the bots were sent to their places; the match was put into its state
    bool _startSent = false;
    bool _startSet = false;
    bool _acceptFallbackSent = false;
    // The settings forced on each side, given at the roster capture and taken away at the tear-down
    std::array<PvpTestForcedSide, 2> _forced;
    // G0j-b: the templates' logins asked for, the copies were pinned, and those this job pinned (it unpins them)
    std::array<bool, 2> _templateLoginRequested{};
    bool _copiesApplied = false;
    std::vector<uint32> _copiesPinned;
    uint32 _instanceId = 0;
    BattlegroundTypeId _bgTypeId = BATTLEGROUND_TYPE_NONE;
    BattlegroundQueueTypeId _queueTypeId = BATTLEGROUND_QUEUE_NONE;
    PvpTestResult _result;
    PvpTestMatchRecord _record;
    // The Ring of Valor's pillars (pathing PA157): the pairs away at the last tick (0xFFFF: none seen yet), and per bot
    // the pillar place it stood in at the last tick (the pillar's entry x 2, + 1 on its raised top; 0 none)
    uint16 _pillarsAway = 0xFFFF;
    std::unordered_map<uint64, uint32> _pillarPlaces;
};

// A side from a team name or a name roster of arenaType bots; false with the reason in error
bool ResolveSide(std::string const& spec, uint8 arenaType, PvpTestLevels const& levels, PvpTestSide& side,
                 std::string& error);
// Fills in the map: a named arena, or one drawn from the seed among the arenas this server has
bool ChooseMap(std::string const& key, PvpTestArenaParams& params, std::string& error);

#endif
