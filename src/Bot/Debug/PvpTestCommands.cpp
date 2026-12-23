/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <limits>
#include <set>

#include "AiObjectContext.h"
#include "Battleground.h"
#include "BattlegroundMgr.h"
#include "BattlegroundRV.h"
#include "BgStartApply.h"
#include "BotProfileMgr.h"
#include "BotTactics.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "LabCopies.h"
#include "NaturalTraceConfig.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "PvpTest.h"
#include "Random.h"
#include "SidePlan.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "Tactics.h"
#include "Tune.h"
#include "Without.h"
#include "World.h"
#include "WorldSession.h"

using namespace PvpTestUtil;

namespace
{
constexpr uint32 MaxPlanConcurrency = 4;  // matches of one plan at once
constexpr uint32 MaxPlanTotal = 10000;

constexpr char const* PlanUsage =
    "Usage: .playerbots pvptest plan start total=<n> [concurrency=<n>] [seed=<base>] [map=na|be|rl|ds|rv|random] "
    "[pool=random|teams:<teamA>;<teamB>;...|bots:<name>,<name>,...|comps:<class>/<spec>+<class>/<spec>[;...]] "
    "[level=<n>|<lo>-<hi>] [skill=<hi>:<lo>] [tacticsA=<+name,-name>] [tacticsB=<+name,-name>] "
    "[tuneA=<key>:<value>+..] [tuneB=<key>:<value>+..] [withoutA=<action>+kind:<kind>] [withoutB=..] [trace=0|1] "
    "(quote a token that contains spaces; tactics edits "
    "start from the empty mask, an empty value means no tactic)";

constexpr char const* Usage =
    "Usage: .playerbots pvptest arena <teamA|name,name[,..]> <teamB|name,name[,..]> (a roster of 2, 3 or 5 names, a "
    "full side in a battleground, sets the size, a team plays 2v2) [map=na|be|rl|ds|rv|ws|ab|ey|random] (ws, ab, ey: "
    "Warsong Gulch, Arathi Basin, Eye of the Storm) [rated=0|1] "
    "[level=<n>|<lo>-<hi>] [seed=<n>] [skillA=<1-99>] [skillB=<1-99>] [tacticsA=<+name,-name>] "
    "[tacticsB=<+name,-name>] [tuneA=<key>:<value>+..] [tuneB=<key>:<value>+..] [withoutA=<action>+kind:<kind>] "
    "[withoutB=..] [trace=0|1] "
    "[planA=off|<rule>:<n>,..] [planB=..] (battlegrounds: the side plays without the side plan, or with other numbers) "
    "[state=<name>] (ws, ab: starts from the set state <LogsDir>/pvptest/states/<name>.txt, BgStartState.h) "
    "[copyA=<template>] [copyB=<template>] (quote team names with spaces; tactics edits start from the empty mask, "
    "an empty value means no tactic; copyX: the side plays as lab copies of the template, which gives the skill)";

// G0c, CF.335: a side's tactic set, an edit of the empty mask checked against the names here so the match starts
// with a valid one. An edit that takes out a tactic of a base scope is refused: it is every bot's rule there (CF.342)
bool ParseTactics(std::string const& value, std::optional<std::string>& tactics, std::string& error)
{
    uint32 mask = 0;
    if (!ApplyTacticMaskEdit(0, value, mask, error))
        return false;

    uint32 kept = 0;
    if (value.find('-') != std::string::npos && ApplyTacticMaskEdit(TACTIC_ALL_MASK, value, kept, error) &&
        (TacticsWithBaseScope() & ~kept) != 0)
    {
        error = Acore::StringFormat(
            "tactics '{}': {} cannot be switched off, their base scope makes them every "
            "bot's rule there",
            value, FormatTacticMask(TacticsWithBaseScope() & ~kept));
        return false;
    }

    tactics = value;
    return true;
}

bool ParseSkill(std::string const& value, uint8& skill, std::string& error)
{
    Optional<uint32> const number = Acore::StringTo<uint32>(value);
    if (!number || *number < BotProfileMgr::MinSkill || *number > BotProfileMgr::MaxSkill)
    {
        error = Acore::StringFormat("Skill '{}' is not a number from {} to {}", value,
                                    static_cast<uint32>(BotProfileMgr::MinSkill),
                                    static_cast<uint32>(BotProfileMgr::MaxSkill));
        return false;
    }

    skill = static_cast<uint8>(*number);
    return true;
}

// What "arena" and "plan start" both take; a new option of both goes here
struct MatchOptions
{
    std::string MapKey = "random";
    std::optional<uint32> Seed;
    std::optional<std::string> TacticsA;
    std::optional<std::string> TacticsB;
    std::optional<std::string> TuneA;
    std::optional<std::string> TuneB;
    std::optional<std::string> WithoutA;
    std::optional<std::string> WithoutB;
    bool Trace = false;
    PvpTestLevels Levels;
};

enum class OptionResult
{
    Taken,
    Bad,     // error says why
    Unknown  // not a shared option, or no value this parser takes: the command reads it
};

OptionResult ParseMatchOption(std::string const& token, std::string const& key, std::string const& value,
                              MatchOptions& options, std::string& error)
{
    if (key == "map")
        options.MapKey = ToLower(value);
    else if (key == "level")
    {
        if (!ParseLevels(value, options.Levels) || options.Levels.Max > sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL))
        {
            error = Acore::StringFormat("Bad option '{}': a level up to {}, or lo-hi", token,
                                        sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL));
            return OptionResult::Bad;
        }
    }
    else if (key == "seed" && Acore::StringTo<uint32>(value))
        options.Seed = *Acore::StringTo<uint32>(value);
    else if (key == "tacticsa" || key == "tacticsb")
    {
        std::string tacticsError;
        if (!ParseTactics(value, key == "tacticsa" ? options.TacticsA : options.TacticsB, tacticsError))
        {
            error = Acore::StringFormat("Bad option '{}': {}", token, tacticsError);
            return OptionResult::Bad;
        }
    }
    else if (key == "tunea" || key == "tuneb")
    {
        Tune::TuneSet set;
        std::string tuneError;
        if (!Tune::Parse(value, set, tuneError))
        {
            error = Acore::StringFormat("Bad option '{}': {}", token, tuneError);
            return OptionResult::Bad;
        }

        (key == "tunea" ? options.TuneA : options.TuneB) = value;
    }
    else if (key == "withouta" || key == "withoutb")
    {
        Without::Set set;
        std::string withoutError;
        if (!AiObjectContext::ParseWithout(value, set, withoutError))
        {
            error = Acore::StringFormat("Bad option '{}': {}", token, withoutError);
            return OptionResult::Bad;
        }

        (key == "withouta" ? options.WithoutA : options.WithoutB) = value;
    }
    else if (key == "trace" && (value == "0" || value == "1"))
    {
        if (value == "1" && !sPlayerbotAIConfig.NaturalTraceConfig.Enable)
        {
            error = "trace=1 needs Playerbots.Natural.Trace.Enable = 1";
            return OptionResult::Bad;
        }

        options.Trace = value == "1";
    }
    else
        return OptionResult::Unknown;

    return OptionResult::Taken;
}

// The levels of a match lie in one of the map's brackets (the queue's template, as StartArena takes it)
bool CheckBracket(BattlegroundTypeId map, PvpTestLevels const& levels, std::string& error)
{
    PvpTestLevels const wanted = LevelsOrCap(levels);
    Battleground* bgTemplate =
        sBattlegroundMgr->GetBattlegroundTemplate(IsForcedGround(map) ? map : BATTLEGROUND_AA);
    if (!bgTemplate)
    {
        error = "the battleground template is missing";
        return false;
    }

    PvPDifficultyEntry const* low = GetBattlegroundBracketByLevel(bgTemplate->GetMapId(), wanted.Min);
    PvPDifficultyEntry const* high = GetBattlegroundBracketByLevel(bgTemplate->GetMapId(), wanted.Max);
    if (!low || !high || low->GetBracketId() != high->GetBracketId())
    {
        error = Acore::StringFormat("level={}: not within one level bracket of the map", LevelsText(wanted));
        return false;
    }

    return true;
}
}  // namespace

bool PvpTestMgr::HandlePillarsCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    std::vector<std::string> const tokens = Tokenize(args ? args : "");
    if (tokens.size() != 2 || (tokens[1] != "a" && tokens[1] != "b"))
        return CommandFail(handler,
                           "Usage: .playerbots pvptest pillars <bot> a|b (a: the gear pillars, b: the "
                           "pulley pillars raised now)");

    Player* bot = ObjectAccessor::FindPlayerByName(tokens[0]);
    BattlegroundRV* valor = bot ? dynamic_cast<BattlegroundRV*>(bot->GetBattleground()) : nullptr;
    if (!valor || valor->GetStatus() != STATUS_IN_PROGRESS)
        return CommandFail(handler, Acore::StringFormat("{} is in no running Ring of Valor match", tokens[0]));

    bool const switched = valor->RaisePillars(tokens[1] == "a");
    handler->PSendSysMessage("PVPTEST pillars: {} arena {} pair {} raised ({})", bot->GetName(), valor->GetInstanceID(),
                             tokens[1], switched ? "switched" : "already");
    return true;
}

bool PvpTestMgr::HandleArenaCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    PvpTestMgr& manager = Instance();
    if (manager._plan)
        return CommandFail(handler, "A pvptest plan runs (.playerbots pvptest plan status | stop)");

    PvpTestArenaParams params;
    MatchOptions options;
    std::vector<std::string> sides;
    for (std::string const& token : Tokenize(args ? args : ""))
    {
        size_t const equals = token.find('=');
        if (equals == std::string::npos)
        {
            sides.push_back(token);
            continue;
        }

        std::string const key = ToLower(token.substr(0, equals));
        std::string const value = token.substr(equals + 1);
        std::string optionError;
        OptionResult const shared = ParseMatchOption(token, key, value, options, optionError);
        if (shared == OptionResult::Bad)
            return CommandFail(handler, optionError);

        if (shared == OptionResult::Taken)
            continue;

        if (key == "rated" && (value == "0" || value == "1"))
            params.Rated = value == "1";
        else if ((key == "skilla" || key == "skillb") && !value.empty())
        {
            std::string skillError;
            if (!ParseSkill(value, key == "skilla" ? params.SkillA : params.SkillB, skillError))
                return CommandFail(handler, skillError);
        }
        else if ((key == "plana" || key == "planb") && !value.empty())
        {
            // Before any bot is moved: a match that is made and then refused would stay
            if (!SidePlans::IsOrder(ToLower(value)))
                return CommandFail(handler, Acore::StringFormat("Bad option '{}': off or known rule:number", token));

            (key == "plana" ? params.PlanA : params.PlanB) = ToLower(value);
        }
        else if (key == "state")
        {
            std::string stateError;
            if (!BgStart::Load(value, params.Start.emplace(), stateError))
                return CommandFail(handler, stateError);
        }
        else if ((key == "copya" || key == "copyb") && !value.empty())
        {
            std::string name = value;
            ObjectGuid const guid =
                normalizePlayerName(name) ? sCharacterCache->GetCharacterGuidByName(name) : ObjectGuid::Empty;
            if (guid.IsEmpty())
                return CommandFail(handler,
                                   Acore::StringFormat("Bad option '{}': no character named '{}'", token, value));

            (key == "copya" ? params.CopyA : params.CopyB) = guid.GetCounter();
        }
        else
            return CommandFail(handler, Acore::StringFormat("Bad option '{}'. {}", token, Usage));
    }

    if (sides.size() != 2)
        return CommandFail(handler, Usage);
    // loadouts WLO3: a name roster gives the match size (2v2, 3v3 or 5v5); a team name keeps 2v2
    if (sides[0].find(',') != std::string::npos)
    {
        size_t const size = 1 + std::count(sides[0].begin(), sides[0].end(), ',');
        ForcedGround const* const ground = FindForcedGround(options.MapKey);
        if (size != 2 && size != 3 && size != 5 && (!ground || size != ground->Roster))
            return CommandFail(handler, Acore::StringFormat("A roster of {} names: a match is 2v2, 3v3 or 5v5, or "
                                                            "a full side with map=ws|ab|ey",
                                                            size));

        params.ArenaType = static_cast<uint8>(size);
    }

    if (params.Start && (options.MapKey != params.Start->Map || !BgStart::Fits(*params.Start, params.ArenaType)))
        return CommandFail(handler, "the state is for another map or names more bots than a side has");

    if ((params.CopyA && params.SkillA) || (params.CopyB && params.SkillB))
        return CommandFail(handler, "copyA / copyB give the template's skill: leave skillA / skillB out");

    if ((params.CopyA || params.CopyB) && !LabCopyMgr::IsLabServer())
        return CommandFail(handler, "copyA / copyB only on a lab (Playerbots.Ladder.ServerId lab*)");

    params.SideA = sides[0];
    params.SideB = sides[1];
    params.Seed = options.Seed ? *options.Seed : urand(1, std::numeric_limits<int32>::max());
    params.TacticsA = options.TacticsA;
    params.TacticsB = options.TacticsB;
    params.TuneA = options.TuneA;
    params.TuneB = options.TuneB;
    params.WithoutA = options.WithoutA;
    params.WithoutB = options.WithoutB;
    params.Trace = options.Trace;
    params.Levels = options.Levels;

    // Arena teams exist at the level cap only, so is rating
    if (params.Rated && LevelsOrCap(params.Levels).Min != sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL))
        return CommandFail(handler, "A match below the level cap is unrated");

    std::string error;
    PvpTestSide sideA;
    PvpTestSide sideB;
    if (!ChooseMap(options.MapKey, params, error) || !CheckBracket(params.Map, params.Levels, error) ||
        !PvpTestArenaJob::Resolve(params, sideA, sideB, error))
        return CommandFail(handler, error);

    if (params.Rated && IsForcedGround(params.Map))
        return CommandFail(handler, "a battleground plays unrated");

    if ((params.PlanA || params.PlanB) && !IsForcedGround(params.Map))
        return CommandFail(handler, "planA / planB only with map=ws|ab|ey");

    std::set<ObjectGuid> const inUse = manager.MembersInUse();
    for (PvpTestSide const* side : {&sideA, &sideB})
    {
        for (ObjectGuid const& guid : side->Members)
        {
            if (inUse.count(guid))
                return CommandFail(handler, "A bot of this match is in another pvptest job already");
        }
    }

    params.MatchId = Acore::StringFormat("m-single-{}-{}", GetEpochTime().count(), ++manager._singleCounter);
    WorldSession* session = handler->GetSession();
    ObjectGuid const issuer = session && session->GetPlayer() ? session->GetPlayer()->GetGUID() : ObjectGuid::Empty;
    std::unique_ptr<PvpTestArenaJob> job =
        std::make_unique<PvpTestArenaJob>(params, std::move(sideA), std::move(sideB), issuer);
    handler->PSendSysMessage("{} (the result follows in the log as PVPTEST and in .playerbots pvptest status)",
                             job->Describe());
    manager._jobs.push_back(std::move(job));
    return true;
}

bool PvpTestMgr::HandleStatusCommand(ChatHandler* handler, char const* /*args*/)
{
    if (!CheckEnabled(handler))
        return false;

    PvpTestMgr& manager = Instance();
    if (manager._plan)
        handler->SendSysMessage(manager.DescribePlan());

    if (manager._jobs.empty() && manager._fightJobs.empty())
    {
        handler->SendSysMessage("No pvptest job runs");
        if (!manager._lastResult.empty())
            handler->PSendSysMessage("Last result: {}", manager._lastResult);

        for (ObjectGuid const& guid : manager._lastMembers)
            handler->SendSysMessage(DescribeMember(guid));

        return true;
    }

    for (std::unique_ptr<PvpTestArenaJob> const& job : manager._jobs)
    {
        handler->SendSysMessage(job->Describe());
        for (ObjectGuid const& guid : job->AllMembers())
            handler->SendSysMessage(DescribeMember(guid));
    }

    for (std::unique_ptr<PvpTestFightJob> const& job : manager._fightJobs)
    {
        handler->SendSysMessage(job->Describe());
        for (ObjectGuid const& guid : job->AllMembers())
            handler->SendSysMessage(DescribeMember(guid));
    }

    return true;
}

bool PvpTestMgr::HandleStopCommand(ChatHandler* handler, char const* /*args*/)
{
    if (!CheckEnabled(handler))
        return false;

    PvpTestMgr& manager = Instance();
    if (manager._jobs.empty() && manager._fightJobs.empty() && !manager._plan)
        return CommandFail(handler, "No pvptest job runs");

    if (manager._plan)
        manager._plan->StopRequested = true;

    for (std::unique_ptr<PvpTestArenaJob>& job : manager._jobs)
    {
        job->Abort("stopped by a GM");
        handler->PSendSysMessage("Stopping: {}", job->Describe());
    }

    for (std::unique_ptr<PvpTestFightJob>& job : manager._fightJobs)
    {
        job->Abort("stopped by a GM");
        handler->PSendSysMessage("Stopping: {}", job->Describe());
    }

    return true;
}

bool PvpTestMgr::HandlePlanStartCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    PvpTestMgr& manager = Instance();
    if (manager._plan)
        return CommandFail(handler, "A pvptest plan runs already (.playerbots pvptest plan status | stop)");

    std::unique_ptr<PvpTestPlan> plan = std::make_unique<PvpTestPlan>();
    std::string poolSpec = "random";
    MatchOptions options;
    uint32 requestedConcurrency = 1;
    for (std::string const& token : Tokenize(args ? args : ""))
    {
        size_t const equals = token.find('=');
        std::string const key = equals == std::string::npos ? "" : ToLower(token.substr(0, equals));
        std::string const value = equals == std::string::npos ? "" : token.substr(equals + 1);
        std::string optionError;
        OptionResult const shared = ParseMatchOption(token, key, value, options, optionError);
        if (shared == OptionResult::Bad)
            return CommandFail(handler, optionError);

        if (shared == OptionResult::Taken)
            continue;

        Optional<uint32> const number = Acore::StringTo<uint32>(value);
        if (key == "total" && number && *number >= 1 && *number <= MaxPlanTotal)
            plan->Total = *number;
        else if (key == "concurrency" && number && *number >= 1)
            requestedConcurrency = *number;
        else if (key == "pool" && !value.empty())
            poolSpec = value;
        else if (key == "skill" && !value.empty())
        {
            std::vector<std::string> const skills = Split(value, ':');
            std::string skillError = "skill is <hi>:<lo>";
            if (skills.size() != 2 || !ParseSkill(skills[0], plan->SkillHigh, skillError) ||
                !ParseSkill(skills[1], plan->SkillLow, skillError))
                return CommandFail(handler,
                                   Acore::StringFormat("Bad option '{}': {}. {}", token, skillError, PlanUsage));
        }
        else
            return CommandFail(handler, Acore::StringFormat("Bad option '{}'. {}", token, PlanUsage));
    }

    if (!plan->Total)
        return CommandFail(handler, PlanUsage);

    plan->MapKey = options.MapKey;
    plan->SeedBase = options.Seed ? *options.Seed : urand(1, std::numeric_limits<int32>::max());
    plan->TacticsA = options.TacticsA;
    plan->TacticsB = options.TacticsB;
    plan->TuneA = options.TuneA;
    plan->TuneB = options.TuneB;
    plan->WithoutA = options.WithoutA;
    plan->WithoutB = options.WithoutB;
    plan->Trace = options.Trace;
    plan->Levels = options.Levels;

    std::string error;
    PvpTestArenaParams scratch;
    scratch.Seed = plan->SeedBase;
    if (!ChooseMap(plan->MapKey, scratch, error) || !CheckBracket(scratch.Map, plan->Levels, error))
        return CommandFail(handler, error);

    if (IsForcedGround(scratch.Map))
        return CommandFail(handler, "map=ws|ab|ey is for single matches (.playerbots pvptest arena)");

    // The pool: "random", "teams:<team>;<team>;..." or "bots:<name>,<name>,..."
    size_t const colon = poolSpec.find(':');
    std::string const poolKind = ToLower(colon == std::string::npos ? poolSpec : poolSpec.substr(0, colon));
    std::string const poolList = colon == std::string::npos ? "" : poolSpec.substr(colon + 1);
    uint32 capacity = 0;
    if (poolKind == "random" && colon == std::string::npos)
    {
        // One query when the plan starts, none while it runs
        plan->Pool = PvpTestPool::Random;
        PvpTestLevels const levels = LevelsOrCap(plan->Levels);
        QueryResult result = CharacterDatabase.Query("SELECT guid FROM characters WHERE level BETWEEN {} AND {}",
                                                     levels.Min, levels.Max);
        if (result)
        {
            do
            {
                ObjectGuid const guid = ObjectGuid::Create<HighGuid::Player>((*result)[0].Get<uint32>());
                std::string ignored;
                if (CheckBot(guid, plan->Levels, ignored))
                    plan->Candidates.push_back(guid);
            } while (result->NextRow());
        }
    }
    else if (poolKind == "bots" && !poolList.empty())
    {
        plan->Pool = PvpTestPool::Bots;
        for (std::string name : Split(poolList, ','))
        {
            ObjectGuid const guid =
                normalizePlayerName(name) ? sCharacterCache->GetCharacterGuidByName(name) : ObjectGuid::Empty;
            if (guid.IsEmpty())
                return CommandFail(handler, Acore::StringFormat("No character named '{}'", name));

            if (!CheckBot(guid, plan->Levels, error))
                return CommandFail(handler, error);

            if (std::find(plan->Candidates.begin(), plan->Candidates.end(), guid) == plan->Candidates.end())
                plan->Candidates.push_back(guid);
        }
    }
    else if (poolKind == "teams" && !poolList.empty())
    {
        plan->Pool = PvpTestPool::Teams;
        for (std::string const& spec : Split(poolList, ';'))
        {
            PvpTestSide team;
            if (spec.find(',') != std::string::npos || !ResolveSide(spec, scratch.ArenaType, plan->Levels, team, error))
                return CommandFail(handler, error.empty() ? "A teams pool lists arena team names" : error);

            if (std::any_of(plan->Teams.begin(), plan->Teams.end(),
                            [&team](PvpTestSide const& other) { return other.Label == team.Label; }))
                return CommandFail(handler, Acore::StringFormat("Team '{}' is listed twice", team.Label));

            plan->Teams.push_back(std::move(team));
        }
    }
    else if (poolKind == "comps" && !poolList.empty())
    {
        plan->Pool = PvpTestPool::Comps;
        if (!PvpTestRoster::ParseComps(poolList, scratch.ArenaType, plan->Comps, error))
            return CommandFail(handler, error);

        // Two queries when the plan starts, none while it runs
        LoadCompCandidates(*plan);
        handler->PSendSysMessage("Comps pool: {} random bots of level {} with a class and spec to draw from",
                                 plan->CompCandidates.size(), LevelsText(LevelsOrCap(plan->Levels)));
    }
    else
        return CommandFail(handler, Acore::StringFormat("Bad pool '{}'. {}", poolSpec, PlanUsage));

    std::sort(plan->Candidates.begin(), plan->Candidates.end());
    if (plan->Pool == PvpTestPool::Teams)
        capacity = static_cast<uint32>(plan->Teams.size() / 2);
    else if (plan->Pool == PvpTestPool::Comps)
        capacity = MaxPlanConcurrency;  // a comp short of bots makes the plan wait, it is no reason to refuse it
    else
        capacity = static_cast<uint32>(plan->Candidates.size() / (2u * scratch.ArenaType));

    if (!capacity)
        return CommandFail(handler, Acore::StringFormat("The {} pool cannot fill one {}v{} match", PoolName(plan->Pool),
                                                        scratch.ArenaType, scratch.ArenaType));

    plan->Concurrency = std::min({requestedConcurrency, capacity, MaxPlanConcurrency});
    if (plan->Concurrency != requestedConcurrency)
        handler->PSendSysMessage("Concurrency {} is reduced to {} (the pool fits {} matches at once, the cap is {})",
                                 requestedConcurrency, plan->Concurrency, capacity, MaxPlanConcurrency);

    WorldSession* session = handler->GetSession();
    plan->Issuer = session && session->GetPlayer() ? session->GetPlayer()->GetGUID() : ObjectGuid::Empty;
    plan->Id = Acore::StringFormat("p-{}", GetEpochTime().count());
    manager._plan = std::move(plan);
    manager._planTickMs = TickIntervalMs;  // the first matches launch on the next tick
    handler->PSendSysMessage("{}", manager.DescribePlan());
    handler->SendSysMessage("Matches launch from the next tick; results in .playerbots pvptest plan status");
    return true;
}

bool PvpTestMgr::HandlePlanStatusCommand(ChatHandler* handler, char const* /*args*/)
{
    if (!CheckEnabled(handler))
        return false;

    PvpTestMgr& manager = Instance();
    if (!manager._plan)
    {
        handler->SendSysMessage("No pvptest plan runs");
        if (!manager._lastPlan.empty())
            handler->PSendSysMessage("Last plan: {}", manager._lastPlan);

        return true;
    }

    handler->SendSysMessage(manager.DescribePlan());
    for (std::unique_ptr<PvpTestArenaJob> const& job : manager._jobs)
    {
        if (!job->GetPlanId().empty())
            handler->SendSysMessage(job->Describe());
    }

    return true;
}

// Aborts the running matches of the plan (their records are written as stopped) and launches no more
bool PvpTestMgr::HandlePlanStopCommand(ChatHandler* handler, char const* /*args*/)
{
    if (!CheckEnabled(handler))
        return false;

    PvpTestMgr& manager = Instance();
    if (!manager._plan)
        return CommandFail(handler, "No pvptest plan runs");

    manager._plan->StopRequested = true;
    for (std::unique_ptr<PvpTestArenaJob>& job : manager._jobs)
    {
        if (job->GetPlanId().empty())
            continue;

        job->Abort("plan stopped by a GM");
        handler->PSendSysMessage("Stopping: {}", job->Describe());
    }

    handler->SendSysMessage("The plan launches no more matches and ends when the running ones are torn down");
    return true;
}
