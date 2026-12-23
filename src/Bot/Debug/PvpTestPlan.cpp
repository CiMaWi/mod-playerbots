/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <array>
#include <set>
#include <unordered_map>
#include <utility>

#include "Battleground.h"
#include "BattlegroundMgr.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "MatchLog.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "PvpTest.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "World.h"

using namespace PvpTestUtil;

namespace
{
static_assert(uint8(PvpTestRoster::Warrior) == uint8(CLASS_WARRIOR) &&
              uint8(PvpTestRoster::Paladin) == uint8(CLASS_PALADIN) &&
              uint8(PvpTestRoster::Hunter) == uint8(CLASS_HUNTER) &&
              uint8(PvpTestRoster::Rogue) == uint8(CLASS_ROGUE) &&
              uint8(PvpTestRoster::Priest) == uint8(CLASS_PRIEST) &&
              uint8(PvpTestRoster::DeathKnight) == uint8(CLASS_DEATH_KNIGHT) &&
              uint8(PvpTestRoster::Shaman) == uint8(CLASS_SHAMAN) && uint8(PvpTestRoster::Mage) == uint8(CLASS_MAGE) &&
              uint8(PvpTestRoster::Warlock) == uint8(CLASS_WARLOCK) &&
              uint8(PvpTestRoster::Druid) == uint8(CLASS_DRUID));

// The record of a plan match that could not be set up: the roster as far as the draw gave one, outcome failed
PvpTestMatchRecord SetupFailureRecord(PvpTestArenaParams const& params, std::string const& error)
{
    PvpTestMatchRecord record;
    record.Id = params.MatchId;
    MatchLog::Stamp(record);
    record.PlanId = params.PlanId;
    record.Index = params.PlanIndex;
    record.StartTime = PvpTestRecordWriter::IsoTimeNow();
    record.Seed = params.Seed;
    record.ArenaType = params.ArenaType;
    record.Rated = params.Rated;
    if (Battleground* bgTemplate = sBattlegroundMgr->GetBattlegroundTemplate(params.Map))
        record.Map = bgTemplate->GetName();

    record.Outcome = "failed";
    record.Reason = error;
    record.FailedStage = "resolve";
    std::array<std::string const*, 2> const specs = {{&params.SideA, &params.SideB}};
    for (size_t index = 0; index < record.Sides.size(); ++index)
    {
        PvpTestSideRecord& side = record.Sides[index];
        side.Label = *specs[index];
        side.Side = index == 0 ? 'A' : 'B';
        side.Faction = index == 0 ? "alliance" : "horde";
        if (side.Label.find(',') == std::string::npos)
            continue;  // an arena team name: its members were not resolved

        for (std::string name : Split(side.Label, ','))
        {
            PvpTestBotRecord bot;
            bot.Name = name;
            ObjectGuid const guid =
                normalizePlayerName(name) ? sCharacterCache->GetCharacterGuidByName(name) : ObjectGuid::Empty;
            if (CharacterCacheEntry const* entry =
                    guid.IsEmpty() ? nullptr : sCharacterCache->GetCharacterCacheByGuid(guid))
            {
                bot.Guid = guid.GetCounter();
                bot.ClassId = entry->Class;
                bot.RaceId = entry->Race;
                bot.Level = entry->Level;
            }

            side.Bots.push_back(std::move(bot));
        }
    }

    return record;
}

// characters.equipmentCache: "<itemId> <enchant>" for each equipment slot; the sum of the items' item levels
uint32 EquipmentItemLevel(std::string const& cache)
{
    std::vector<std::string> const tokens = Split(cache, ' ');
    uint32 total = 0;
    for (size_t slot = 0; slot < EQUIPMENT_SLOT_END && slot * 2 < tokens.size(); ++slot)
    {
        Optional<uint32> const itemId = Acore::StringTo<uint32>(tokens[slot * 2]);
        ItemTemplate const* proto = itemId && *itemId ? sObjectMgr->GetItemTemplate(*itemId) : nullptr;
        if (proto)
            total += proto->ItemLevel;
    }

    return total;
}

// An online bot with a real player, or without an AI, is left out of a draw
bool IsFreeOfRealPlayers(ObjectGuid const& guid)
{
    if (Player* player = ObjectAccessor::FindConnectedPlayer(guid))
    {
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
        if (!botAI || botAI->HasGameClientMaster())
            return false;
    }

    return true;
}

// The comps draw (PvpTestRoster::DrawComp): a slot short of free bots sets the plan's wait reason and the draw gives
// no roster.
bool DrawCompRoster(PvpTestPlan& plan, std::set<ObjectGuid> const& inUse, PvpTestArenaParams& params)
{
    std::vector<PvpTestCompSlot> const& comp = plan.Comps[plan.Launched % plan.Comps.size()];
    std::vector<std::pair<PvpTestCandidate const*, PvpTestCandidate const*>> picks;
    plan.WaitReason =
        PvpTestRoster::DrawComp(comp, plan.CompCandidates, inUse, params.Seed, IsFreeOfRealPlayers, picks);
    if (!plan.WaitReason.empty())
        return false;

    for (size_t slot = 0; slot < picks.size(); ++slot)
    {
        PvpTestCandidate const* first = picks[slot].first;
        PvpTestCandidate const* second = picks[slot].second;
        params.SideA += params.SideA.empty() ? first->Name : "," + first->Name;
        params.SideB += params.SideB.empty() ? second->Name : "," + second->Name;
        params.CompA.push_back(PvpTestRoster::SlotText(comp[slot]));
        params.CompB.push_back(PvpTestRoster::SlotText(comp[slot]));
    }

    return true;
}
}  // namespace

char const* PoolName(PvpTestPool pool)
{
    switch (pool)
    {
        case PvpTestPool::Random:
            return "random";
        case PvpTestPool::Teams:
            return "teams";
        case PvpTestPool::Bots:
            return "bots";
        case PvpTestPool::Comps:
            return "comps";
    }

    return "unknown";
}

// The comps pool's candidates: the random bots of the plan's levels with their spec and equipment, from two queries
// when the plan starts (none while it runs). The spec follows AiFactory::GetPlayerSpecTab: the tab with the most points
// in the active talent spec (the first on a tie); without points the class default at the level cap, and below it no
// spec (the bot fills a slot of its class).
void LoadCompCandidates(PvpTestPlan& plan)
{
    struct Build
    {
        PvpTestCandidate Candidate;
        uint32 ActiveMask = 1;
        std::array<uint32, PvpTestRoster::TalentTabCount> Points = {};
    };

    PvpTestLevels const levels = LevelsOrCap(plan.Levels);
    uint32 const maxLevel = sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
    QueryResult characters = CharacterDatabase.Query(
        "SELECT guid, class, activeTalentGroup, equipmentCache, level FROM characters WHERE level BETWEEN {} AND {}",
        levels.Min, levels.Max);
    if (!characters)
        return;

    std::unordered_map<uint32, Build> builds;
    do
    {
        Field* fields = characters->Fetch();
        ObjectGuid const guid = ObjectGuid::Create<HighGuid::Player>(fields[0].Get<uint32>());
        std::string ignored;
        CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(guid);
        if (!entry || !CheckBot(guid, plan.Levels, ignored))
            continue;

        Build& build = builds[guid.GetCounter()];
        build.Candidate.Guid = guid;
        build.Candidate.Name = entry->Name;
        build.Candidate.ClassId = fields[1].Get<uint8>();
        build.ActiveMask = 1u << fields[2].Get<uint8>();
        build.Candidate.ItemLevel = EquipmentItemLevel(fields[3].Get<std::string>());
        build.Candidate.Level = entry->Level;
    } while (characters->NextRow());

    QueryResult talents = CharacterDatabase.Query(
        "SELECT t.guid, t.spell, t.specMask FROM character_talent t JOIN characters c ON c.guid = t.guid "
        "WHERE c.level BETWEEN {} AND {}",
        levels.Min, levels.Max);
    if (talents)
    {
        do
        {
            Field* fields = talents->Fetch();
            auto const itr = builds.find(fields[0].Get<uint32>());
            if (itr == builds.end() || !(itr->second.ActiveMask & fields[2].Get<uint8>()))
                continue;

            uint32 const spellId = fields[1].Get<uint32>();
            TalentSpellPos const* talentPos = GetTalentSpellPos(spellId);
            TalentEntry const* talentInfo = talentPos ? sTalentStore.LookupEntry(talentPos->talent_id) : nullptr;
            if (!talentInfo)
                continue;

            uint32 const* tabPages = GetTalentTabPages(itr->second.Candidate.ClassId);
            SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
            uint32 const rank = spellInfo ? spellInfo->GetRank() : 1;
            for (uint8 tab = 0; tab < PvpTestRoster::TalentTabCount; ++tab)
            {
                if (talentInfo->TalentTab == tabPages[tab])
                    itr->second.Points[tab] += rank;
            }
        } while (talents->NextRow());
    }

    for (auto& entry : builds)
    {
        Build& build = entry.second;
        bool const talented = build.Points[0] + build.Points[1] + build.Points[2] > 0;
        if (!talented && build.Candidate.Level < maxLevel)
        {
            plan.CompCandidates.push_back(std::move(build.Candidate));
            continue;
        }

        uint8 tab = 0;
        switch (build.Candidate.ClassId)
        {
            case CLASS_MAGE:
                tab = MAGE_TAB_FROST;
                break;
            case CLASS_PALADIN:
                tab = PALADIN_TAB_RETRIBUTION;
                break;
            case CLASS_PRIEST:
                tab = PRIEST_TAB_HOLY;
                break;
            case CLASS_WARLOCK:
                tab = WARLOCK_TAB_DEMONOLOGY;
                break;
            default:
                break;
        }

        if (talented)
        {
            tab = 0;
            for (uint8 other = 1; other < PvpTestRoster::TalentTabCount; ++other)
            {
                if (build.Points[other] > build.Points[tab])
                    tab = other;
            }
        }

        PvpTestRoster::SpecName const* spec = PvpTestRoster::FindSpecByTab(build.Candidate.ClassId, tab);
        if (!spec)
            continue;

        build.Candidate.Spec = spec->Engine;
        plan.CompCandidates.push_back(std::move(build.Candidate));
    }

    std::sort(plan.CompCandidates.begin(), plan.CompCandidates.end(),
              [](PvpTestCandidate const& first, PvpTestCandidate const& second) { return first.Guid < second.Guid; });
}

uint32 PvpTestMgr::ActivePlanJobs() const
{
    return static_cast<uint32>(std::count_if(_jobs.begin(), _jobs.end(), [](std::unique_ptr<PvpTestArenaJob> const& job)
                                             { return !job->GetPlanId().empty(); }));
}

// Fills the two sides of the next match from the pool, leaving out the bots in use and any bot with a real player.
// Returns false when the pool cannot give a roster now.
bool PvpTestMgr::DrawRoster(PvpTestPlan& plan, std::set<ObjectGuid> const& inUse, PvpTestArenaParams& params)
{
    if (plan.Pool == PvpTestPool::Comps)
        return DrawCompRoster(plan, inUse, params);

    if (plan.Pool == PvpTestPool::Teams)
    {
        size_t first = 0;
        size_t second = 0;
        if (!PvpTestRoster::DrawTeams(plan.Teams, inUse, params.Seed, first, second))
            return false;

        params.SideA = plan.Teams[first].Label;
        params.SideB = plan.Teams[second].Label;
        return true;
    }

    size_t const perSide = params.ArenaType;
    std::vector<ObjectGuid> const drawn =
        PvpTestRoster::DrawBots(plan.Candidates, inUse, perSide, params.Seed, IsFreeOfRealPlayers);
    if (drawn.empty())
        return false;

    for (size_t index = 0; index < perSide * 2; ++index)
    {
        CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(drawn[index]);
        if (!entry)
            return false;

        std::string& side = index < perSide ? params.SideA : params.SideB;
        side += side.empty() ? entry->Name : "," + entry->Name;
    }

    return true;
}

// Launches matches up to the concurrency cap; a pool that cannot give a free roster waits for a running match
bool PvpTestMgr::LaunchPlanMatch(std::string& error)
{
    PvpTestArenaParams params;
    params.Seed = _plan->SeedBase + _plan->Launched;
    params.Levels = _plan->Levels;
    if (!DrawRoster(*_plan, MembersInUse(), params))
        return false;

    // G0a: skill=<hi>:<lo>: side A is high on odd matches and low on even ones
    if (_plan->SkillHigh)
    {
        bool const sideAHigh = (_plan->Launched + 1) % 2 == 1;
        params.SkillA = sideAHigh ? _plan->SkillHigh : _plan->SkillLow;
        params.SkillB = sideAHigh ? _plan->SkillLow : _plan->SkillHigh;
    }

    params.TacticsA = _plan->TacticsA;
    params.TacticsB = _plan->TacticsB;
    params.TuneA = _plan->TuneA;
    params.TuneB = _plan->TuneB;
    params.WithoutA = _plan->WithoutA;
    params.WithoutB = _plan->WithoutB;
    params.Trace = _plan->Trace;
    params.PlanId = _plan->Id;
    params.PlanIndex = _plan->Launched + 1;
    params.MatchId = Acore::StringFormat("m-{}-{}", _plan->Id, params.PlanIndex);
    PvpTestSide sideA;
    PvpTestSide sideB;
    if (!ChooseMap(_plan->MapKey, params, error) || !PvpTestArenaJob::Resolve(params, sideA, sideB, error))
    {
        // C4, F2: the match counts as launched, finished and failed, leaves a record and the plan goes on
        ++_plan->Launched;
        ++_plan->Finished;
        ++_plan->Failed;
        PvpTestRecordWriter::Instance().Write(SetupFailureRecord(params, error));
        _lastResult = Acore::StringFormat("PVPTEST plan {} match {}: failed in stage resolve ({}), seed {}", _plan->Id,
                                          params.PlanIndex, error, params.Seed);
        LOG_INFO("playerbots", "{}", _lastResult);
        _plan->Recent.push_back(Acore::StringFormat("#{} failed", params.PlanIndex));
        while (_plan->Recent.size() > RecentOutcomeCount)
            _plan->Recent.pop_front();

        error.clear();
        return true;
    }

    ++_plan->Launched;
    std::unique_ptr<PvpTestArenaJob> job =
        std::make_unique<PvpTestArenaJob>(params, std::move(sideA), std::move(sideB), _plan->Issuer);
    LOG_INFO("playerbots", "{}", job->Describe());
    _jobs.push_back(std::move(job));
    return true;
}

// The plan tick, every 500 ms
void PvpTestMgr::UpdatePlan()
{
    PvpTestPlan& plan = *_plan;
    if (!plan.StopRequested && plan.EndedEarly.empty())
    {
        while (plan.Launched < plan.Total && ActivePlanJobs() < plan.Concurrency)
        {
            std::string error;
            uint32 const failedBefore = plan.Failed;
            if (LaunchPlanMatch(error))
            {
                // A launch error leaves a failed record; the next match waits for the next tick, so an error that
                // repeats cannot write the whole plan at once
                if (plan.Failed != failedBefore)
                    break;

                continue;
            }

            // No error means the free bots are short, which a running match will end
            if (!error.empty())
                plan.EndedEarly = error;
            else if (_jobs.empty() && plan.Pool != PvpTestPool::Comps)  // a short comp waits (WaitReason), not ends
                plan.EndedEarly = "the pool has no free roster for another match";

            break;
        }
    }

    bool const nothingMoreToLaunch = plan.StopRequested || !plan.EndedEarly.empty() || plan.Launched >= plan.Total;
    if (nothingMoreToLaunch && ActivePlanJobs() == 0)
        FinishPlan();
}

std::string PvpTestMgr::DescribePlan() const
{
    PvpTestPlan const& plan = *_plan;
    std::string recent;
    for (std::string const& outcome : plan.Recent)
        recent += recent.empty() ? outcome : "; " + outcome;

    return Acore::StringFormat(
        "PVPTEST plan {}: total {}, launched {}, finished {} (failed {}, stopped {}), active {}, concurrency {}, seed "
        "base {}, pool {}, map {}, level {}{}{}{}{}; last: {}; records: {}",
        plan.Id, plan.Total, plan.Launched, plan.Finished, plan.Failed, plan.Stopped, ActivePlanJobs(),
        plan.Concurrency, plan.SeedBase, PoolName(plan.Pool), plan.MapKey, LevelsText(LevelsOrCap(plan.Levels)),
        plan.SkillHigh ? Acore::StringFormat(", skill {}:{}", plan.SkillHigh, plan.SkillLow) : std::string(),
        plan.StopRequested ? " (stopped)" : "",
        plan.EndedEarly.empty() ? "" : " (ended early: " + plan.EndedEarly + ")",
        plan.WaitReason.empty() ? "" : " (waiting: " + plan.WaitReason + ")", recent.empty() ? "-" : recent,
        PvpTestRecordWriter::TodayFile());
}

void PvpTestMgr::FinishPlan()
{
    _lastPlan = DescribePlan();
    LOG_INFO("playerbots", "{}", _lastPlan);
    if (Player* issuer = ObjectAccessor::FindConnectedPlayer(_plan->Issuer))
        ChatHandler(issuer->GetSession()).SendSysMessage(_lastPlan);

    _plan.reset();
}
