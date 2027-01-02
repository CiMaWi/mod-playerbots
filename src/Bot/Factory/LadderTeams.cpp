/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "LadderTeams.h"

#include <algorithm>
#include <cmath>

#include "ArenaTeam.h"
#include "ArenaTeamFormation.h"
#include "ArenaTeamMgr.h"
#include "BotArenaTeams.h"
#include "BotProfileMgr.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "Containers.h"
#include "ContentLocks.h"
#include "DatabaseEnv.h"
#include "KeptTeams.h"
#include "LadderConfig.h"
#include "LadderMgr.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Random.h"
#include "RandomPlayerbotFactory.h"
#include "RandomPlayerbotMgr.h"
#include "StringFormat.h"
#include "TeamActivity.h"
#include "ThreadCheck.h"
#include "World.h"
#include "WorldConfig.h"
#include "WorldSession.h"

namespace
{
constexpr uint32 CheckIntervalMs = 30 * IN_MILLISECONDS;
constexpr uint32 FoundPerCheck = 10;
// Checks in a row in which nobody fitted, before a team takes anyone: three minutes
constexpr uint32 RelaxAfterChecks = 6;
// Founders tried for one team before the check gives up on its size and faction
constexpr uint32 FounderTries = 5;
// The bots of a faction one check scores (a random draw, the online ones first): bounds its time on the world thread
constexpr size_t ScoredPerFaction = 120;
constexpr float AnySkill = 100.0f;
constexpr char const* OffText =
    "Ladder teams are off (needs Playerbots.Ladder.Role = 1 and Playerbots.Ladder.Teams2v2, Teams3v3 or Teams5v5)";

std::array<uint8, 3> constexpr Types{ARENA_TYPE_2v2, ARENA_TYPE_3v3, ARENA_TYPE_5v5};

uint8 MaxLevel() { return static_cast<uint8>(sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL)); }

uint32 Have(uint8 type) { return BotArenaTeams::Instance().Count(type, ArenaTeamPurpose::Ladder); }

uint32 Want(uint8 type) { return BotArenaTeams::Wanted(type, ArenaTeamPurpose::Ladder); }
}  // namespace

bool LadderTeams::IsOn() { return Want(ARENA_TYPE_2v2) || Want(ARENA_TYPE_3v3) || Want(ARENA_TYPE_5v5); }

std::vector<ArenaTeam*> LadderTeams::ShortTeams()
{
    std::vector<ArenaTeam*> teams;
    for (uint8 const type : Types)
        for (ArenaTeam* team : BotArenaTeams::Instance().InMemory(type, ArenaTeamPurpose::Ladder))
            if (team->GetMembersSize() < type && !TeamActivity::Instance().IsMoving(team->GetId()))
                teams.push_back(team);

    return teams;
}

bool LadderTeams::IsShort()
{
    return std::any_of(Types.begin(), Types.end(), [](uint8 type) { return Have(type) < Want(type); }) ||
           !ShortTeams().empty();
}

bool LadderTeams::Wants(Player* bot) const
{
    return _short && IsOn() && bot->GetLevel() >= MaxLevel() && IsFree(bot->GetGUID());
}

bool LadderTeams::IsFree(ObjectGuid guid)
{
    // GP17's one rule of a rated arena team: at the cap and a set of the class's own in an open PvP gear step
    CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(guid);
    if (!entry || !ContentLocks::ArenaTeamAllowed(ContentLocks::Current(), entry->Level, entry->Class, MaxLevel()) ||
        LadderMgr::Instance().IsAway(guid.GetCounter()))
        return false;

    if (!sPlayerbotAIConfig.IsInRandomAccountList(entry->AccountId) ||
        sRandomPlayerbotMgr.IsAddClassAccount(entry->AccountId))
        return false;

    if (sPlayerbotAIConfig.DisableDeathKnightLogin && entry->Class == CLASS_DEATH_KNIGHT)
        return false;

    if (!BotArenaTeams::IsTeamless(guid))
        return false;

    Player* player = ObjectAccessor::FindConnectedPlayer(guid);
    if (!player)
        return true;

    PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
    return botAI && !botAI->HasGameClientMaster();
}

// The core founds a team only with an online captain. For a team of offline bots, an online random bot below the
// level cap (never a ladder bot) founds it and leaves it at once
Player* LadderTeams::FindFounder(uint8 type)
{
    uint8 const slot = ArenaTeam::GetSlotByType(type);
    for (auto it = sRandomPlayerbotMgr.GetPlayerBotsBegin(); it != sRandomPlayerbotMgr.GetPlayerBotsEnd(); ++it)
    {
        Player* bot = it->second;
        if (!bot || !bot->IsInWorld() || !bot->GetSession() || bot->GetLevel() >= MaxLevel() || bot->GetGroup() ||
            bot->InBattleground() || bot->InBattlegroundQueue())
            continue;

        if (!sPlayerbotAIConfig.IsInRandomAccountList(bot->GetSession()->GetAccountId()) || bot->GetArenaTeamId(slot) ||
            sCharacterCache->GetCharacterArenaTeamIdByGuid(bot->GetGUID(), slot))
            continue;

        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        if (botAI && !botAI->HasGameClientMaster())
            return bot;
    }

    return nullptr;
}

void LadderTeams::Update(uint32 diff)
{
    if (_pending)
    {
        _queries.ProcessReadyCallbacks();
        return;
    }

    _timer += diff;
    if (_timer < CheckIntervalMs)
        return;

    _timer = 0;
    if (!IsOn())
        return;

    PLAYERBOT_CHECK_WORLD_THREAD("LadderTeams::Update");
    BotArenaTeams& store = BotArenaTeams::Instance();
    store.Sweep();
    for (uint8 const type : Types)
        store.NoteSpecs(type, ArenaTeamPurpose::Ladder);

    _short = IsShort();
    if (_short)
        Query();
}

void LadderTeams::Query()
{
    // Characters at the level cap in no arena team; the world thread filters them by the character cache
    _pending = true;
    std::string const sql = Acore::StringFormat(
        "SELECT c.guid FROM characters c LEFT JOIN arena_team_member m ON m.guid = c.guid "
        "WHERE c.level >= {} AND c.account <> 0 AND m.guid IS NULL",
        MaxLevel());
    _queries.AddCallback(
        CharacterDatabase.AsyncQuery(sql).WithCallback([this](QueryResult result) { OnCandidates(result); }));
}

void LadderTeams::OnCandidates(QueryResult result)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LadderTeams::OnCandidates");
    _pending = false;
    std::array<Pool, 2> pools;
    if (result)
    {
        do
        {
            ObjectGuid const guid = ObjectGuid::Create<HighGuid::Player>(result->Fetch()[0].Get<uint32>());
            if (!IsFree(guid))
                continue;

            TeamId const faction = Player::TeamIdForRace(sCharacterCache->GetCharacterCacheByGuid(guid)->Race);
            if (faction == TEAM_ALLIANCE || faction == TEAM_HORDE)
                pools[faction].Bots.push_back({guid, ObjectAccessor::FindConnectedPlayer(guid) != nullptr});
        } while (result->NextRow());
    }

    std::array<size_t, 2> const free{pools[TEAM_ALLIANCE].Bots.size(), pools[TEAM_HORDE].Bots.size()};
    BotArenaTeams& store = BotArenaTeams::Instance();
    for (Pool& pool : pools)
    {
        Acore::Containers::RandomShuffle(pool.Bots);
        std::stable_partition(pool.Bots.begin(), pool.Bots.end(), [](FreeBot const& bot) { return bot.Online; });
        pool.Bots.resize(std::min(pool.Bots.size(), ScoredPerFaction));
        for (FreeBot const& bot : pool.Bots)
        {
            if (Player* player = ObjectAccessor::FindConnectedPlayer(bot.Guid))
                store.NoteSpec(player);

            pool.Partners.push_back(store.PartnerOf(bot.Guid));
        }

        pool.Taken.assign(pool.Bots.size(), false);
    }

    uint32 const refilled = Refill(pools, false) + Refill(pools, true);
    uint32 founded = 0;
    // The size furthest from its number first, the factions in turn; a size nobody can found a team of any more is
    // left for the next check
    std::array<std::array<bool, 2>, 3> done{};
    size_t faction = urand(0, 1);
    while (founded < FoundPerCheck)
    {
        size_t next = Types.size();
        for (size_t i = 0; i < Types.size(); ++i)
        {
            if (Have(Types[i]) >= Want(Types[i]) || (done[i][0] && done[i][1]))
                continue;

            if (next == Types.size() || static_cast<uint64>(Have(Types[i])) * Want(Types[next]) <
                                            static_cast<uint64>(Have(Types[next])) * Want(Types[i]))
                next = i;
        }

        if (next == Types.size())
            break;

        if (done[next][faction])
            faction = 1 - faction;

        if (Found(next, faction, pools[faction], false) ||
            (MayRelax(next, faction) && Found(next, faction, pools[faction], true)))
            ++founded;
        else
            done[next][faction] = true;

        faction = 1 - faction;
    }

    _founded += founded;
    _refilled += refilled;
    _short = IsShort();
    for (std::array<Tries, 2>& size : _tries)
        for (Tries& tries : size)
        {
            // Nobody to choose from says nothing about the rules
            uint32 const stuck = tries.Fits || !_short ? 0 : tries.Stuck + tries.Failed;
            tries = {false, false, stuck};
        }

    _note = Acore::StringFormat(
        "last check: {} free bots at level {} ({} alliance, {} horde), {} members refilled, "
        "{} teams founded",
        free[TEAM_ALLIANCE] + free[TEAM_HORDE], MaxLevel(), free[TEAM_ALLIANCE], free[TEAM_HORDE], refilled, founded);
    if (refilled || founded)
        LOG_INFO("playerbots", "Ladder teams: {}; {}", CountsText(), _note);
}

std::vector<ObjectGuid> LadderTeams::Fill(PartnerRules::Team& team, Pool& pool, PartnerRules::Field const& field,
                                          bool relaxed)
{
    PartnerRules::Settings settings = BotArenaTeams::Settings();
    PartnerRules::Field const* rule = &field;
    PartnerRules::Field uncapped;
    if (relaxed)
    {
        settings.ToleranceBottom = AnySkill;
        settings.ToleranceTop = AnySkill;
        uncapped = field;
        uncapped.LineUpCap = 0;
        rule = &uncapped;
    }

    CompStrength::SizeTable const* strengths = ArenaTeamFormation::Instance().StrengthsOf(team.Size);
    auto const roll = [] { return frand(0.0f, 1.0f); };
    std::vector<ObjectGuid> joined;
    for (bool const onlineOnly : {true, false})
    {
        std::vector<bool> taken = pool.Taken;
        if (onlineOnly)
            for (size_t i = 0; i < taken.size(); ++i)
                taken[i] = taken[i] || !pool.Bots[i].Online;

        for (size_t const index : PartnerRules::Fill(team, pool.Partners, taken, strengths, *rule, settings, roll))
        {
            pool.Taken[index] = true;
            joined.push_back(pool.Bots[index].Guid);
        }
    }

    return joined;
}

// Teams with a free place take the partners that fit them; what they cannot fill now waits for the next check
uint32 LadderTeams::Refill(std::array<Pool, 2>& pools, bool relaxed)
{
    BotArenaTeams& store = BotArenaTeams::Instance();
    uint32 refilled = 0;
    for (ArenaTeam* team : ShortTeams())
    {
        CharacterCacheEntry const* captain = sCharacterCache->GetCharacterCacheByGuid(team->GetCaptain());
        TeamId const faction = captain ? Player::TeamIdForRace(captain->Race) : TEAM_NEUTRAL;
        if ((faction != TEAM_ALLIANCE && faction != TEAM_HORDE) ||
            !TeamActivity::Instance().MayTake(team, TeamActivity::Use::Members))
            continue;

        std::size_t const size = std::find(Types.begin(), Types.end(), team->GetType()) - Types.begin();
        if (size == Types.size() || (relaxed && !MayRelax(size, faction)))
            continue;

        PartnerRules::Field const field = store.FieldOf(static_cast<uint8>(team->GetType()), ArenaTeamPurpose::Ladder);
        PartnerRules::Team rule = store.TeamOf(team, store.Percentile(team));
        std::vector<bool> const& taken = pools[faction].Taken;
        bool const anyFree = std::find(taken.begin(), taken.end(), false) != taken.end();
        std::vector<ObjectGuid> const joined = Fill(rule, pools[faction], field, relaxed);
        if (!relaxed && anyFree)
            NoteTry(size, faction, !joined.empty());

        uint32 added = 0;
        for (ObjectGuid const guid : joined)
        {
            if (!team->AddMember(guid))
                continue;

            store.OnJoined(guid, team->GetId());
            ++added;
        }

        if (!added)
            continue;

        team->SaveToDB(true);
        refilled += added;
        LOG_INFO("playerbots", "Ladder teams: {} <{}> ({}v{}) refilled with {} of {} members", team->GetId(),
                 team->GetName(), team->GetType(), team->GetType(), added, team->GetMembersSize());
    }

    return refilled;
}

void LadderTeams::NoteTry(std::size_t size, std::size_t faction, bool fits)
{
    (fits ? _tries[size][faction].Fits : _tries[size][faction].Failed) = true;
}

bool LadderTeams::MayRelax(std::size_t size, std::size_t faction) const
{
    return _tries[size][faction].Stuck >= RelaxAfterChecks;
}

bool LadderTeams::Found(std::size_t size, std::size_t faction, Pool& pool, bool relaxed)
{
    uint8 const type = Types[size];
    PartnerRules::Field const field = BotArenaTeams::Instance().FieldOf(type, ArenaTeamPurpose::Ladder);
    std::vector<size_t> founders;
    for (size_t i = 0; i < pool.Bots.size(); ++i)
        if (!pool.Taken[i])
            founders.push_back(i);

    if (founders.size() < type)
        return false;

    // In the pool's own order: random, the online ones first
    founders.resize(std::min<size_t>(founders.size(), FounderTries));
    for (size_t const index : founders)
    {
        ObjectGuid const captain = pool.Bots[index].Guid;
        std::vector<bool> const before = pool.Taken;
        PartnerRules::Team rule;
        rule.Size = type;
        rule.Percentile = static_cast<float>(BotProfileMgr::instance().Percentile(captain.GetCounter()));
        rule.HealerExpected = PartnerRules::HealerExpected(type, rand32());
        rule.Members.push_back(pool.Partners[index]);
        pool.Taken[index] = true;
        std::vector<ObjectGuid> members = Fill(rule, pool, field, relaxed);
        if (rule.Members.size() < rule.Size)
        {
            pool.Taken = before;
            continue;
        }

        if (!relaxed)
            NoteTry(size, faction, true);

        members.insert(members.begin(), captain);
        Player* founder = ObjectAccessor::FindConnectedPlayer(captain);
        if (!founder)
            founder = FindFounder(type);

        ArenaTeam* team = founder ? RandomPlayerbotFactory::CreateLadderTeam(founder, type, members) : nullptr;
        if (!team)
        {
            pool.Taken = before;
            return false;
        }

        return true;
    }

    if (!relaxed)
        NoteTry(size, faction, false);

    return false;
}

std::string LadderTeams::CountsText()
{
    std::string text;
    for (uint8 const type : Types)
    {
        uint32 const have = Have(type);
        size_t const resident = BotArenaTeams::Instance().InMemory(type, ArenaTeamPurpose::Ladder).size();
        text += Acore::StringFormat("{}{}v{} {} of {} ({} away)", text.empty() ? "" : ", ", type, type, have,
                                    Want(type), have - std::min<size_t>(resident, have));
    }

    return text;
}

bool LadderTeams::HandleStatusCommand(ChatHandler* handler, char const* /*args*/)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LadderTeams::HandleStatusCommand");
    LadderTeams const& teams = Instance();
    if (!IsOn())
    {
        handler->SendErrorMessage(OffText);
        return false;
    }

    handler->PSendSysMessage(
        "Ladder teams: {}; {} short of a member; since the start {} founded, {} members "
        "refilled; {}{}. Online: {}",
        CountsText(), ShortTeams().size(), teams._founded, teams._refilled, teams._note,
        teams._pending ? " (a check is running)" : "", KeptTeams::Instance().StatusText());
    return true;
}

bool LadderTeams::HandleBuildCommand(ChatHandler* handler, char const* /*args*/)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LadderTeams::HandleBuildCommand");
    LadderTeams& teams = Instance();
    if (!IsOn() || teams._pending)
    {
        handler->SendErrorMessage(teams._pending ? "Ladder teams: a check is running" : OffText);
        return false;
    }

    teams._timer = 0;
    teams.Query();
    handler->PSendSysMessage("Ladder teams: {}; looking for free bots at level {} (see .playerbots ladder pool status)",
                             CountsText(), MaxLevel());
    return true;
}
