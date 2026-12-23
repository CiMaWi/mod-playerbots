/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPTESTPLAN_H
#define _PLAYERBOT_PVPTESTPLAN_H

#include <deque>
#include <optional>
#include <string>
#include <vector>

#include "Common.h"
#include "ObjectGuid.h"
#include "PvpTestRoster.h"
#include "PvpTestUtil.h"

constexpr size_t RecentOutcomeCount = 3;  // outcomes shown by "plan status"

// Where a plan takes its bots from
enum class PvpTestPool
{
    Random,  // random disjoint pairs of random bots of the plan's levels
    Teams,   // the listed arena teams, two of them per match
    Bots,    // the listed bots, drawn into disjoint sides
    Comps    // mirrored comps by class and spec: side A drawn from the candidates, side B the same at the nearest gear
};

// A random bot of a comps pool, read from the database when the plan starts (the bot may be offline)
struct PvpTestCandidate
{
    ObjectGuid Guid;
    std::string Name;
    uint8 ClassId = 0;
    std::string Spec;  // empty: no talent point spent below the level cap, the bot goes by class
    uint8 Level = 0;
    // The item levels of the equipped items (characters.equipmentCache), the measure the sides are paired by
    uint32 ItemLevel = 0;
};

// N matches in a row with a concurrency cap; match k (1-based) replays seed SeedBase + k - 1. Modelled on
// mod-dungeon-clear's DcTestPlan.
struct PvpTestPlan
{
    std::string Id;
    uint32 Total = 0;
    uint32 Concurrency = 1;
    uint32 SeedBase = 0;
    PvpTestPool Pool = PvpTestPool::Random;
    std::string MapKey = "random";
    PvpTestLevels Levels;  // level=; not given: the level cap
    // Random and Bots: the candidates in guid order; Teams: the resolved sides
    std::vector<ObjectGuid> Candidates;
    std::vector<PvpTestSide> Teams;
    // Comps pool: the comps (each ArenaType slots; match k plays comp k mod count) and the candidates in guid order
    std::vector<std::vector<PvpTestCompSlot>> Comps;
    std::vector<PvpTestCandidate> CompCandidates;
    // skill=<hi>:<lo>: A is high on odd matches and low on even ones, B the other way round (0 = not forced)
    uint8 SkillHigh = 0;
    uint8 SkillLow = 0;
    // tacticsA= / tacticsB=: the same edits for every match of the plan
    std::optional<std::string> TacticsA;
    std::optional<std::string> TacticsB;
    // tuneA= / tuneB=: the same settings for every match of the plan
    std::optional<std::string> TuneA;
    std::optional<std::string> TuneB;
    // withoutA= / withoutB=: the same for every match too
    std::optional<std::string> WithoutA;
    std::optional<std::string> WithoutB;
    // trace=1: every match of the plan asks for a natural trace (G0e)
    bool Trace = false;
    std::string WaitReason;  // why the last draw gave no roster (a comp short of bots), empty when it did
    ObjectGuid Issuer;
    uint32 Launched = 0;
    uint32 Finished = 0;
    uint32 Failed = 0;
    uint32 Stopped = 0;
    bool StopRequested = false;
    std::string EndedEarly;  // why no more matches were launched, when the pool ran dry
    std::deque<std::string> Recent;
};

char const* PoolName(PvpTestPool pool);
// The comps pool's candidates, read from the database when the plan starts
void LoadCompCandidates(PvpTestPlan& plan);

#endif
