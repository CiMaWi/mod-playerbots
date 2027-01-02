/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ArenaTeamFormation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

#include "ArenaTeam.h"
#include "ArenaTeamConfig.h"
#include "ArenaTeamMgr.h"
#include "BotArenaTeams.h"
#include "BotProfileMgr.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "Common.h"
#include "CompStrength.h"
#include "Config.h"
#include "Containers.h"
#include "LadderTeams.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "Random.h"
#include "RandomPlayerbotFactory.h"
#include "RandomPlayerbotMgr.h"
#include "SharedDefines.h"
#include "StringFormat.h"
#include "TeamActivity.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "WorldConfig.h"

namespace
{
// One summary line every this many passes
constexpr uint32 SummaryEveryPasses = 5;
constexpr uint32 PercentMax = 100;
constexpr char const* DefaultCompsFile = "comp-strength.json";
// A larger file is refused (today's is about 60 KB)
constexpr std::uintmax_t MaxCompsFileBytes = 16 * 1024 * 1024;
constexpr uint32 CompsCheckSeconds = 300;
constexpr size_t LineUpsShown = 3;
constexpr size_t SpecsShown = 6;
// The free bots one pass scores (a random draw): bounds its time on the world thread
constexpr size_t ScoredPerPass = 200;

std::array<ArenaType, 3> constexpr ArenaTypes{ARENA_TYPE_2v2, ARENA_TYPE_3v3, ARENA_TYPE_5v5};

uint32 LeaveChance(float percentile)
{
    ArenaTeamConfig const& options = sPlayerbotAIConfig.ArenaTeamOptions;
    return static_cast<uint32>(std::lround(PartnerRules::Lerp(static_cast<float>(options.LeaveChanceBottom),
                                                              static_cast<float>(options.LeaveChanceTop), percentile)));
}
}  // namespace

bool ArenaTeamFormation::IsActive()
{
    return sPlayerbotAIConfig.ArenaTeamOptions.FormationEnable && !sPlayerbotAIConfig.DeleteRandomBotArenaTeams;
}

uint32 ArenaTeamFormation::MaxRoster(uint32 type)
{
    switch (type)
    {
        case ARENA_TYPE_2v2:
            return sPlayerbotAIConfig.ArenaTeamOptions.MaxRoster2v2;
        case ARENA_TYPE_3v3:
            return sPlayerbotAIConfig.ArenaTeamOptions.MaxRoster3v3;
        default:
            return sPlayerbotAIConfig.ArenaTeamOptions.MaxRoster5v5;
    }
}

uint32 ArenaTeamFormation::MinRoster(uint32 type)
{
    return std::clamp<uint32>(sPlayerbotAIConfig.ArenaTeamOptions.MinMembers, type, MaxRoster(type));
}

void ArenaTeamFormation::Update(uint32 diff)
{
    // The line-up strengths (the ladder teams use them too) are read once the option is on, then again when the file
    // changes (a new fit)
    if (sPlayerbotAIConfig.ArenaTeamOptions.CompLearningEnable)
    {
        if (!_compsTried)
        {
            PLAYERBOT_CHECK_WORLD_THREAD("ArenaTeamFormation::LoadComps");
            _compsTried = true;
            _compsCheckTimer = 0;
            std::string message;
            LoadComps(message);
        }
        else
        {
            _compsCheckTimer += diff;
            if (_compsCheckTimer >= CompsCheckSeconds * IN_MILLISECONDS)
            {
                _compsCheckTimer = 0;
                PLAYERBOT_CHECK_WORLD_THREAD("ArenaTeamFormation::ReloadChangedComps");
                ReloadChangedComps();
            }
        }
    }

    if (!IsActive())
    {
        _timer = 0;
        return;
    }

    _timer += diff;
    if (_timer < sPlayerbotAIConfig.ArenaTeamOptions.UpdateSeconds * IN_MILLISECONDS)
        return;

    _timer = 0;
    PLAYERBOT_CHECK_WORLD_THREAD("ArenaTeamFormation::Update");
    RunPass();
}

void ArenaTeamFormation::RunPass()
{
    ++_pass;
    time_t const now = GetEpochTime().count();
    uint32 joinsLeft = sPlayerbotAIConfig.ArenaTeamOptions.RecruitsPerPass;
    BotArenaTeams& store = BotArenaTeams::Instance();
    store.Sweep();
    std::vector<Candidate> pool;
    bool poolBuilt = false;
    bool const logSummary = _pass % SummaryEveryPasses == 0;
    _percentiles.clear();
    std::vector<std::pair<ArenaType, std::vector<ArenaTeam*>>> typeTeams;

    for (ArenaType type : ArenaTypes)
    {
        store.NoteSpecs(type, ArenaTeamPurpose::World);
        std::vector<ArenaTeam*> teams = store.InMemory(type, ArenaTeamPurpose::World);
        if (teams.empty())
            continue;

        // The share of the type's world teams with a lower rating (0 bottom, 1 top)
        std::vector<uint32> ratings;
        ratings.reserve(teams.size());
        for (ArenaTeam const* team : teams)
            ratings.push_back(team->GetRating());

        std::sort(ratings.begin(), ratings.end());
        float const span = teams.size() > 1 ? static_cast<float>(teams.size() - 1) : 1.0f;
        for (ArenaTeam const* team : teams)
        {
            auto const lower = std::lower_bound(ratings.begin(), ratings.end(), team->GetRating());
            _percentiles[team->GetId()] = static_cast<float>(std::distance(ratings.begin(), lower)) / span;
        }

        typeTeams.emplace_back(type, std::move(teams));
    }

    // A team that lost since the last pass may lose a member; one still in a match waits for the next pass
    for (auto it = _lost.begin(); it != _lost.end();)
    {
        ArenaTeam* team = sArenaTeamMgr->GetArenaTeamById(*it);
        if (team && !TeamActivity::Instance().MayTake(team, TeamActivity::Use::Members))
        {
            ++it;
            continue;
        }

        it = _lost.erase(it);
        if (team)
            TryLeave(team, now);
    }

    // Teams below MinRoster fill up to it first (every type); then teams between it and the max roster may take one
    // more (RecruitAboveMinChance), so members keep leaving and joining after the login fill
    for (bool const aboveMin : {false, true})
    {
        for (auto const& [type, teams] : typeTeams)
        {
            uint32 const minRoster = MinRoster(type);
            uint32 const maxRoster = MaxRoster(type);
            for (ArenaTeam* team : teams)
            {
                if (!joinsLeft)
                    break;

                uint32 const size = team->GetMembersSize();
                if (size >= maxRoster || (size >= minRoster) != aboveMin)
                    continue;

                if (aboveMin && !WantsRecruitAboveMin(team, now))
                    continue;

                if (!poolBuilt)
                {
                    BuildPool(pool);
                    poolBuilt = true;
                }

                Recruit(team, pool, joinsLeft, now, aboveMin ? size + 1 : minRoster);
            }
        }
    }

    if (logSummary)
    {
        for (auto const& [type, teams] : typeTeams)
        {
            std::vector<uint32> rosterCounts(MaxRoster(type) + 1, 0);
            for (ArenaTeam const* team : teams)
                ++rosterCounts[std::min<size_t>(team->GetMembersSize(), rosterCounts.size() - 1)];

            std::string sizes;
            std::string counts;
            for (size_t size = 1; size < rosterCounts.size(); ++size)
            {
                sizes += (size > 1 ? "/" : "") + std::to_string(size);
                counts += (size > 1 ? "/" : "") + std::to_string(rosterCounts[size]);
            }

            LOG_INFO("playerbots", "Arena formation: {}v{} {} teams (roster {}: {}), since startup {} leaves, {} joins",
                     type, type, teams.size(), sizes, counts, _leaves, _joins);
        }

        for (std::string const& line : LineUpLines())
            LOG_INFO("playerbots", "Arena formation line-ups: {}", line);
    }
}

void ArenaTeamFormation::NoteLoss(uint32 teamId)
{
    if (IsActive() && BotArenaTeams::Instance().PurposeOf(teamId) == ArenaTeamPurpose::World)
        _lost.insert(teamId);
}

void ArenaTeamFormation::TryLeave(ArenaTeam* team, time_t now)
{
    uint32 const teamId = team->GetId();
    if (team->GetMembersSize() <= MinRoster(team->GetType()))
        return;

    auto const changed = _teamChangedAt.find(teamId);
    if (changed != _teamChangedAt.end() &&
        now < changed->second + sPlayerbotAIConfig.ArenaTeamOptions.MinTeamStaySeconds)
        return;

    // The leaver: the longest loss streak, then the most losses since joining, then random (skill plays no part)
    BotArenaTeams& store = BotArenaTeams::Instance();
    ObjectGuid leaverGuid;
    std::string leaverName;
    uint32 streak = 0;
    uint32 losses = 0;
    uint32 ties = 0;
    for (ArenaTeamMember const& member : team->GetMembers())
    {
        uint32 const memberStreak = store.LossStreak(member.Guid, teamId);
        uint32 const memberLosses = store.Losses(member.Guid, teamId);
        bool better = !leaverGuid || memberStreak > streak || (memberStreak == streak && memberLosses > losses);
        if (leaverGuid && memberStreak == streak && memberLosses == losses)
            better = urand(0, ties++) == 0;
        else if (better)
            ties = 1;

        if (better)
        {
            leaverGuid = member.Guid;
            leaverName = member.Name;
            streak = memberStreak;
            losses = memberLosses;
        }
    }

    if (!leaverGuid || streak < sPlayerbotAIConfig.ArenaTeamOptions.LossStreakToConsider)
        return;

    uint32 const chance = std::min(LeaveChance(LadderPercentile(teamId)), PercentMax);
    if (!chance || urand(1, PercentMax) > chance)
        return;

    Player* leaver = ObjectAccessor::FindConnectedPlayer(leaverGuid);
    if (!store.RemoveMember(team, leaverGuid))
        return;

    _leftTeam[leaverGuid.GetCounter()] = teamId;
    _teamChangedAt[teamId] = now;
    ++_leaves;
    LOG_INFO("playerbots", "Arena formation: {} left {} ({}v{}, rating {}, loss streak {}, chance {}%)", leaverName,
             team->GetName(), team->GetType(), team->GetType(), team->GetRating(), streak, chance);

    // An online leaver looks for another team at once (or founds one); an offline one at its next login. One below a
    // raised cap or of a class without a set any more stays without
    if (leaver && RandomPlayerbotFactory::IsEligibleForBotArenaTeam(leaver))
        RandomPlayerbotFactory::AssignBotToArenaTeamInternal(leaver, teamId);
}

void ArenaTeamFormation::BuildPool(std::vector<Candidate>& pool) const
{
    for (auto it = sRandomPlayerbotMgr.GetPlayerBotsBegin(); it != sRandomPlayerbotMgr.GetPlayerBotsEnd(); ++it)
    {
        Player* bot = it->second;
        // The cap and the class rule (GP17) are the eligibility's
        if (!bot || !bot->IsInWorld() || !RandomPlayerbotFactory::IsEligibleForBotArenaTeam(bot))
            continue;

        if (bot->InBattleground() || bot->InBattlegroundQueue() || bot->IsInCombat())
            continue;

        if (BotArenaTeams::IsTeamless(bot->GetGUID()) && !LadderTeams::Instance().Wants(bot) &&
            RandomPlayerbotFactory::WantsArenaTeam(bot))
            pool.push_back(Candidate{bot->GetGUID(), {}, LeftTeamOf(bot->GetGUID()), false});
    }

    Acore::Containers::RandomShuffle(pool);
    pool.resize(std::min(pool.size(), ScoredPerPass));
    BotArenaTeams& store = BotArenaTeams::Instance();
    for (Candidate& candidate : pool)
    {
        if (Player* bot = ObjectAccessor::FindConnectedPlayer(candidate.Guid))
            store.NoteSpec(bot);

        candidate.Partner = store.PartnerOf(candidate.Guid);
    }
}

bool ArenaTeamFormation::WantsRecruitAboveMin(ArenaTeam const* team, time_t now) const
{
    uint32 const chance = sPlayerbotAIConfig.ArenaTeamOptions.RecruitAboveMinChance;
    if (!chance)
        return false;

    // Not within MinTeamStaySeconds of the team's last join or leave
    auto const changed = _teamChangedAt.find(team->GetId());
    if (changed != _teamChangedAt.end() &&
        now < changed->second + sPlayerbotAIConfig.ArenaTeamOptions.MinTeamStaySeconds)
        return false;

    return urand(1, PercentMax) <= chance;
}

void ArenaTeamFormation::Recruit(ArenaTeam* team, std::vector<Candidate>& pool, uint32& joinsLeft, time_t now,
                                 uint32 target)
{
    CharacterCacheEntry const* captain = sCharacterCache->GetCharacterCacheByGuid(team->GetCaptain());
    if (!captain)
        return;

    TeamId const faction = Player::TeamIdForRace(captain->Race);
    uint32 const roster = std::min(target, MaxRoster(team->GetType()));
    BotArenaTeams const& store = BotArenaTeams::Instance();
    PartnerRules::Settings const settings = BotArenaTeams::Settings();
    CompStrength::SizeTable const* strengths = StrengthsOf(team->GetType());
    PartnerRules::Field const field = store.FieldOf(static_cast<uint8>(team->GetType()), ArenaTeamPurpose::World);

    while (joinsLeft && team->GetMembersSize() < roster)
    {
        PartnerRules::Team const rule = store.TeamOf(team, LadderPercentile(team->GetId()));
        std::vector<float> fits;
        for (Candidate const& candidate : pool)
        {
            Player* bot = candidate.Taken || candidate.LeftTeamId == team->GetId()
                              ? nullptr
                              : ObjectAccessor::FindConnectedPlayer(candidate.Guid);
            bool const possible = bot && bot->GetTeamId() == faction &&
                                  RandomPlayerbotFactory::SameArenaBracket(captain->Level, bot->GetLevel());
            fits.push_back(possible ? PartnerRules::Score(rule, candidate.Partner, strengths, field, settings)
                                    : PartnerRules::Unfit);
        }

        size_t const pick = PartnerRules::Pick(fits, rule.Percentile, settings, frand(0.0f, 1.0f));
        if (pick >= pool.size())
            return;

        Candidate& candidate = pool[pick];
        candidate.Taken = true;
        Player* bot = ObjectAccessor::FindConnectedPlayer(candidate.Guid);
        if (!bot || !team->AddMember(candidate.Guid))
            continue;

        OnJoined(bot, team, now);
        --joinsLeft;
    }
}

bool ArenaTeamFormation::JoinBestTeam(Player* bot, std::vector<ArenaTeam*> const& candidates, uint32 excludedTeamId)
{
    PLAYERBOT_CHECK_WORLD_THREAD("ArenaTeamFormation::JoinBestTeam");

    // Teams short of members first; among them the bot picks by fit, a good team more often than a poor one
    BotArenaTeams& store = BotArenaTeams::Instance();
    store.NoteSpec(bot);
    PartnerRules::Partner const partner = store.PartnerOf(bot->GetGUID());
    PartnerRules::Settings const settings = BotArenaTeams::Settings();
    float const skill = static_cast<float>(BotProfileMgr::instance().Percentile(bot->GetGUID().GetCounter()));
    std::map<uint32, PartnerRules::Field> fields;
    uint32 const leftTeamId = LeftTeamOf(bot->GetGUID());
    for (bool const isShort : {true, false})
    {
        std::vector<float> fits;
        for (ArenaTeam* team : candidates)
        {
            float fit = PartnerRules::Unfit;
            uint32 const type = team->GetType();
            if (team->GetId() != excludedTeamId && team->GetId() != leftTeamId &&
                (team->GetMembersSize() < MinRoster(type)) == isShort)
            {
                auto it = fields.find(type);
                if (it == fields.end())
                    it = fields.emplace(type, store.FieldOf(static_cast<uint8>(type), ArenaTeamPurpose::World)).first;

                fit = PartnerRules::Score(store.TeamOf(team, LadderPercentile(team->GetId())), partner,
                                          StrengthsOf(type), it->second, settings);
            }

            fits.push_back(fit);
        }

        for (;;)
        {
            size_t const pick = PartnerRules::Pick(fits, skill, settings, frand(0.0f, 1.0f));
            if (pick >= candidates.size())
                break;

            fits[pick] = PartnerRules::Unfit;
            ArenaTeam* team = candidates[pick];
            if (!team->AddMember(bot->GetGUID()))
                continue;

            OnJoined(bot, team, GetEpochTime().count());
            return true;
        }
    }

    return false;
}

void ArenaTeamFormation::OnJoined(Player* bot, ArenaTeam* team, time_t now)
{
    BotArenaTeams& store = BotArenaTeams::Instance();
    std::string strength;
    if (CompStrength::SizeTable const* strengths = StrengthsOf(team->GetType()))
    {
        std::vector<std::string> others;
        for (ArenaTeamMember const& member : team->GetMembers())
            if (member.Guid != bot->GetGUID())
                others.push_back(store.SpecOf(member.Guid));

        strength = Acore::StringFormat(
            ", adds strength {:+.3f} at percentile {:.2f}",
            CompStrength::AddedStrength(*strengths, team->GetType(), others, store.SpecOf(bot->GetGUID())),
            LadderPercentile(team->GetId()));
    }

    store.OnJoined(bot->GetGUID(), team->GetId());
    _teamChangedAt[team->GetId()] = now;
    ++_joins;
    LOG_INFO("playerbots", "Arena formation: {} joined {} ({}v{}, rating {}, roster {}{})", bot->GetName(),
             team->GetName(), team->GetType(), team->GetType(), team->GetRating(), team->GetMembersSize(), strength);
}

void ArenaTeamFormation::OnFounded(Player* bot, ArenaTeam const* team)
{
    _teamChangedAt[team->GetId()] = GetEpochTime().count();
    LOG_INFO("playerbots", "Arena formation: {} founded {} ({}v{})", bot->GetName(), team->GetName(), team->GetType(),
             team->GetType());
}

CompStrength::SizeTable const* ArenaTeamFormation::StrengthsOf(uint32 size) const
{
    if (!CompStrengthOn())
        return nullptr;

    auto const it = _comps->Sizes.find(size);
    return it != _comps->Sizes.end() ? &it->second : nullptr;
}

bool ArenaTeamFormation::CompStrengthOn() const
{
    return sPlayerbotAIConfig.ArenaTeamOptions.CompLearningEnable && _comps &&
           _comps->LevelCap == sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
}

std::string ArenaTeamFormation::CompsPath()
{
    std::string const& file = sPlayerbotAIConfig.ArenaTeamOptions.CompLearningFile;
    std::string const name = file.empty() ? std::string(DefaultCompsFile) : file;
    return std::filesystem::path(name).is_absolute() ? name : sConfigMgr->GetConfigPath() + name;
}

void ArenaTeamFormation::ReloadChangedComps()
{
    std::string const path = CompsPath();
    std::error_code error;
    std::filesystem::file_time_type const stamp = std::filesystem::last_write_time(path, error);
    // A missing file keeps the table; an unchanged one is not read again (also not after a failed read)
    if (error || (path == _compsStampPath && static_cast<int64>(stamp.time_since_epoch().count()) == _compsStamp))
        return;

    std::string message;
    LoadComps(message);
}

bool ArenaTeamFormation::LoadComps(std::string& message)
{
    std::string const path = CompsPath();
    // The stamp before the read: a file replaced during it is read again at the next check
    std::error_code fileError;
    std::filesystem::file_time_type const stamp = std::filesystem::last_write_time(path, fileError);
    _compsStampPath = fileError ? std::string() : path;
    _compsStamp = fileError ? 0 : static_cast<int64>(stamp.time_since_epoch().count());
    std::uintmax_t const size = std::filesystem::file_size(path, fileError);
    if (!fileError && size > MaxCompsFileBytes)
    {
        message = Acore::StringFormat("{} has {} bytes, more than {} ({})", path, size, MaxCompsFileBytes,
                                      _comps ? "the previous strengths stay" : "class synergy alone speaks");
        LOG_WARN("playerbots", "Arena formation: {}", message);
        return false;
    }

    std::ifstream in(path, std::ios::binary);
    if (!in)
    {
        message = Acore::StringFormat("cannot read {} ({})", path,
                                      _comps ? "the previous strengths stay" : "class synergy alone speaks");
        LOG_WARN("playerbots", "Arena formation: {}", message);
        return false;
    }

    std::stringstream buffer;
    buffer << in.rdbuf();
    auto table = std::make_shared<CompStrength::Table>();
    std::string error;
    if (!CompStrength::Parse(buffer.str(), *table, error))
    {
        message = Acore::StringFormat("{}: {} ({})", path, error,
                                      _comps ? "the previous strengths stay" : "class synergy alone speaks");
        LOG_WARN("playerbots", "Arena formation: {}", message);
        return false;
    }

    std::string sizes;
    for (auto const& [size, own] : table->Sizes)
        sizes += Acore::StringFormat(", {}v{}: {} specs and {} pairs of {} matches", size, size, own.Specs.size(),
                                     own.Pairs.size(), own.Matches);

    _comps = std::move(table);
    _compsSource = path;
    uint32 const cap = sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
    message = Acore::StringFormat("line-up strengths of {} (build {}, {}) for level {}{}{}", path, _comps->Build,
                                  _comps->GeneratedAt, _comps->LevelCap, sizes,
                                  _comps->LevelCap == cap ? "" : ": not used, the cap is another");
    LOG_INFO("playerbots", "Arena formation: {}", message);
    return true;
}

std::vector<std::string> ArenaTeamFormation::LineUpLines() const
{
    BotArenaTeams const& store = BotArenaTeams::Instance();
    std::vector<std::string> lines;
    for (ArenaType type : ArenaTypes)
    {
        for (ArenaTeamPurpose const purpose : {ArenaTeamPurpose::Ladder, ArenaTeamPurpose::World})
        {
            std::vector<ArenaTeam*> const teams = store.InMemory(type, purpose);
            if (teams.empty())
                continue;

            std::map<std::string, uint32> counts;
            for (ArenaTeam* team : teams)
                ++counts[PartnerRules::LineUp(store.SpecsOf(team))];

            std::vector<std::pair<uint32, std::string>> ranked;
            for (auto const& [key, count] : counts)
                ranked.emplace_back(count, key);

            std::sort(ranked.begin(), ranked.end(), [](auto const& a, auto const& b)
                      { return a.first != b.first ? a.first > b.first : a.second < b.second; });
            std::string top;
            for (size_t i = 0; i < std::min(ranked.size(), LineUpsShown); ++i)
                top += Acore::StringFormat("{}{} {}", top.empty() ? "" : ", ", ranked[i].second, ranked[i].first);

            lines.push_back(Acore::StringFormat("{}v{} {}: {} teams, {} line-ups; most: {}", type, type,
                                                BotArenaTeams::PurposeName(purpose), teams.size(), counts.size(), top));
        }
    }

    return lines;
}

float ArenaTeamFormation::LadderPercentile(uint32 teamId) const
{
    auto const it = _percentiles.find(teamId);
    return it != _percentiles.end() ? it->second : 0.0f;
}

uint32 ArenaTeamFormation::LeftTeamOf(ObjectGuid guid) const
{
    auto const it = _leftTeam.find(guid.GetCounter());
    return it != _leftTeam.end() ? it->second : 0;
}

bool ArenaTeamFormation::ShouldRepick(Player* captain, ArenaTeam const* team) const
{
    if (!IsActive() || !sPlayerbotAIConfig.ArenaTeamOptions.RandomPair ||
        !sPlayerbotAIConfig.ArenaTeamOptions.RepickEachQueue)
        return false;

    if (team->GetMembersSize() <= team->GetType() || captain->InBattleground() || captain->InBattlegroundQueue())
        return false;

    return !IsPairFresh(team->GetId(), team->GetStats().SeasonGames);
}

bool ArenaTeamFormation::IsPairFresh(uint32 teamId, uint32 teamSeasonGames) const
{
    std::lock_guard<std::mutex> guard(_pairLock);
    auto const it = _pairFormedAtGames.find(teamId);
    return it != _pairFormedAtGames.end() && it->second == teamSeasonGames;
}

void ArenaTeamFormation::OnPairFormed(uint32 teamId, uint32 teamSeasonGames)
{
    std::lock_guard<std::mutex> guard(_pairLock);
    _pairFormedAtGames[teamId] = teamSeasonGames;
}

bool ArenaTeamFormation::HandleTeamsCommand(ChatHandler* handler, char const* /*args*/)
{
    ArenaTeamFormation const& formation = Instance();
    BotArenaTeams const& store = BotArenaTeams::Instance();
    handler->PSendSysMessage("Bot arena teams (formation {}):", IsActive() ? "on" : "off");
    uint32 shown = 0;
    for (ArenaType type : ArenaTypes)
    {
        for (ArenaTeamPurpose const purpose : {ArenaTeamPurpose::Ladder, ArenaTeamPurpose::World})
        {
            for (ArenaTeam* team : store.InMemory(type, purpose))
            {
                std::string roster;
                for (ArenaTeamMember const& member : team->GetMembers())
                {
                    uint32 const losses = member.SeasonGames - std::min(member.SeasonWins, member.SeasonGames);
                    roster += Acore::StringFormat("{}{}{} ({}, {}/{}, streak {})", roster.empty() ? "" : ", ",
                                                  member.Guid == team->GetCaptain() ? "*" : "", member.Name,
                                                  store.SpecOf(member.Guid), member.SeasonWins, losses,
                                                  store.LossStreak(member.Guid, team->GetId()));
                }

                handler->PSendSysMessage("#{} <{}> {} {}v{} rating {}, roster {}: {}", team->GetId(), team->GetName(),
                                         BotArenaTeams::PurposeName(purpose), type, type, team->GetRating(),
                                         team->GetMembersSize(), roster);
                ++shown;
            }
        }
    }

    handler->PSendSysMessage("{} teams (* = captain; W/L this season); since startup {} leaves, {} joins", shown,
                             formation._leaves, formation._joins);
    return true;
}

bool ArenaTeamFormation::HandleCompsCommand(ChatHandler* handler, char const* args)
{
    ArenaTeamFormation& formation = Instance();
    std::istringstream words(args ? args : "");
    std::string mode;
    words >> mode;

    if (mode == "reload")
    {
        PLAYERBOT_CHECK_WORLD_THREAD("ArenaTeamFormation::HandleCompsCommand");
        formation._compsTried = true;
        std::string message;
        formation.LoadComps(message);
        handler->PSendSysMessage("Arena comps: {}", message);
        return true;
    }

    if (mode == "on" || mode == "off")
    {
        PLAYERBOT_CHECK_WORLD_THREAD("ArenaTeamFormation::HandleCompsCommand");
        sPlayerbotAIConfig.ArenaTeamOptions.CompLearningEnable = mode == "on";
        handler->PSendSysMessage("Line-up strengths {} until the next start or config load", mode);
        return true;
    }

    if (mode == "selftest")
    {
        // GP17: the rated queues open in the cap's arena bracket (the arena maps' PvpDifficulty rows)
        uint32 failures = 0;
        constexpr std::array<std::pair<uint32, int32>, 3> CapBrackets = {{{60, 10}, {70, 12}, {80, 14}}};
        for (auto const& [cap, want] : CapBrackets)
        {
            int32 const bracket = RandomPlayerbotMgr::RatedArenaBracket(cap);
            handler->PSendSysMessage("rated arena bracket at cap {}: {} ({})", cap, bracket,
                                     bracket == want ? "ok" : "FAIL, want " + std::to_string(want));
            failures += bracket != want;
        }

        handler->PSendSysMessage("comps selftest: {} ({} failure(s))", failures ? "FAIL" : "PASS", failures);
        return true;
    }

    if (mode == "teams")
    {
        BotArenaTeams const& store = BotArenaTeams::Instance();
        uint32 shown = 0;
        for (ArenaType type : ArenaTypes)
        {
            CompStrength::SizeTable const* strengths = formation.StrengthsOf(type);
            for (ArenaTeamPurpose const purpose : {ArenaTeamPurpose::Ladder, ArenaTeamPurpose::World})
            {
                for (ArenaTeam* team : store.InMemory(type, purpose))
                {
                    std::vector<std::string> const specs = store.SpecsOf(team);
                    std::string const strength =
                        strengths ? Acore::StringFormat("{:+.3f}", CompStrength::Strength(*strengths, specs))
                                  : "unknown";
                    handler->PSendSysMessage("#{} <{}> {} {}v{} rating {}, percentile {:.2f}, strength {}: {}",
                                             team->GetId(), team->GetName(), BotArenaTeams::PurposeName(purpose), type,
                                             type, team->GetRating(), store.Percentile(team), strength,
                                             PartnerRules::LineUp(specs));
                    ++shown;
                }
            }
        }

        handler->PSendSysMessage("{} teams (strength: log odds against an average line-up)", shown);
        return true;
    }

    handler->PSendSysMessage(
        "Line-up strengths {} (option {}); file {}", formation.CompStrengthOn() ? "on" : "off",
        sPlayerbotAIConfig.ArenaTeamOptions.CompLearningEnable ? "on" : "off",
        formation._comps
            ? Acore::StringFormat("{}, build {}, level {}, {}", formation._compsSource, formation._comps->Build,
                                  formation._comps->LevelCap, formation._comps->GeneratedAt)
            : "not loaded (" + CompsPath() + "; .playerbots arena comps reload)");
    if (formation._comps)
    {
        for (auto const& [size, own] : formation._comps->Sizes)
        {
            std::vector<std::pair<float, std::string>> ranked;
            for (auto const& [name, value] : own.Specs)
                ranked.emplace_back(value, name);

            std::sort(ranked.rbegin(), ranked.rend());
            std::string best;
            for (size_t i = 0; i < std::min(ranked.size(), SpecsShown); ++i)
                best +=
                    Acore::StringFormat("{}{} {:+.2f}", best.empty() ? "" : ", ", ranked[i].second, ranked[i].first);

            handler->PSendSysMessage("{}v{}: {} matches, {} pairs; strongest: {}", size, size, own.Matches,
                                     own.Pairs.size(), best);
        }
    }

    for (std::string const& line : formation.LineUpLines())
        handler->PSendSysMessage("Bot teams {}", line);

    return true;
}
