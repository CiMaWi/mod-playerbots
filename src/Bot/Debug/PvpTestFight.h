/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPTESTFIGHT_H
#define _PLAYERBOT_PVPTESTFIGHT_H

#include <array>
#include <set>
#include <string>
#include <vector>

#include "Common.h"
#include "ObjectGuid.h"
#include "PvpTestFightRules.h"
#include "PvpTestFightTable.h"
#include "PvpTestRecord.h"
#include "PvpTestSettings.h"
#include "PvpTestSituation.h"
#include "PvpTestUtil.h"

class Player;
class Unit;

// What a forced open-world fight is asked for
struct PvpTestFightParams
{
    std::string Kind;   // duel or brawl
    std::string SideA;  // bot names, comma separated, or alliance:<n> / horde:<n>
    std::string SideB;
    std::string MatchId;
    PvpTestLevels Levels;            // level=; not given: the level cap
    PvpTestFightRules::Place Place;  // at=; not given: Playerbots.PvpTest.FightLocation
    bool PlaceGiven = false;
    float Gap = PvpTestFightRules::DefaultGap;    // gap=: yards between the sides
    bool Swap = false;                            // swap=1: the sides change places
    uint32 Seed = 0;                              // seed=: the draw of a side asked for by faction
    std::vector<PvpTestFightRules::Place> Spots;  // side A, then side B; filled by PrepareSpots
    // VT14: situation= (the record's name), stateA= / stateB2=, open=, end=. States[side][0] is the whole side's,
    // [n] the n-th bot's
    std::string Situation;
    std::array<std::array<PvpTestSituation::StartState, PvpTestFightTable::MaxMembers + 1>, 2> States;
    PvpTestSituation::Opener Opens = PvpTestSituation::Opener::Both;
    PvpTestSituation::EndRule End;
    // skillA=, tacticsA=, tuneA=, withoutA= and their B, as for an arena match
    PvpTestSidesSettings Settings;
};

// Damage, healing, killing blows and deaths of the bots of the running fights (the battleground scores do not exist in
// the open world), each fight in counters of its own. The hooks run on map threads and touch nothing but the table's
// atomics; a single relaxed load ends them while no fight runs. The world thread owns Begin and End.
class PvpTestFightStats
{
public:
    static PvpTestFightStats& Instance();

    PvpTestFightTable& Table() { return _table; }

    // Map threads
    void OnDamage(Unit* attacker, Unit* victim, uint32 damage);
    void OnHeal(Unit* healer, Unit* receiver, uint32 gain);
    void OnKill(Player* killer, Player* killed);
    void OnUnitDeath(Unit* victim, Unit* killer);
    void OnDuelEnd(Player* winner, Player* loser, uint32 type);

private:
    PvpTestFightStats() = default;

    PvpTestFightTable _table;
};

// One forced fight between bots of two sides in the open world, ticked from the world thread. Stages: Gather (log in,
// out of groups, queues and combat; the positions are saved) -> Fight (teleport to the fight spot, full health, then
// the duel is challenged or the brawlers are pointed at each other) -> TearDown (teleport back, strategies reset) ->
// Done. Holds no Player* across ticks. Duels need the area flag that allows them (checked); fights are unrated.
class PvpTestFightJob
{
public:
    enum class Stage
    {
        Gather,
        Fight,
        TearDown,
        Done
    };

    PvpTestFightJob(PvpTestFightParams const& params, PvpTestSide sideA, PvpTestSide sideB, ObjectGuid issuer);
    ~PvpTestFightJob();

    // Builds the two sides from name rosters; returns false with the reason in error
    static bool Resolve(PvpTestFightParams const& params, PvpTestSide& sideA, PvpTestSide& sideB, std::string& error);
    // Fills params.Spots with the ground under each bot's place; returns false with the reason in error
    static bool PrepareSpots(PvpTestFightParams& params, size_t sideASize, size_t sideBSize, std::string& error);
    // Replaces alliance:<n> and horde:<n> by names of free random bots (one query)
    static bool DrawFactions(PvpTestFightParams& params, std::set<ObjectGuid> const& inUse, std::string& error);

    void Update(uint32 diff);
    // Ends the job early: the bots are sent back
    void Abort(std::string const& reason);

    bool IsDone() const { return _stage == Stage::Done; }
    PvpTestResult const& GetResult() const { return _result; }
    std::string Describe() const;
    std::string ResultLine() const;
    ObjectGuid GetIssuer() const { return _issuer; }
    PvpTestFightParams const& GetParams() const { return _params; }
    PvpTestMatchRecord BuildRecord() const;
    // Side A, then side B
    std::vector<ObjectGuid> AllMembers() const { return _members; }

    static char const* StageName(Stage stage);

private:
    enum class Phase
    {
        Arrive,     // teleported, waiting until every bot stands at the spot
        Challenge,  // duel: cast, wait for the accept and the countdown
        Active      // the fight runs
    };

    struct Origin
    {
        bool Saved = false;
        bool SentBack = false;
        bool Back = false;
        bool Pvp = false;
        uint32 MapId = 0;
        float X = 0.0f;
        float Y = 0.0f;
        float Z = 0.0f;
        float O = 0.0f;
    };

    void EnterStage(Stage stage);
    void Fail(std::string const& reason);
    void UpdateGather();
    bool GatherMember(size_t index);
    void SaveOriginsAndTeleport();
    void UpdateArrive();
    void UpdateChallenge();
    void UpdateDuel();
    void UpdateBrawl();
    // Everyone is in the world; else nothing is judged on this check, and who stays away fails the fight
    bool AllPresent();
    void WatchOpening();
    // Sets the start state of every bot and keeps it for the record; false when it failed the job
    bool ApplyStartStates();
    bool SpendCooldown(size_t index, Player* player, std::string const& name, uint32& spellId);
    bool PutCreatureOn(size_t index, Player* player, PvpTestSituation::StartState const& state);
    // Health and mana only, again on every tick of a duel's countdown
    void HoldShares();
    void DespawnCreatures();
    PvpTestSituation::StartState StateOf(size_t index) const;
    // The end rules besides a side's death, and the harness's time limit; true when one ended the fight
    bool EndByRule();
    void EndFight();
    void CaptureStats();
    void EndCounters();
    void UpdateTearDown();
    void FinishTearDown(bool timedOut);
    void SetWinner(size_t winnerSide, std::string const& reason);
    void SetDraw(std::string const& endedBy, std::string const& reason);
    size_t SideOf(size_t index) const { return index < _sideASize ? 0 : 1; }
    bool IsDuel() const { return _params.Kind == "duel"; }

    PvpTestFightParams _params;
    PvpTestSide _sideA;
    PvpTestSide _sideB;
    ObjectGuid _issuer;
    std::vector<ObjectGuid> _members;
    std::vector<std::string> _names;
    std::vector<bool> _loginRequested;
    std::vector<bool> _arrived;
    std::vector<uint32> _absentChecks;  // of each member, checks of the fight in a row out of the world
    std::vector<Origin> _origins;
    size_t _sideASize = 0;
    Stage _stage = Stage::Gather;
    Phase _phase = Phase::Arrive;
    uint32 _stageMs = 0;
    uint32 _tickMs = 0;
    uint32 _totalMs = 0;
    uint32 _fightStartMs = 0;
    // VT6: the world ticks of the running fight and their length
    uint32 _fightTicks = 0;
    uint32 _fightTickSumMs = 0;
    uint32 _challengeMs = 0;
    // The fight's counters in PvpTestFightTable, NoFight while it counts nothing
    size_t _counters = PvpTestFightTable::NoFight;
    bool _duelSeen = false;
    bool _duelStarted = false;
    bool _acceptSent = false;
    // VT14: the creature on each bot (empty = none), and what the fight has seen so far
    std::vector<ObjectGuid> _creatures;
    PvpTestSituation::SightWatch _sight;
    // Given when the bots are sent to the spot, taken away at the end of the tear-down
    std::array<PvpTestForcedSide, 2> _forced;
    bool _statesSet = false;
    bool _met = false;  // the sides are in combat with each other
    PvpTestResult _result;
    PvpTestMatchRecord _record;
};

#endif
