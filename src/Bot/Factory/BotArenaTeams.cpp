/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BotArenaTeams.h"

#include <algorithm>
#include <cctype>

#include "AiFactory.h"
#include "ArenaTeam.h"
#include "ArenaTeamConfig.h"
#include "ArenaTeamFormation.h"
#include "ArenaTeamMgr.h"
#include "Battleground.h"
#include "BotProfileMgr.h"
#include "BotRowStore.h"
#include "CharacterCache.h"
#include "DatabaseEnv.h"
#include "Group.h"
#include "LadderConfig.h"
#include "LadderMgr.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotOperations.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"
#include "PlayerbotsDatabase.h"
#include "PvpTestRecord.h"
#include "Random.h"
#include "StringFormat.h"
#include "TeamActivity.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "World.h"

namespace
{
struct ArenaRow
{
    std::string Spec;
    uint32 TeamId = 0;
    uint32 LossStreak = 0;
    uint32 Losses = 0;
};

struct ArenaRowPolicy
{
    static char const* Name() { return "arena"; }

    // The spec is one of AiFactory::GetPlayerSpecName's words behind a class name, so it needs no escaping
    static void Save(uint32 guid, ArenaRow const& row)
    {
        PlayerbotsDatabase.Execute(Acore::StringFormat(
            "REPLACE INTO playerbots_bot_arena (guid, spec, team_id, loss_streak, losses) VALUES "
            "({}, '{}', {}, {}, {})",
            guid, row.Spec, row.TeamId, std::min<uint32>(row.LossStreak, 65535), std::min<uint32>(row.Losses, 65535)));
    }
};

using ArenaRows = BotRowStore<ArenaRow, ArenaRowPolicy>;

ArenaRows& Rows() { return ArenaRows::Instance(); }

std::string LowerClass(uint8 cls)
{
    std::string name = PvpTestRecordWriter::ClassName(cls);
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return name;
}

bool IsRandomBotAccount(ObjectGuid guid)
{
    uint32 const account = sCharacterCache->GetCharacterAccountIdByGuid(guid);
    return account && sPlayerbotAIConfig.IsInRandomAccountList(account);
}
}  // namespace

void BotArenaTeams::Load()
{
    if (_loaded)
        return;

    _loaded = true;
    uint32 const start = getMSTime();
    uint32 bots = 0;
    if (QueryResult result =
            PlayerbotsDatabase.Query("SELECT guid, spec, team_id, loss_streak, losses FROM playerbots_bot_arena"))
    {
        do
        {
            Field* fields = result->Fetch();
            Rows().LoadRow(fields[0].Get<uint32>(), {fields[1].Get<std::string>(), fields[2].Get<uint32>(),
                                                     fields[3].Get<uint16>(), fields[4].Get<uint16>()});
            ++bots;
        } while (result->NextRow());
    }

    Rows().RegisterForget();
    if (QueryResult result = PlayerbotsDatabase.Query("SELECT team_id, type, purpose FROM playerbots_arena_team"))
    {
        do
        {
            Field* fields = result->Fetch();
            _teams[fields[0].Get<uint32>()] = {fields[1].Get<uint8>(),
                                               static_cast<ArenaTeamPurpose>(fields[2].Get<uint8>())};
        } while (result->NextRow());
    }

    if (_teams.empty())
        FillFromShapes();
    else
        std::erase_if(_teams,
                      [](auto const& entry)
                      {
                          if (sArenaTeamMgr->GetArenaTeamById(entry.first))
                              return false;

                          PlayerbotsDatabase.Execute(
                              Acore::StringFormat("DELETE FROM playerbots_arena_team WHERE team_id = {}", entry.first));
                          return true;
                      });

    LOG_INFO("server.loading", ">> Bot arena teams: {} with a purpose, {} bots' rows, in {} ms", _teams.size(), bots,
             GetMSTimeDiffToNow(start));
}

// The shapes of the teams made before the purposes were kept: with a ladder role a pair of random bots at the level cap
// in no other team is a ladder team, every other team of random bots lives in the world
void BotArenaTeams::FillFromShapes()
{
    uint32 const maxLevel = sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
    bool const ladder = sPlayerbotAIConfig.Ladder.Role != LADDER_ROLE_OFF;
    for (auto const& [id, team] : sArenaTeamMgr->GetArenaTeams())
    {
        bool const bots = std::all_of(team->GetMembers().begin(), team->GetMembers().end(),
                                      [](ArenaTeamMember const& member) { return IsRandomBotAccount(member.Guid); });
        if (!bots || !IsRandomBotAccount(team->GetCaptain()))
            continue;

        bool pair = ladder && team->GetType() == ARENA_TYPE_2v2 && team->GetMembersSize() == 2;
        for (ArenaTeamMember const& member : team->GetMembers())
        {
            CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(member.Guid);
            pair = pair && entry && entry->Level >= maxLevel &&
                   std::count(entry->ArenaTeamId.begin(), entry->ArenaTeamId.end(), 0u) + 1 ==
                       static_cast<std::ptrdiff_t>(entry->ArenaTeamId.size());
        }

        SetPurpose(team, pair ? ArenaTeamPurpose::Ladder : ArenaTeamPurpose::World);
    }
}

void BotArenaTeams::Save(uint32 teamId, TeamRow const& row) const
{
    PlayerbotsDatabase.Execute(
        Acore::StringFormat("REPLACE INTO playerbots_arena_team (team_id, type, purpose) VALUES ({}, {}, {})", teamId,
                            static_cast<uint32>(row.Type), static_cast<uint32>(row.Purpose)));
}

ArenaTeamPurpose BotArenaTeams::PurposeOf(uint32 teamId) const
{
    auto const it = _teams.find(teamId);
    return it != _teams.end() ? it->second.Purpose : ArenaTeamPurpose::None;
}

void BotArenaTeams::SetPurpose(ArenaTeam const* team, ArenaTeamPurpose purpose)
{
    TeamRow const row{static_cast<uint8>(team->GetType()), purpose};
    _teams[team->GetId()] = row;
    Save(team->GetId(), row);
}

void BotArenaTeams::Forget(uint32 teamId)
{
    if (_teams.erase(teamId))
        PlayerbotsDatabase.Execute(Acore::StringFormat("DELETE FROM playerbots_arena_team WHERE team_id = {}", teamId));
}

void BotArenaTeams::ForgetAll()
{
    _teams.clear();
    PlayerbotsDatabase.Execute("DELETE FROM playerbots_arena_team");
}

void BotArenaTeams::Sweep()
{
    LadderMgr const& ladder = LadderMgr::Instance();
    if (ladder.IsHostedOnly())
        return;

    TeamActivity const& activity = TeamActivity::Instance();
    std::vector<uint32> gone;
    for (auto const& [teamId, row] : _teams)
        if (!sArenaTeamMgr->GetArenaTeamById(teamId) && !ladder.IsAwayTeam(teamId) && !activity.IsMoving(teamId))
            gone.push_back(teamId);

    for (uint32 const teamId : gone)
        Forget(teamId);

    // A deleted character leaves its team without the hand-over
    std::vector<ArenaTeam*> headless;
    for (auto const& [teamId, row] : _teams)
        if (ArenaTeam* team = sArenaTeamMgr->GetArenaTeamById(teamId);
            team && !activity.IsMoving(teamId) && !team->IsMember(team->GetCaptain()))
            headless.push_back(team);

    for (ArenaTeam* team : headless)
    {
        if (ObjectGuid const captain = Successor(team, ObjectGuid::Empty))
            team->SetCaptain(captain);
        else
            End(team);
    }
}

void BotArenaTeams::End(ArenaTeam* team)
{
    LOG_INFO("playerbots", "Bot arena team {} <{}> ends: no member is left", team->GetId(), team->GetName());
    Forget(team->GetId());
    team->Disband(nullptr);
    delete team;
}

char const* BotArenaTeams::PurposeName(ArenaTeamPurpose purpose)
{
    switch (purpose)
    {
        case ArenaTeamPurpose::Ladder:
            return "ladder";
        case ArenaTeamPurpose::World:
            return "world";
        default:
            return "none";
    }
}

uint32 BotArenaTeams::Count(uint8 type, ArenaTeamPurpose purpose) const
{
    return static_cast<uint32>(std::count_if(_teams.begin(), _teams.end(), [type, purpose](auto const& entry)
                                             { return entry.second.Type == type && entry.second.Purpose == purpose; }));
}

std::vector<ArenaTeam*> BotArenaTeams::InMemory(uint8 type, ArenaTeamPurpose purpose) const
{
    std::vector<ArenaTeam*> teams;
    for (auto const& [teamId, row] : _teams)
        if (row.Type == type && row.Purpose == purpose)
            if (ArenaTeam* team = sArenaTeamMgr->GetArenaTeamById(teamId))
                teams.push_back(team);

    std::sort(teams.begin(), teams.end(), [](ArenaTeam* a, ArenaTeam* b) { return a->GetId() < b->GetId(); });
    return teams;
}

uint32 BotArenaTeams::Wanted(uint8 type, ArenaTeamPurpose purpose)
{
    bool const ladder = purpose == ArenaTeamPurpose::Ladder;
    if (ladder && sPlayerbotAIConfig.Ladder.Role != LADDER_ROLE_MAIN)
        return 0;

    switch (type)
    {
        case ARENA_TYPE_2v2:
            return ladder ? sPlayerbotAIConfig.Ladder.Teams2v2 : sPlayerbotAIConfig.RandomBotArenaTeam2v2Count;
        case ARENA_TYPE_3v3:
            return ladder ? sPlayerbotAIConfig.Ladder.Teams3v3 : sPlayerbotAIConfig.RandomBotArenaTeam3v3Count;
        default:
            return ladder ? sPlayerbotAIConfig.Ladder.Teams5v5 : sPlayerbotAIConfig.RandomBotArenaTeam5v5Count;
    }
}

float BotArenaTeams::Percentile(ArenaTeam const* team) const
{
    uint32 teams = 0;
    uint32 lower = 0;
    for (ArenaTeam const* other : InMemory(static_cast<uint8>(team->GetType()), PurposeOf(team->GetId())))
    {
        ++teams;
        lower += other->GetRating() < team->GetRating();
    }

    return teams > 1 ? static_cast<float>(lower) / static_cast<float>(teams - 1) : 0.0f;
}

void BotArenaTeams::NoteSpec(Player* bot)
{
    std::string const spec = AiFactory::GetPlayerSpecName(bot);
    if (spec.empty() || !IsRandomBotAccount(bot->GetGUID()))
        return;

    uint32 const low = bot->GetGUID().GetCounter();
    std::string const name = LowerClass(bot->getClass()) + "/" + spec;
    if (Rows().Read(low, false, [&name](ArenaRow const& row) { return row.Spec == name; }))
        return;

    Rows().Replace(low,
                   [&name](ArenaRow const* row)
                   {
                       ArenaRow next = row ? *row : ArenaRow();
                       next.Spec = name;
                       return next;
                   });
}

void BotArenaTeams::NoteSpecs(uint8 type, ArenaTeamPurpose purpose)
{
    for (ArenaTeam* team : InMemory(type, purpose))
        for (ArenaTeamMember const& member : team->GetMembers())
            if (Player* player = ObjectAccessor::FindConnectedPlayer(member.Guid))
                NoteSpec(player);
}

std::string BotArenaTeams::SpecOf(ObjectGuid guid) const
{
    std::string const stored =
        Rows().Read(guid.GetCounter(), std::string(), [](ArenaRow const& row) { return row.Spec; });
    if (!stored.empty())
        return stored;

    CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(guid);
    return entry ? LowerClass(entry->Class) : "";
}

PartnerRules::Partner BotArenaTeams::PartnerOf(ObjectGuid guid) const
{
    PartnerRules::Partner partner;
    partner.Spec = SpecOf(guid);
    partner.SkillKnown = LookupBotSkill(guid.GetCounter(), partner.Skill);
    return partner;
}

std::vector<std::string> BotArenaTeams::SpecsOf(ArenaTeam* team) const
{
    std::vector<std::string> specs;
    for (ArenaTeamMember const& member : team->GetMembers())
        specs.push_back(SpecOf(member.Guid));

    return specs;
}

PartnerRules::Team BotArenaTeams::TeamOf(ArenaTeam* team, float percentile) const
{
    PartnerRules::Team out;
    out.Size = team->GetType();
    out.Percentile = percentile;
    out.HealerExpected = PartnerRules::HealerExpected(out.Size, team->GetId());
    for (ArenaTeamMember const& member : team->GetMembers())
        out.Members.push_back(PartnerOf(member.Guid));

    return out;
}

PartnerRules::Field BotArenaTeams::FieldOf(uint8 type) const
{
    PartnerRules::Field field;
    uint32 teams = 0;
    for (ArenaTeamPurpose const purpose : {ArenaTeamPurpose::Ladder, ArenaTeamPurpose::World})
    {
        teams += std::max(Count(type, purpose), Wanted(type, purpose));
        for (ArenaTeam* team : InMemory(type, purpose))
            field.Add(SpecsOf(team), type);
    }

    field.LineUpCap = PartnerRules::LineUpCap(teams);
    return field;
}

PartnerRules::Settings BotArenaTeams::Settings()
{
    ArenaTeamConfig const& options = sPlayerbotAIConfig.ArenaTeamOptions;
    PartnerRules::Settings settings;
    settings.ToleranceBottom = static_cast<float>(options.ToleranceBottom);
    settings.ToleranceTop = static_cast<float>(options.ToleranceTop);
    settings.SynergyWeight = options.SynergyWeight;
    settings.StrengthWeightBottom = options.CompLearningWeightBottom;
    settings.StrengthWeightTop = options.CompLearningWeightTop;
    settings.TemperatureBottom = options.CompLearningTemperatureBottom;
    settings.TemperatureTop = options.CompLearningTemperatureTop;
    return settings;
}

bool BotArenaTeams::IsTeamless(ObjectGuid guid)
{
    Player* player = ObjectAccessor::FindConnectedPlayer(guid);
    for (uint8 slot = ARENA_SLOT_2v2; slot <= ARENA_SLOT_5v5; ++slot)
        if (sCharacterCache->GetCharacterArenaTeamIdByGuid(guid, slot) || (player && player->GetArenaTeamId(slot)))
            return false;

    return true;
}

void BotArenaTeams::OnJoined(ObjectGuid guid, uint32 teamId)
{
    if (Player* player = ObjectAccessor::FindConnectedPlayer(guid))
        NoteSpec(player);

    Rows().Replace(guid.GetCounter(),
                   [teamId](ArenaRow const* row) { return ArenaRow{row ? row->Spec : std::string(), teamId, 0, 0}; });
}

void BotArenaTeams::QueueMatchEnd(Battleground* bg, TeamId winner)
{
    if (!bg->isArena() || !bg->isRated() || winner == TEAM_NEUTRAL)
        return;

    std::vector<MatchPlayer> players;
    for (auto const& [guid, player] : bg->GetPlayers())
    {
        TeamId const side = player->GetBgTeamId();
        if (side < PVP_TEAMS_COUNT && GET_PLAYERBOT_AI(player))
            players.push_back({guid, bg->GetArenaTeamIdForTeam(side), side == winner});
    }

    if (!players.empty())
        PlayerbotWorldThreadProcessor::instance().QueueOperation(
            std::make_unique<ArenaMatchEndOperation>(std::move(players)));
}

void BotArenaTeams::OnMatchEnd(std::vector<MatchPlayer> const& players)
{
    PLAYERBOT_CHECK_WORLD_THREAD("BotArenaTeams::OnMatchEnd");
    for (MatchPlayer const& player : players)
    {
        ArenaTeam* team = sArenaTeamMgr->GetArenaTeamById(player.TeamId);
        if (!team || PurposeOf(player.TeamId) == ArenaTeamPurpose::None || !team->IsMember(player.Guid))
            continue;

        Rows().Replace(player.Guid.GetCounter(),
                       [&player](ArenaRow const* row)
                       {
                           ArenaRow next = row ? *row : ArenaRow();
                           if (next.TeamId != player.TeamId)
                               next = ArenaRow{next.Spec, player.TeamId, 0, 0};

                           next.LossStreak = player.Won ? 0 : next.LossStreak + 1;
                           next.Losses += player.Won ? 0 : 1;
                           return next;
                       });
        if (!player.Won)
            ArenaTeamFormation::Instance().NoteLoss(player.TeamId);
    }
}

uint32 BotArenaTeams::LossStreak(ObjectGuid guid, uint32 teamId) const
{
    return Rows().Read(guid.GetCounter(), 0u,
                       [teamId](ArenaRow const& row) { return row.TeamId == teamId ? row.LossStreak : 0u; });
}

uint32 BotArenaTeams::Losses(ObjectGuid guid, uint32 teamId) const
{
    return Rows().Read(guid.GetCounter(), 0u,
                       [teamId](ArenaRow const& row) { return row.TeamId == teamId ? row.Losses : 0u; });
}

ObjectGuid BotArenaTeams::Successor(ArenaTeam* team, ObjectGuid leaver)
{
    ObjectGuid best;
    bool bestOnline = false;
    uint32 bestStreak = 0;
    uint32 ties = 0;
    for (ArenaTeamMember const& member : team->GetMembers())
    {
        if (member.Guid == leaver)
            continue;

        bool const online = ObjectAccessor::FindConnectedPlayer(member.Guid) != nullptr;
        uint32 const streak = Instance().LossStreak(member.Guid, team->GetId());
        bool better = !best || (online && !bestOnline) || (online == bestOnline && streak < bestStreak);
        if (best && online == bestOnline && streak == bestStreak)
            better = urand(0, ++ties) == 0;
        else if (better)
            ties = 0;

        if (better)
        {
            best = member.Guid;
            bestOnline = online;
            bestStreak = streak;
        }
    }

    return best;
}

bool BotArenaTeams::RemoveMember(ArenaTeam* team, ObjectGuid guid)
{
    PLAYERBOT_CHECK_WORLD_THREAD("BotArenaTeams::RemoveMember");
    ObjectGuid const successor = Successor(team, guid);
    if (!successor)
    {
        End(team);
        return false;
    }

    if (guid == team->GetCaptain())
    {
        team->SetCaptain(successor);
        LOG_INFO("playerbots", "Bot arena team {} <{}>: {} is the new captain", team->GetId(), team->GetName(),
                 successor.ToString());
    }

    // Out of the team's standing arena group (the captain forms it again)
    if (Player* leaver = ObjectAccessor::FindConnectedPlayer(guid))
        if (Group* group = leaver->GetGroup(); group && team->IsMember(group->GetLeaderGUID()))
            group->RemoveMember(guid);

    team->DelMember(guid, true);
    return true;
}
