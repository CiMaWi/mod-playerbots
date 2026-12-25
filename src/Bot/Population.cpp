/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Population.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <ctime>
#include <deque>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "AcquaintanceMgr.h"
#include "AsyncCallbackProcessor.h"
#include "BotCircleMgr.h"
#include "BotKind.h"
#include "BotPastMgr.h"
#include "BotStores.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "FriendMgr.h"
#include "GameTime.h"
#include "Group.h"
#include "GroupPurposeMgr.h"
#include "GuildBook.h"
#include "GuildOrderBoard.h"
#include "KeptTeams.h"
#include "LFGMgr.h"
#include "LadderMgr.h"
#include "LifecycleRules.h"
#include "LoadoutGrantRules.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PlayerbotsDatabase.h"
#include "PopulationPolicy.h"
#include "PopulationStream.h"
#include "QueryCallback.h"
#include "RaceMgr.h"
#include "Random.h"
#include "RandomPlayerbotFactory.h"
#include "RandomPlayerbotMgr.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "TeamActivity.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "World.h"
#include "WorldLog.h"
#include "WorldSession.h"

namespace
{
// BotKind::FollowsTargets (the role value Playerbots.Population.FollowTargets) as LoadConfig last saw it: the
// rotation and the retirement are on together, and the retirement's first pass waits from when this turns on
std::atomic<bool> s_followsTargets{false};

// Population::ReloadRoster's count: the factory made characters; a roster loaded at a lower count loads again
std::atomic<uint32> s_rosterReloads{0};

// The characters on the roster accounts (stored account type 1, name with the running prefix) when a start first sizes
// the accounts, before the factory makes any. Read once and kept (startup, world thread; synchronous, as the factory's
// own reads)
uint32 RosterCharactersFound()
{
    static bool read = false;
    static uint32 found = 0;
    if (read)
        return found;

    read = true;
    std::set<uint32> const ownAccounts = RandomPlayerbotFactory::PrefixAccounts();
    std::string accounts;
    if (PreparedQueryResult result =
            PlayerbotsDatabase.Query(PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_ACCOUNT_TYPE)))
    {
        do
        {
            Field* fields = result->Fetch();
            uint32 const accountId = fields[0].Get<uint32>();
            if (fields[1].Get<uint8>() != 1 || !ownAccounts.contains(accountId))
                continue;

            if (!accounts.empty())
                accounts += ',';

            accounts += std::to_string(accountId);
        } while (result->NextRow());
    }

    if (!accounts.empty())
        if (QueryResult result =
                CharacterDatabase.Query("SELECT COUNT(*) FROM characters WHERE account IN ({})", accounts))
            found = static_cast<uint32>(result->Fetch()[0].Get<uint64>());

    LOG_INFO("playerbots", "[Population] startup: {} characters on the roster accounts", found);
    return found;
}

// World thread only
struct Rotation
{
    PopulationPolicy::RotationSettings settings;
    uint32 acquaintedMinScore = 1;
    PopulationPolicy::RotationSchedule schedule;
    PopulationRoster roster;  // loaded once, then changed in place where a roster character is made or deleted
    bool rosterLoaded = false;
    uint32 rosterReloads = 0;      // s_rosterReloads at the last load
    std::vector<uint32> accounts;  // the roster accounts of the last roster load
    uint32 nextTick = 0;
    uint32 lastTick = 0;
    std::unordered_set<uint32> acquainted;
    std::vector<PopulationPolicy::RotationEntry> entries;
    PopulationPolicy::RotationTickResult last;
    uint32 lastExtra = 0;
    uint64 ticks = 0;
    uint64 swaps = 0;
    uint64 acquaintedLogins = 0;
    uint64 extraLogouts = 0;
};

Rotation& GetRotation()
{
    static Rotation rotation;
    return rotation;
}

uint32 Now() { return static_cast<uint32>(GameTime::GetGameTime().count()); }

// Online, but a logout now would cut something short
bool IsPinned(Player* bot)
{
    if (!bot)
        return false;  // still logging in: its minimum session protects it

    return !PopulationPolicy::MayLogOut(Population::LogoutFactsOf(bot));
}

// A member of an arena team, the ladder's teams included: outside the roster it is left to the ladder (members it
// released, resident teams), not logged out by the extra-logout pass
bool InArenaTeam(Player* bot)
{
    if (!bot)
        return false;

    for (uint8 slot = 0; slot < LoadoutGrantRules::ARENA_TEAM_SLOTS; ++slot)
        if (bot->GetArenaTeamId(slot))
            return true;

    return false;
}

std::string BotName(uint32 guid)
{
    std::string name;
    if (!sCharacterCache->GetCharacterNameByGuid(ObjectGuid::Create<HighGuid::Player>(guid), name))
        name = "?";

    return name;
}

// The cost of the enumeration and of LoadRoster (world thread; the status command reads it from the console)
struct EnumerationCost
{
    uint32 calls = 0;
    uint64 micros = 0;
    uint64 maxMicros = 0;
    uint32 characters = 0;
    uint32 loadCalls = 0;
    uint64 loadMicros = 0;
};

EnumerationCost enumerationCost;

std::string EnumerationLine()
{
    return Acore::StringFormat(
        "roster enumeration: ramp of {} AddRandomBots calls, {} us in total ({} us max), {} characters; "
        "LoadRoster {} calls {} us",
        enumerationCost.calls, enumerationCost.micros, enumerationCost.maxMicros, enumerationCost.characters,
        enumerationCost.loadCalls, enumerationCost.loadMicros);
}

std::string JoinIds(std::vector<uint32> const& ids)
{
    std::string text;
    for (uint32 const id : ids)
        text += (text.empty() ? "" : ",") + std::to_string(id);

    return text;
}

// Who may know whom before they join (living-conversation LC20e; the draw: BotCircleRules.h). The draw's input, read
// once for a pass over many bots and kept current by DrawCircle
struct CircleDraw
{
    std::vector<CircleRules::Bot> bots;  // the roster's, by guid
    std::vector<CircleRules::Circle> circles;
    uint32 made = 0;
    uint32 joined = 0;
};

CircleDraw GatherCircleDraw(Rotation const& rotation)
{
    BotCircleMgr const& circles = BotCircleMgr::Instance();
    CircleDraw draw;
    draw.circles = circles.Circles();
    draw.bots.reserve(rotation.roster.Size());
    for (PopulationRoster::Entry const& entry : rotation.roster.Entries())
        if (std::optional<CircleRules::Bot> const bot = circles.Facts(entry.guid))
            draw.bots.push_back(*bot);

    return draw;
}

// Asks the draw for one bot, stores its answer and makes the circle's bots friends (rivals are none)
void DrawCircle(CircleRules::Bot const& newcomer, CircleDraw& draw)
{
    CircleRules::Answer const answer = CircleRules::Draw(newcomer, draw.bots, draw.circles);
    uint32 const circleId = BotCircleMgr::Instance().Apply(newcomer.Guid, answer);
    if (!circleId)
        return;

    bool const made = answer.What == CircleRules::Outcome::NewCircle;
    if (made)
    {
        draw.circles.push_back({circleId, answer.Of, {}});
        for (CircleRules::Bot const& bot : draw.bots)
            if (bot.Guid == answer.With)
                draw.circles.back().Members.push_back(bot);
    }

    auto const circle = std::find_if(draw.circles.begin(), draw.circles.end(),
                                     [circleId](CircleRules::Circle const& other) { return other.Id == circleId; });
    if (circle == draw.circles.end())
        return;

    if (answer.Of != CircleRules::Kind::Rivals)
        for (CircleRules::Bot const& member : circle->Members)
            FriendMgr::Instance().Befriend(newcomer.Guid, member.Guid);

    circle->Members.push_back(newcomer);
    ++(made ? draw.made : draw.joined);
    WorldLog::Decision(
        newcomer.Guid, WorldLogFormat::DecisionKind::Population, "circle", CircleRules::KindWord(answer.Of),
        made ? 2.0f : 1.0f,
        {{"circle", static_cast<float>(circleId)}, {"members", static_cast<float>(circle->Members.size())}});
}

// A roster without any circle, one the factory just made or a world from before the circles: every bot is drawn as if
// it joined now, in guid order
void DrawRosterCircles(Rotation const& rotation)
{
    if (!Population::IsRotation() || rotation.roster.Empty() || !BotCircleMgr::Instance().Empty())
        return;

    uint32 const start = getMSTime();
    CircleDraw draw = GatherCircleDraw(rotation);
    for (CircleRules::Bot const& bot : draw.bots)
        DrawCircle(bot, draw);

    LOG_INFO("playerbots", "[Population] circles: {} made, {} bots joined one, {} characters drawn in {} ms", draw.made,
             draw.joined, draw.bots.size(), GetMSTimeDiffToNow(start));
}

// One synchronous query (world thread), at the first use after startup's account types; again only when the roster
// accounts change or the factory made characters (ReloadRoster)
void LoadRoster(Rotation& rotation, std::vector<uint32> const& accounts)
{
    PLAYERBOT_CHECK_WORLD_THREAD("Population::LoadRoster");
    auto const loadStart = std::chrono::steady_clock::now();
    rotation.rosterReloads = s_rosterReloads.load(std::memory_order_relaxed);
    std::vector<PopulationRoster::Entry> entries;
    if (!accounts.empty())
        if (QueryResult result = CharacterDatabase.Query(
                "SELECT guid, account, race, class FROM characters WHERE account IN ({}) AND deleteDate IS NULL",
                JoinIds(accounts)))
            do
            {
                Field* fields = result->Fetch();
                entries.push_back(
                    {fields[0].Get<uint32>(), fields[1].Get<uint32>(), fields[2].Get<uint8>(), fields[3].Get<uint8>()});
            } while (result->NextRow());

    rotation.roster.Load(std::move(entries));
    rotation.rosterLoaded = true;
    rotation.accounts = accounts;
    auto const loadElapsed = std::chrono::steady_clock::now() - loadStart;
    uint64 const loadMicros = std::chrono::duration_cast<std::chrono::microseconds>(loadElapsed).count();
    ++enumerationCost.loadCalls;
    enumerationCost.loadMicros += loadMicros;
    LOG_INFO("playerbots", "[Population] rotation roster: {} characters on {} accounts in {} us",
             rotation.roster.Size(), accounts.size(), loadMicros);
    DrawRosterCircles(rotation);
}

void EnsureRoster(Rotation& rotation, std::vector<uint32> const& accounts)
{
    if (!rotation.rosterLoaded || rotation.accounts != accounts ||
        rotation.rosterReloads != s_rosterReloads.load(std::memory_order_relaxed))
        LoadRoster(rotation, accounts);
}

// The level of any character, online or not, from the character cache (kept current on level-up); 0 = unknown
uint8 CachedLevel(uint32 guid)
{
    return sCharacterCache->GetCharacterLevelByGuid(ObjectGuid::Create<HighGuid::Player>(guid));
}

// H4a: retiring never-met random bots (Playerbots.Population.Retire.*)
constexpr uint32 RetireMaxScore = 0;             // the highest acquaintance score of a retired bot: never met
constexpr uint32 RetireCandidates = 50;          // bots a pass checks against the database
constexpr uint32 RetireCreateAttempts = 3;       // tries per replacement before it is given up
constexpr uint32 RetireSummarySeconds = 3600;    // between two summary lines
constexpr size_t RetireRecordsKept = 5;          // the last retires and creations the status lists
constexpr uint32 CreateConfirmRetrySeconds = 5;  // a missing row is looked for again

struct RetireRecord
{
    std::string name;
    uint32 guid;
    uint32 level;
    uint32 at;
};

// One pass's candidate batch and the protections its queries found
struct RetirePass
{
    std::vector<uint32> batch;
    std::unordered_map<uint32, uint32> protect;
    uint32 seed = 0;
    bool failed = false;
};

// The counters a summary reports as differences
struct RetireTotals
{
    uint64 retired = 0;
    uint64 created = 0;
    uint64 gaveUp = 0;
    uint64 refused = 0;
};

// World thread only
struct Retire
{
    uint32 intervalSeconds = 0;  // the values of Population::Options(), set by LoadConfig
    uint32 maxPerPass = 0;
    uint32 maxPerHour = 0;
    uint32 testTarget = 0;  // the top level is retired from down to this many; 0: not at all
    uint32 nextPass = 0;
    bool busy = false;                         // the preparation's or a pass's queries are in flight
    bool prepared = false;                     // the clone accounts are loaded
    std::unordered_set<uint32> cloneAccounts;  // lab-bots clone accounts (email LAB-BOTS ...): never touched
    std::unordered_set<uint32> refusedLogged;  // known bots whose refusal was logged (once per bot)
    std::vector<uint32> recent;                // game times of this hour's retires
    std::deque<RetireRecord> last;
    std::unordered_set<uint32> const* online = nullptr;  // the manager's online set while the callbacks run
    uint32 seed = 0;
    uint32 lastPass = 0;
    uint32 lastInRange = 0;
    uint64 passes = 0;
    uint64 retired = 0;
    uint64 refused = 0;
    uint32 lastSummary = 0;
    uint32 nextSummary = 0;
    bool counting = false;                       // the summary's character count is in flight
    PopulationPolicy::CreateAccounting creates;  // the replacements the live retires owe (H4b)
    std::deque<RetireRecord> lastCreated;
    uint64 made = 0;  // characters made and saved, confirmed or not
    uint64 createMsTotal = 0;
    uint32 createMsMax = 0;
    RetireTotals summaryBase;
    QueryCallbackProcessor queries;
};

Retire& GetRetire()
{
    static Retire retire;
    return retire;
}

// Whether the character cache has the character in an arena team
bool InArenaTeam(CharacterCacheEntry const& entry) { return LoadoutGrantRules::InArenaTeam(entry.ArenaTeamId); }

// The protections the world thread knows without a query: online, away, a clone account, a circle whose shared past
// tells of the bot, the character cache's arena teams and group (the pass's query checks those again in the DB) and a
// raiding bot guild's membership (the guild book's view; guilds WGU.6, also for global progression's replacement GP52),
// and an open guild order of a person
uint32 MemoryProtect(Retire const& retire, uint32 guid)
{
    ObjectGuid const playerGuid = ObjectGuid::Create<HighGuid::Player>(guid);
    uint32 protect = 0;
    if ((retire.online && retire.online->contains(guid)) || ObjectAccessor::FindConnectedPlayer(playerGuid) ||
        sRandomPlayerbotMgr.GetPlayerBot(playerGuid))
        protect |= PopulationPolicy::RetireOnline;

    if (LadderMgr::Instance().IsAway(guid))
        protect |= PopulationPolicy::RetireAway;

    CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(playerGuid);
    if (!entry || !entry->AccountId || retire.cloneAccounts.contains(entry->AccountId))
        return protect | PopulationPolicy::RetireClone;

    if (InArenaTeam(*entry))
        protect |= PopulationPolicy::RetireArenaTeam;

    if (!entry->GroupGuid.IsEmpty())
        protect |= PopulationPolicy::RetireGrouped;

    if (entry->GuildId)
    {
        std::shared_ptr<Guilds::GuildView const> const view = Guilds::View();
        auto const guild = view->find(entry->GuildId);
        if (guild != view->end() && GuildRules::KeptFromReplacement(guild->second.aim, GuildRules::Rank::Member))
            protect |= PopulationPolicy::RetireRaidGuild;
    }

    std::shared_ptr<GuildOrderRules::BotOrders const> const orders = Guilds::OrdersOf(guid);
    if (std::any_of(orders->toMake.begin(), orders->toMake.end(),
                    [](GuildOrderRules::Order const& each) { return each.byPerson; }))
        protect |= PopulationPolicy::RetirePersonOrder;

    return protect | BotCircleMgr::Instance().RetireProtect(guid);
}

PopulationPolicy::RetireCandidate RetireCandidateOf(Retire const& retire, uint32 guid)
{
    PopulationPolicy::RetireCandidate candidate;
    candidate.guid = guid;
    candidate.level = CachedLevel(guid);
    candidate.score = AcquaintanceMgr::Instance().MaxScoreOfBot(guid);
    candidate.protect = MemoryProtect(retire, guid);
    return candidate;
}

int32 RetireRangeIndex(std::vector<PopulationPolicy::RetireRange> const& ranges, uint32 level)
{
    for (size_t i = 0; i < ranges.size(); ++i)
        if (level >= ranges[i].firstLevel && level <= ranges[i].lastLevel)
            return static_cast<int32>(i);

    return -1;
}

// The ranges a pass may retire from with their roster counts now: the top level with Retire.TestTarget; only those
// with a surplus
std::vector<PopulationPolicy::RetireRange> RetireRanges(Retire const& retire)
{
    std::vector<PopulationPolicy::RetireRange> ranges =
        PopulationPolicy::TopLevelRetireRanges(sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL), retire.testTarget);

    if (ranges.empty())
        return ranges;

    for (PopulationRoster::Entry const& bot : GetRotation().roster.Entries())
    {
        int32 const index = RetireRangeIndex(ranges, CachedLevel(bot.guid));
        if (index >= 0)
            ++ranges[index].count;
    }

    ranges.erase(std::remove_if(ranges.begin(), ranges.end(), [](PopulationPolicy::RetireRange const& range)
                                { return !PopulationPolicy::RetireSurplus(range.count, range.target); }),
                 ranges.end());
    return ranges;
}

void LogRetireRefusal(Retire& retire, PopulationPolicy::RetireCandidate const& candidate)
{
    if (!retire.refusedLogged.insert(candidate.guid).second)
        return;

    ++retire.refused;
    LOG_INFO("playerbots", "[Population] retire refused: {} (#{}, level {}): {}", BotName(candidate.guid),
             candidate.guid, candidate.level,
             PopulationPolicy::RetireReasons(candidate.protect, candidate.score, RetireMaxScore));
}

// Deletes one bot. The caller checked it a moment ago on this thread: offline, in an over-target range, never met,
// unprotected.
void RetireBot(Retire& retire, uint32 guid, uint32 score, PopulationPolicy::RetireRange const& range, uint32 now)
{
    ObjectGuid const playerGuid = ObjectGuid::Create<HighGuid::Player>(guid);
    CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(playerGuid);
    if (!entry)
        return;

    std::string const name = entry->Name;
    uint32 const account = entry->AccountId;
    uint32 const level = entry->Level;
    uint32 const classId = entry->Class;
    retire.recent.push_back(now);
    retire.last.push_front({name, guid, level, now});
    if (retire.last.size() > RetireRecordsKept)
        retire.last.pop_back();

    BotStores::Delete(guid, account);
    PopulationPolicy::CreateOwe(retire.creates, guid, account, classId, now, name);
    ++retire.retired;
    LOG_INFO("playerbots",
             "[Population] retire: {} (#{}, level {}, class {}, account {}, score {}) range {}-{} count {} target "
             "{:.0f}",
             name, guid, level, classId, account, score, range.firstLevel, range.lastLevel, range.count, range.target);
}

// The pass's second half (world thread, from the query callbacks): checks the batch again with the queries'
// protections and fresh levels and counts (the world moved on while the queries ran), then retires
void FinishRetirePass(RetirePass const& pass)
{
    Retire& retire = GetRetire();
    retire.busy = false;
    if (!s_followsTargets.load(std::memory_order_relaxed))
        return;

    if (pass.failed)
    {
        LOG_ERROR("playerbots", "[Population] retire pass: a protection query failed; nothing retired");
        return;
    }

    uint32 const now = Now();
    std::vector<PopulationPolicy::RetireRange> ranges = RetireRanges(retire);
    std::vector<PopulationPolicy::RetireCandidate> candidates;
    uint32 guarded = 0;
    for (uint32 const guid : pass.batch)
    {
        PopulationPolicy::RetireCandidate candidate = RetireCandidateOf(retire, guid);
        auto const it = pass.protect.find(guid);
        if (it != pass.protect.end())
            candidate.protect |= it->second;

        // Bots the user knows through a guild or a friend list (DH.2): logged once each
        if (candidate.protect & (PopulationPolicy::RetireGuildWithReal | PopulationPolicy::RetireFriendOfReal))
            LogRetireRefusal(retire, candidate);

        if (candidate.protect || candidate.score > RetireMaxScore)
            ++guarded;

        candidates.push_back(candidate);
    }

    uint32 const left = PopulationPolicy::RetireHourLeft(retire.recent, now, retire.maxPerHour);
    std::vector<uint32> const chosen = PopulationPolicy::SelectRetirees(candidates, ranges, RetireMaxScore,
                                                                        std::min(left, retire.maxPerPass), pass.seed);
    LOG_DEBUG("playerbots", "[Population] retire pass: {} bots in range, batch {}, {} protected, {} chosen",
              retire.lastInRange, pass.batch.size(), guarded, chosen.size());
    for (uint32 const guid : chosen)
    {
        auto const candidate =
            std::find_if(candidates.begin(), candidates.end(),
                         [guid](PopulationPolicy::RetireCandidate const& entry) { return entry.guid == guid; });
        int32 const index = RetireRangeIndex(ranges, candidate->level);
        if (index < 0)
            continue;

        RetireBot(retire, guid, candidate->score, ranges[index], now);
        --ranges[index].count;
    }
}

// The protections the world thread does not hold, one query per DB (guild or friend of a real player, arena team, guild
// leader, group, ladder roster); `finish` gets them on the world thread. Every query returns a sentinel row, so an
// empty result means a failed query.
void QueryProtections(Retire& retire, std::shared_ptr<RetirePass> const& pass, void (*finish)(RetirePass const&))
{
    std::string const ids = JoinIds(pass->batch);
    std::string const bots = JoinIds(sPlayerbotAIConfig.RandomBotAccounts);
    // A real player's character: on an account that is no random bot account
    std::string const characterSql = Acore::StringFormat(
        "SELECT gm.guid, {} FROM guild_member gm JOIN guild_member o ON o.guildid = gm.guildid "
        "JOIN characters c ON c.guid = o.guid WHERE gm.guid IN ({}) AND c.account NOT IN ({}) "
        "UNION ALL SELECT s.friend, {} FROM character_social s JOIN characters c ON c.guid = s.guid "
        "WHERE s.friend IN ({}) AND (s.flags & 1) <> 0 AND c.account NOT IN ({}) "
        "UNION ALL SELECT guid, {} FROM arena_team_member WHERE guid IN ({}) "
        "UNION ALL SELECT leaderguid, {} FROM guild WHERE leaderguid IN ({}) "
        "UNION ALL SELECT memberGuid, {} FROM group_member WHERE memberGuid IN ({}) "
        "UNION ALL SELECT 0, 0",
        uint32(PopulationPolicy::RetireGuildWithReal), ids, bots, uint32(PopulationPolicy::RetireFriendOfReal), ids,
        bots, uint32(PopulationPolicy::RetireArenaTeam), ids, uint32(PopulationPolicy::RetireGuildLeader), ids,
        uint32(PopulationPolicy::RetireGrouped), ids);
    std::string const ladderSql =
        Acore::StringFormat("SELECT guid FROM playerbots_ladder_roster WHERE guid IN ({}) UNION ALL SELECT 0", ids);
    retire.busy = true;
    retire.queries.AddCallback(CharacterDatabase.AsyncQuery(characterSql)
                                   .WithChainingCallback(
                                       [pass, ladderSql](QueryCallback& callback, QueryResult result)
                                       {
                                           if (!result)
                                               pass->failed = true;
                                           else
                                               do
                                               {
                                                   Field* fields = result->Fetch();
                                                   pass->protect[fields[0].Get<uint32>()] |= fields[1].Get<uint32>();
                                               } while (result->NextRow());

                                           callback.SetNextQuery(PlayerbotsDatabase.AsyncQuery(ladderSql));
                                       })
                                   .WithCallback(
                                       [pass, finish](QueryResult result)
                                       {
                                           if (!result)
                                               pass->failed = true;
                                           else
                                               do
                                               {
                                                   pass->protect[result->Fetch()[0].Get<uint32>()] |=
                                                       PopulationPolicy::RetireLadderRoster;
                                               } while (result->NextRow());

                                           finish(*pass);
                                       }));
}

// A pass's first half: the bots of the over-target ranges, filtered in memory and ordered by the rule, and one query
// per DB for the protections the world thread does not hold (guild or friend of a real player, arena team, guild
// leader, group, ladder roster). Every query returns a sentinel row, so an empty result means a failed query.
void StartRetirePass(Retire& retire, uint32 now)
{
    // The roster is never short by more than one pass's retires
    if (!PopulationPolicy::RetireGate(retire.creates))
    {
        LOG_DEBUG("playerbots", "[Population] retire pass skipped: {} replacements owed{}", retire.creates.owed.size(),
                  retire.creates.paused ? ", paused after a replacement was given up" : "");
        return;
    }

    Rotation const& rotation = GetRotation();
    std::vector<uint32> const& accounts = sPlayerbotAIConfig.RandomBotAccounts;
    if (rotation.roster.Empty() || accounts.empty())
    {
        LOG_DEBUG("playerbots", "[Population] retire pass skipped: roster {}, random bot accounts {}",
                  rotation.roster.Size(), accounts.size());
        return;
    }

    if (!retire.maxPerPass || !PopulationPolicy::RetireHourLeft(retire.recent, now, retire.maxPerHour))
        return;

    std::vector<PopulationPolicy::RetireRange> const ranges = RetireRanges(retire);
    if (ranges.empty())
        return;

    ++retire.passes;
    retire.lastPass = now;
    uint32 const seed = retire.seed ^ static_cast<uint32>(retire.passes * 2654435761ull);
    std::vector<PopulationPolicy::RetireCandidate> pool;
    for (PopulationRoster::Entry const& bot : rotation.roster.Entries())
    {
        if (RetireRangeIndex(ranges, CachedLevel(bot.guid)) < 0)
            continue;

        PopulationPolicy::RetireCandidate const candidate = RetireCandidateOf(retire, bot.guid);
        // Acquainted bots (DH.2): logged once each
        if (candidate.score > RetireMaxScore && !(candidate.protect & PopulationPolicy::RetireClone))
            LogRetireRefusal(retire, candidate);

        pool.push_back(candidate);
    }

    retire.lastInRange = static_cast<uint32>(pool.size());
    auto pass = std::make_shared<RetirePass>();
    pass->batch = PopulationPolicy::SelectRetirees(pool, ranges, RetireMaxScore, RetireCandidates, seed, false);
    pass->seed = seed;
    if (pass->batch.empty())
    {
        LOG_DEBUG("playerbots", "[Population] retire pass: {} bots in range, none unprotected", pool.size());
        return;
    }

    QueryProtections(retire, pass, FinishRetirePass);
}

// Once per switch-on and reload, before the first pass: the lab clone accounts
void StartRetirePrepare(Retire& retire)
{
    retire.busy = true;
    retire.queries.AddCallback(
        LoginDatabase.AsyncQuery("SELECT 0 UNION ALL SELECT id FROM account WHERE email LIKE 'LAB-BOTS%'")
            .WithCallback(
                [](QueryResult result)
                {
                    Retire& retire = GetRetire();
                    retire.busy = false;
                    if (!result)
                    {
                        LOG_ERROR("playerbots",
                                  "[Population] retire: the clone account query failed; nothing is retired until it "
                                  "succeeds (next interval)");
                        return;
                    }

                    retire.cloneAccounts.clear();
                    do
                    {
                        if (uint32 const id = result->Fetch()[0].Get<uint32>())
                            retire.cloneAccounts.insert(id);
                    } while (result->NextRow());

                    retire.prepared = true;
                    LOG_INFO(
                        "playerbots",
                        "[Population] retire: {} characters and {} playerbots rows cleared per retired bot besides "
                        "the core's delete; {} lab clone accounts never touched; each live retire is replaced by a "
                        "new bot of its class on its account",
                        BotStores::RowCount(BotRowDb::Characters), BotStores::RowCount(BotRowDb::Playerbots),
                        retire.cloneAccounts.size());
                }));
}

RetireTotals TotalsOf(Retire const& retire)
{
    RetireTotals totals;
    totals.retired = retire.retired;
    totals.created = retire.creates.created;
    totals.gaveUp = retire.creates.gaveUp;
    totals.refused = retire.refused;
    return totals;
}

// The entry as it was before the failed attempt
void LogCreateFailure(PopulationPolicy::CreateEntry const& entry, PopulationPolicy::CreateDecision decision,
                      uint32 maxAttempts, uint32 retrySeconds, std::string const& why)
{
    if (decision == PopulationPolicy::CreateDecision::GaveUp)
        LOG_ERROR("playerbots",
                  "[Population] create gave up: account {} class {} (replacing {} #{}) after {} attempts, last: {}; "
                  "the roster is short by 1 until the level-1 stream or a resize fills it (a restart does not); "
                  "retires pause until .reload config",
                  entry.account, entry.classId, entry.retiredName, entry.retiredGuid, entry.attempts + 1, why);
    else
        LOG_WARN("playerbots",
                 "[Population] create failed: account {} class {} (replacing {} #{}): {}; attempt {} of {}, again in "
                 "{} s",
                 entry.account, entry.classId, entry.retiredName, entry.retiredGuid, why, entry.attempts + 1,
                 maxAttempts, retrySeconds);
}

// A new character's confirm query: its row once the save is committed (queued behind the save's transaction on the
// same async worker)
std::string ConfirmQuery(uint32 guid, uint32 account)
{
    return Acore::StringFormat("SELECT guid, account, race, class FROM characters WHERE guid = {} AND account = {}",
                               guid, account);
}

// The confirm query's row joins the roster (world thread); a roster not loaded yet reads it at its first load. Every
// bot made while the server runs comes through here once, so here it is drawn into a circle; the startup factory's come
// with the roster's load (DrawRosterCircles, only while there is no circle)
void RosterInsertConfirmed(QueryResult const& result)
{
    PLAYERBOT_CHECK_WORLD_THREAD("Population::RosterInsertConfirmed");
    Rotation& rotation = GetRotation();
    if (!rotation.rosterLoaded)
        return;

    Field* fields = result->Fetch();
    uint32 const guid = fields[0].Get<uint32>();
    rotation.roster.Insert({guid, fields[1].Get<uint32>(), fields[2].Get<uint8>(), fields[3].Get<uint8>()});
    if (!Population::IsRotation())
        return;

    if (std::optional<CircleRules::Bot> const newcomer = BotCircleMgr::Instance().Facts(guid))
    {
        CircleDraw draw = GatherCircleDraw(rotation);
        DrawCircle(*newcomer, draw);
    }
}

// The confirm query's answer (world thread): the replacement joins the roster only once its row is there
void ConfirmCreated(uint32 retiredGuid, uint32 guid, QueryResult const& result)
{
    bool const found = static_cast<bool>(result);
    Retire& retire = GetRetire();
    PopulationPolicy::CreateEntry const* owed = PopulationPolicy::CreateFind(retire.creates, retiredGuid);
    if (!owed)
        return;

    PopulationPolicy::CreateEntry const entry = *owed;
    PopulationPolicy::CreateDecision const decision = PopulationPolicy::CreateApply(
        retire.creates, retiredGuid,
        found ? PopulationPolicy::CreateOutcome::Confirmed : PopulationPolicy::CreateOutcome::Missing, Now(),
        CreateConfirmRetrySeconds, RetireCreateAttempts);
    if (decision == PopulationPolicy::CreateDecision::Done)
    {
        RosterInsertConfirmed(result);
        LOG_DEBUG("playerbots", "[Population] create confirmed: #{} replaces #{}", guid, retiredGuid);
        return;
    }

    LogCreateFailure(entry, decision, RetireCreateAttempts, CreateConfirmRetrySeconds,
                     Acore::StringFormat("#{} not in characters after the save", guid));
}

void StartCreateConfirm(Retire& retire, uint32 retiredGuid, uint32 guid, uint32 account, uint32 now)
{
    PopulationPolicy::CreateApply(retire.creates, retiredGuid, PopulationPolicy::CreateOutcome::Created, now, 0,
                                  RetireCreateAttempts, guid);
    retire.queries.AddCallback(
        CharacterDatabase.AsyncQuery(ConfirmQuery(guid, account))
            .WithCallback([retiredGuid, guid](QueryResult result) { ConfirmCreated(retiredGuid, guid, result); }));
}

struct MadeBot
{
    uint32 guid = 0;
    std::string name;
    uint32 level = 0;
    uint32 race = 0;
};

// The startup factory's new character of `classId` on `account`, saved and in the character cache (world thread; the
// factory's name pick runs up to two synchronous queries). A `level` above the class's start level is set before the
// save. `race` 0 lets the factory draw the race (a faction at random); else it is that race (the level-1 stream's).
bool MakeBot(uint32 account, uint32 classId, uint32 level, MadeBot& made, uint32 race = 0)
{
    std::unique_ptr<WorldSession> const session(new WorldSession(account, "", 0x0, nullptr, SEC_PLAYER,
                                                                 EXPANSION_WRATH_OF_THE_LICH_KING, time_t(0),
                                                                 LOCALE_enUS, 0, false, false, 0));
    // Empty: the factory picks the one name it needs
    std::unordered_map<RandomPlayerbotFactory::NameRaceAndGender, std::vector<std::string>> names;
    RandomPlayerbotFactory factory;
    Player* bot = factory.CreateRandomBot(session.get(), static_cast<uint8>(classId), names, static_cast<uint8>(race));
    if (!bot)
        return false;

    if (level > bot->GetLevel())
        bot->SetLevel(static_cast<uint8>(level), false);

    made.guid = bot->GetGUID().GetCounter();
    made.name = bot->GetName();
    made.level = bot->GetLevel();  // a death knight starts at the heroic start level
    made.race = bot->getRace();
    bot->SaveToDB(true, false);
    sCharacterCache->AddCharacterCacheEntry(bot->GetGUID(), account, made.name, bot->getGender(), bot->getRace(),
                                            bot->getClass(), bot->GetLevel());
    bot->CleanupsBeforeDelete();
    delete bot;
    return true;
}

// GP20: a replacement's class: the retired bot's, except a Death Knight while they may not be made, which becomes the
// roster's least held other allowed class (PopulationPolicy::ResizeClass); 0 when none is allowed
uint32 ReplacementClass(uint32 classId)
{
    if (classId != CLASS_DEATH_KNIGHT || RandomPlayerbotFactory::DeathKnightMayBeMade())
        return classId;

    std::vector<uint32> counts(MAX_CLASSES, 0);
    for (PopulationRoster::Entry const& bot : GetRotation().roster.Entries())
        if (bot.classId < MAX_CLASSES)
            ++counts[bot.classId];

    uint32 const mask = CLASSMASK_ALL_PLAYABLE & ~sWorld->getIntConfig(CONFIG_CHARACTER_CREATING_DISABLED_CLASSMASK) &
                        ~(1u << (CLASS_DEATH_KNIGHT - 1));
    return PopulationPolicy::ResizeClass(counts, mask);
}

// The owed replacements (world thread): the startup factory's creation and save on the retired bot's account, then a
// confirm query. The factory's name pick runs up to two synchronous queries, hence at most MaxPerPass per call, timed.
void CreateOwedBots(Retire& retire, uint32 now)
{
    for (uint32 const retiredGuid : PopulationPolicy::CreateDue(retire.creates, now, retire.maxPerPass))
    {
        PopulationPolicy::CreateEntry const* owed = PopulationPolicy::CreateFind(retire.creates, retiredGuid);
        if (!owed)
            continue;

        PopulationPolicy::CreateEntry const entry = *owed;
        if (entry.createdGuid)
        {
            StartCreateConfirm(retire, retiredGuid, entry.createdGuid, entry.account, now);
            continue;
        }

        uint32 const start = getMSTime();
        uint32 const classId = ReplacementClass(entry.classId);
        MadeBot made;
        if (!classId || !MakeBot(entry.account, classId, 0, made))
        {
            PopulationPolicy::CreateDecision const decision =
                PopulationPolicy::CreateApply(retire.creates, retiredGuid, PopulationPolicy::CreateOutcome::Failed, now,
                                              retire.intervalSeconds, RetireCreateAttempts);
            LogCreateFailure(entry, decision, RetireCreateAttempts, retire.intervalSeconds,
                             "the factory made no character");
            continue;
        }

        // GP14: the replacement starts as a player's character (its mark at once: a stop before its confirm keeps it)
        sRandomPlayerbotMgr.MarkOrigin(made.guid, LifecycleRules::Origin::Replacement);
        uint32 const ms = GetMSTimeDiffToNow(start);
        ++retire.made;
        retire.createMsTotal += ms;
        retire.createMsMax = std::max(retire.createMsMax, ms);
        retire.lastCreated.push_front({made.name, made.guid, made.level, now});
        if (retire.lastCreated.size() > RetireRecordsKept)
            retire.lastCreated.pop_back();

        LOG_INFO("playerbots",
                 "[Population] create: {} (#{}, level {}, class {}, race {}, account {}) replaces {} (#{}), took {} ms",
                 made.name, made.guid, made.level, classId, made.race, entry.account, entry.retiredName,
                 entry.retiredGuid, ms);
        StartCreateConfirm(retire, retiredGuid, made.guid, entry.account, now);
    }
}

// GP13: the level-1 stream (Playerbots.Population.Stream.*, rules PopulationPolicy.h Stream*). It has its own world
// thread tick (PopulationWorldScript::OnUpdate, every StreamTickMs; the login fill's tick is too slow for the opening's
// pace); one creation in flight at a time; it and a resize wait for each other.
constexpr uint32 StreamTickMs = 1000;
constexpr uint32 StreamCensusSeconds = 10;  // the start areas' young bots are counted again at least this often
constexpr uint32 StreamRetrySeconds = 60;   // a failed slot query, no free slot or a failed clone account query
// GP52: a bot the replacement's queries found protected (guild or friend of a real player, ladder roster, ...) is
// left out of its searches for this long, so the picker never stalls on a bot the world thread cannot see is known
constexpr uint32 StreamRefusedSeconds = 3600;

// World thread only
struct Stream
{
    PopulationPolicy::StreamSettings settings;        // the options and the ceiling at the last tick
    std::vector<PopulationPolicy::StreamCell> cells;  // the legal race and class pairs with their shares (LoadConfig)
    std::vector<PopulationPolicy::StreamCell> deathKnightCells;  // GP20: the legal Death Knight races (LoadConfig)
    PopulationPolicy::StreamWave wave;  // GP20: the creations while Death Knights may be made, since the start
    PopulationPolicy::StreamPace pace;
    PopulationPolicy::StreamCensus census;  // the roster's counts at the last census
    uint32 nextCensus = 0;
    PopulationPolicy::StreamWait wait = PopulationPolicy::StreamWait::Off;  // the wait in force: rows when it changes
    uint32 waitSince = 0;
    uint32 rate = 0;         // bots per hour at the last tick
    bool owed = false;       // the pace gave a bot that is not made yet (at most one)
    bool querying = false;   // the free slot query is in flight
    uint32 account = 0;      // the free slot's account for the owed bot, from the query
    uint32 retryAt = 0;      // no slot query before this
    uint32 prepareAt = 0;    // no clone account query of the stream's before this
    uint32 confirmGuid = 0;  // the made bot not yet found in characters (in flight or looked for again)
    uint32 confirmAccount = 0;
    uint32 confirmTries = 0;
    uint32 confirmAt = 0;
    bool confirmQuerying = false;
    uint32 timer = 0;  // ms since the last tick
    uint64 created = 0;
    uint64 deathKnights = 0;  // GP20: the Death Knights among the creations
    uint64 failed = 0;
    uint64 createMsTotal = 0;
    uint32 createMsMax = 0;
    std::vector<uint32> recent;  // game times of this hour's creations
    std::deque<RetireRecord> lastCreated;
    QueryCallbackProcessor queries;
    // GP52: the replacement at the ceiling (StreamReplacePick): a never-met bot at the level cap deleted for the owed
    // bot, its protections queried first (QueryProtections on the retire's queries; the callback runs in RetireTick)
    bool replaceQuerying = false;  // the batch's protection queries are in flight
    bool replaceOwed = false;      // a bot is deleted and the owed bot is its creation: counted in the roster
    uint32 replaceRetryAt = 0;     // a search found no deletable bot: the ceiling's wait, no search before this
    std::vector<PopulationPolicy::StreamReplaceBot> replaceBatch;  // the picked race and class's bots being queried
    std::unordered_map<uint32, uint32> refused;  // bots the queries found protected: left out until this time
    uint64 replaced = 0;
    uint64 replaceRefused = 0;
    uint64 replaceMsTotal = 0;
    uint32 replaceMsMax = 0;
    std::vector<uint32> replacedRecent;  // game times of this hour's deletions
    std::deque<RetireRecord> lastReplaced;
};

Stream& GetStream()
{
    static Stream stream;
    return stream;
}

// World-log WL19: ".playerbots population resize <count>" (console) moves the roster toward `count` characters by
// WL.14's shares. Deletes are complete (BotStores::Delete) and take offline unprotected bots of the ranges most over
// their share; additions are the factory's new characters at a level of the ranges most under it, on free character
// slots of the bot accounts, and their first randomize is a full one at that level
// (RandomPlayerbotMgr::MarkOrigin), which gives the starting history. Existing bots keep their levels.
constexpr uint32 ResizeDeletesPerTick = 5;         // the core's delete runs a few synchronous mail queries
constexpr uint32 ResizeCreatesPerTick = 2;         // the factory's name pick runs up to two synchronous queries
constexpr uint32 ResizeCharactersPerAccount = 10;  // the startup factory's limit per account

enum class ResizeStage
{
    Idle,
    Plan,      // asked for: planned at the next tick
    Querying,  // the protections or the free slots are being read
    Delete,
    Create,
};

struct ResizeSlot
{
    uint32 account;
    uint32 free;
};

// World thread only
struct Resize
{
    ResizeStage stage = ResizeStage::Idle;
    uint32 target = 0;
    uint32 from = 0;
    uint32 before = 0;  // all characters on the accounts when the resize started (`from` counts the layout's only)
    bool planOnly = false;
    bool preparing = false;  // waits for the retire's preparation (the rows a delete clears)
    std::vector<PopulationPolicy::ResizeRange> ranges;
    std::vector<uint32> deletes;  // the chosen bots, the next at the back
    std::vector<uint32> adds;     // the range index of each bot to make, the next at the back
    std::vector<ResizeSlot> slots;
    std::vector<uint32> classCounts;  // roster bots per class id
    uint32 deleted = 0;
    uint32 created = 0;
    uint32 skipped = 0;     // chosen bots protected by then, failed creations
    uint32 confirming = 0;  // created bots whose confirm query has not answered: not in the roster yet
    uint32 startedAt = 0;
    std::string plan;  // the plan as text
    std::string last;  // the last resize's result
};

Resize& GetResize()
{
    static Resize resize;
    return resize;
}

uint32 ResizeMaxLevel()
{
    return std::min<uint32>(sPlayerbotAIConfig.RandomBotMaxLevel, sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL));
}

char const* ResizeStageName(ResizeStage stage)
{
    switch (stage)
    {
        case ResizeStage::Plan:
            return "planning";
        case ResizeStage::Querying:
            return "reading the DB";
        case ResizeStage::Delete:
            return "deleting";
        case ResizeStage::Create:
            return "creating";
        default:
            return "idle";
    }
}

void FinishResize(Resize& resize, std::string const& note)
{
    uint32 count = resize.from;
    // The roster when the resize started, less the deletes and plus the creations it made (not from `from`, which
    // misses bots outside the layout's levels; not the roster now, which takes the creations once they are confirmed)
    if (resize.deleted || resize.created)
        count = PopulationPolicy::ResizeDoneCount(resize.before, resize.deleted, resize.created);

    resize.last =
        Acore::StringFormat("roster {} -> {} (asked {}{}): {} deleted, {} created, {} skipped in {} s{}{}", resize.from,
                            count, resize.target, resize.planOnly ? ", plan only" : "", resize.deleted, resize.created,
                            resize.skipped, Now() - resize.startedAt, note.empty() ? "" : "; ", note);
    LOG_INFO("playerbots", "[Population] resize done: {}", resize.last);
    resize.stage = ResizeStage::Idle;
    resize.deletes.clear();
    resize.adds.clear();
    resize.slots.clear();
}

void LogResizePlan(Resize& resize, int32 planned, std::string const& shortfall)
{
    resize.plan = PopulationPolicy::ResizePlanText(resize.ranges);
    LOG_INFO("playerbots", "[Population] resize plan{}: roster {} -> {} ({:+}): {}{}{}",
             resize.planOnly ? " (plan only)" : "", resize.from, resize.target, planned, resize.plan,
             shortfall.empty() ? "" : "; ", shortfall);
}

// The deletion's plan (world thread, from the protection queries): only bots still offline and unprotected count as
// removable
void FinishResizeProtect(RetirePass const& pass)
{
    Retire& retire = GetRetire();
    retire.busy = false;
    Resize& resize = GetResize();
    if (resize.stage != ResizeStage::Querying)
        return;

    if (pass.failed)
    {
        FinishResize(resize, "a protection query failed, nothing deleted");
        return;
    }

    std::vector<std::vector<PopulationPolicy::RetireCandidate>> byRange(resize.ranges.size());
    for (uint32 const guid : pass.batch)
    {
        PopulationPolicy::RetireCandidate candidate = RetireCandidateOf(retire, guid);
        auto const it = pass.protect.find(guid);
        if (it != pass.protect.end())
            candidate.protect |= it->second;

        int32 const index = PopulationPolicy::ResizeRangeOf(resize.ranges, candidate.level);
        if (candidate.protect || candidate.score > RetireMaxScore || index < 0)
            continue;

        ++resize.ranges[index].removable;
        byRange[index].push_back(candidate);
    }

    int32 const planned = PopulationPolicy::ResizePlan(resize.ranges, resize.target);
    uint32 const seed = rand32();
    for (size_t i = 0; i < resize.ranges.size(); ++i)
    {
        PopulationPolicy::ResizeRange const& range = resize.ranges[i];
        if (range.delta >= 0)
            continue;

        std::vector<uint32> const picks =
            PopulationPolicy::SelectRetirees(byRange[i], {{range.firstLevel, range.lastLevel, 0, 0.0}}, RetireMaxScore,
                                             static_cast<uint32>(-range.delta), seed, false);
        resize.deletes.insert(resize.deletes.end(), picks.begin(), picks.end());
    }

    uint32 const asked = resize.from - resize.target;
    uint32 const removed = static_cast<uint32>(-planned);
    std::string const shortfall =
        removed < asked ? Acore::StringFormat("short by {}: too few offline unprotected bots", asked - removed)
                        : std::string();
    LogResizePlan(resize, planned, shortfall);
    if (resize.planOnly || resize.deletes.empty())
    {
        FinishResize(resize, shortfall);
        return;
    }

    resize.stage = ResizeStage::Delete;
}

// The character count per roster account (the resize's and the stream's free slots)
std::string SlotQuery(std::vector<uint32> const& accounts)
{
    return Acore::StringFormat(
        "SELECT account, COUNT(*) FROM characters WHERE account IN ({}) GROUP BY account UNION ALL SELECT 0, 0",
        JoinIds(accounts));
}

// The free character slots of the roster accounts from SlotQuery's answer, in the accounts' order: full accounts,
// accounts owing a retire's replacement (they keep their slot for it) and lab clone accounts are left out; `free`
// gets their sum
std::vector<ResizeSlot> FreeSlots(QueryResult const& result, uint32& free)
{
    std::unordered_map<uint32, uint32> characters;
    do
    {
        Field* fields = result->Fetch();
        characters[fields[0].Get<uint32>()] = fields[1].Get<uint32>();
    } while (result->NextRow());

    Retire const& retire = GetRetire();
    std::unordered_set<uint32> owedAccounts;
    for (PopulationPolicy::CreateEntry const& entry : retire.creates.owed)
        owedAccounts.insert(entry.account);

    std::vector<ResizeSlot> slots;
    free = 0;
    for (uint32 const account : GetRotation().accounts)
    {
        auto const it = characters.find(account);
        uint32 const held = it == characters.end() ? 0 : it->second;
        if (held >= ResizeCharactersPerAccount || owedAccounts.contains(account) ||
            retire.cloneAccounts.contains(account))
            continue;

        slots.push_back({account, ResizeCharactersPerAccount - held});
        free += ResizeCharactersPerAccount - held;
    }

    return slots;
}

// The addition's plan (world thread, from the character count query): the free character slots of the bot accounts
void FinishResizeSlots(QueryResult result)
{
    Resize& resize = GetResize();
    if (resize.stage != ResizeStage::Querying)
        return;

    if (!result)
    {
        FinishResize(resize, "the character count query failed, nothing created");
        return;
    }

    uint32 free = 0;
    resize.slots = FreeSlots(result, free);

    uint32 const reachable = std::min(resize.target, resize.from + free);
    int32 const planned = PopulationPolicy::ResizePlan(resize.ranges, reachable);
    for (size_t i = 0; i < resize.ranges.size(); ++i)
        for (int32 n = 0; n < resize.ranges[i].delta; ++n)
            resize.adds.push_back(static_cast<uint32>(i));

    std::string const shortfall =
        reachable < resize.target
            ? Acore::StringFormat("short by {}: {} free character slots on the bot accounts (at most {} per account)",
                                  resize.target - reachable, free, ResizeCharactersPerAccount)
            : std::string();
    LogResizePlan(resize, planned, shortfall);
    if (resize.planOnly || resize.adds.empty())
    {
        FinishResize(resize, shortfall);
        return;
    }

    resize.stage = ResizeStage::Create;
}

// The plan's first half: the roster's counts per range and class, then the query the plan needs
void StartResize(Resize& resize, Retire& retire)
{
    // One query batch at a time: the retire's own (a pass or its preparation) ends first. Owed replacements (their bots
    // are deleted already; the retired ones' creations or retries) end first too, else the roster counted now misses
    // them and the done count is short. Every owed entry ends in a creation or a give-up, and no pass starts while a
    // resize is not idle, so nothing new is owed meanwhile.
    if (!PopulationPolicy::ResizeMayStart(retire.busy, retire.creates.owed.size()))
        return;

    // The last resize's creations join the roster first, else the roster counted now misses them
    if (resize.confirming)
        return;

    // So does the level-1 stream's creation in flight (GP13): both count the roster and take free slots
    Stream const& stream = GetStream();
    if (stream.querying || stream.account || stream.confirmGuid)
        return;

    Rotation& rotation = GetRotation();
    resize.before = static_cast<uint32>(rotation.roster.Size());
    resize.ranges = PopulationPolicy::ResizeLayout(ResizeMaxLevel());
    resize.classCounts.assign(MAX_CLASSES, 0);
    resize.from = 0;
    for (PopulationRoster::Entry const& bot : rotation.roster.Entries())
    {
        int32 const index = PopulationPolicy::ResizeRangeOf(resize.ranges, CachedLevel(bot.guid));
        if (index < 0)
            continue;

        ++resize.ranges[index].count;
        ++resize.from;
        if (bot.classId < MAX_CLASSES)
            ++resize.classCounts[bot.classId];
    }

    if (resize.target == resize.from)
    {
        LogResizePlan(resize, 0, "");
        FinishResize(resize, "");
        return;
    }

    if (resize.target > resize.from)
    {
        resize.stage = ResizeStage::Querying;
        retire.queries.AddCallback(
            CharacterDatabase.AsyncQuery(SlotQuery(rotation.accounts)).WithCallback(FinishResizeSlots));
        return;
    }

    // A delete never takes a lab clone account's bot: the retire's preparation loads them first
    if (!retire.prepared)
    {
        if (resize.preparing)
        {
            FinishResize(resize, "the clone account query failed, nothing deleted");
            return;
        }

        resize.preparing = true;
        StartRetirePrepare(retire);
        return;
    }

    std::vector<uint32> batch;
    for (PopulationRoster::Entry const& bot : rotation.roster.Entries())
    {
        PopulationPolicy::RetireCandidate const candidate = RetireCandidateOf(retire, bot.guid);
        if (!candidate.protect && candidate.score <= RetireMaxScore)
            batch.push_back(bot.guid);
    }

    if (batch.empty())
    {
        LogResizePlan(resize, 0, "no offline unprotected bot");
        FinishResize(resize, "no offline unprotected bot, nothing deleted");
        return;
    }

    auto pass = std::make_shared<RetirePass>();
    pass->batch = std::move(batch);
    resize.stage = ResizeStage::Querying;
    QueryProtections(retire, pass, FinishResizeProtect);
}

void ResizeDeleteTick(Resize& resize, Retire& retire)
{
    for (uint32 n = 0; n < ResizeDeletesPerTick && !resize.deletes.empty(); ++n)
    {
        uint32 const guid = resize.deletes.back();
        resize.deletes.pop_back();
        // Checked again: the bot may have logged in since the plan
        PopulationPolicy::RetireCandidate const candidate = RetireCandidateOf(retire, guid);
        CharacterCacheEntry const* entry =
            sCharacterCache->GetCharacterCacheByGuid(ObjectGuid::Create<HighGuid::Player>(guid));
        if (!entry || candidate.protect)
        {
            ++resize.skipped;
            continue;
        }

        LOG_DEBUG("playerbots", "[Population] resize delete: {} (#{}, level {}, class {}, account {})", entry->Name,
                  guid, entry->Level, entry->Class, entry->AccountId);
        BotStores::Delete(guid, entry->AccountId);
        ++resize.deleted;
    }

    if (resize.deletes.empty())
        FinishResize(resize, "");
}

// The classes a new bot of `range` may have: the creatable ones, a death knight only from the heroic start level
uint32 ResizeClassMask(PopulationPolicy::ResizeRange const& range)
{
    uint32 mask = CLASSMASK_ALL_PLAYABLE & ~sWorld->getIntConfig(CONFIG_CHARACTER_CREATING_DISABLED_CLASSMASK);
    if (!RandomPlayerbotFactory::DeathKnightMayBeMade() ||
        range.lastLevel < sWorld->getIntConfig(CONFIG_START_HEROIC_PLAYER_LEVEL))
        mask &= ~(1u << (CLASS_DEATH_KNIGHT - 1));

    return mask;
}

// A resize's new bot joins the roster once the confirm query finds its row
void StartResizeConfirm(Resize& resize, uint32 guid, uint32 account)
{
    ++resize.confirming;
    GetRetire().queries.AddCallback(
        CharacterDatabase.AsyncQuery(ConfirmQuery(guid, account))
            .WithCallback(
                [guid](QueryResult result)
                {
                    --GetResize().confirming;
                    if (result)
                        RosterInsertConfirmed(result);
                    else
                        LOG_ERROR("playerbots",
                                  "[Population] resize create: #{} not in characters after the save; not in the "
                                  "roster until the next start",
                                  guid);
                }));
}

void ResizeCreateTick(Resize& resize)
{
    for (uint32 n = 0; n < ResizeCreatesPerTick && !resize.adds.empty(); ++n)
    {
        PopulationPolicy::ResizeRange const range = resize.ranges[resize.adds.back()];
        resize.adds.pop_back();
        while (!resize.slots.empty() && !resize.slots.back().free)
            resize.slots.pop_back();

        uint32 const classId = PopulationPolicy::ResizeClass(resize.classCounts, ResizeClassMask(range));
        if (resize.slots.empty() || !classId)
        {
            ++resize.skipped;
            continue;
        }

        uint32 const firstLevel =
            classId == CLASS_DEATH_KNIGHT
                ? std::max<uint32>(range.firstLevel, sWorld->getIntConfig(CONFIG_START_HEROIC_PLAYER_LEVEL))
                : range.firstLevel;
        ResizeSlot& slot = resize.slots.back();
        MadeBot made;
        if (!MakeBot(slot.account, classId, urand(firstLevel, range.lastLevel), made))
        {
            ++resize.skipped;
            LOG_WARN("playerbots",
                     "[Population] resize create failed: account {} class {}: the factory made no character",
                     slot.account, classId);
            continue;
        }

        sRandomPlayerbotMgr.MarkOrigin(made.guid, LifecycleRules::Origin::Resize);
        StartResizeConfirm(resize, made.guid, slot.account);
        --slot.free;
        ++resize.classCounts[classId];
        ++resize.created;
        LOG_DEBUG("playerbots", "[Population] resize create: {} (#{}, level {}, class {}, race {}, account {})",
                  made.name, made.guid, made.level, classId, made.race, slot.account);
    }

    if (resize.adds.empty())
        FinishResize(resize, "");
}

// World thread, from RetireTick (its callbacks ran a moment ago, with the manager's online set)
void ResizeTick(Resize& resize, Retire& retire)
{
    if (resize.stage == ResizeStage::Plan)
        StartResize(resize, retire);
    else if (resize.stage == ResizeStage::Delete)
        ResizeDeleteTick(resize, retire);
    else if (resize.stage == ResizeStage::Create)
        ResizeCreateTick(resize);
}

void PrintResize(ChatHandler* handler, uint32 now)
{
    Resize const& resize = GetResize();
    if (resize.stage == ResizeStage::Idle)
    {
        handler->PSendSysMessage("Resize: idle; last: {}", resize.last.empty() ? "none since the start" : resize.last);
        return;
    }

    handler->PSendSysMessage(
        "Resize: roster {} -> {}{}, {} for {} s: {} deleted, {} created, {} skipped, {} deletes and {} creations to "
        "go; "
        "plan: {}",
        resize.from, resize.target, resize.planOnly ? " (plan only)" : "", ResizeStageName(resize.stage),
        now - resize.startedAt, resize.deleted, resize.created, resize.skipped, resize.deletes.size(),
        resize.adds.size(), resize.plan.empty() ? "not yet" : resize.plan);
}

// The hourly summary: the window's retires and creations and the bot accounts' character count (one async query)
void StartRetireSummary(Retire& retire, uint32 now)
{
    RetireTotals const totals = TotalsOf(retire);
    RetireTotals const& base = retire.summaryBase;
    std::string const text = Acore::StringFormat(
        "retired {}, created {}, create gave up {}, refused {}, owed {}{}, roster {}", totals.retired - base.retired,
        totals.created - base.created, totals.gaveUp - base.gaveUp, totals.refused - base.refused,
        retire.creates.owed.size(), retire.creates.paused ? " (paused)" : "", GetRotation().roster.Size());
    uint32 const minutes = (now - retire.lastSummary) / 60;
    retire.summaryBase = totals;
    retire.lastSummary = now;
    retire.nextSummary = now + RetireSummarySeconds;
    std::vector<uint32> const& accounts = sPlayerbotAIConfig.RandomBotAccounts;
    if (accounts.empty())
    {
        LOG_INFO("playerbots", "[Population] retire summary (last {} min): {}, characters ?", minutes, text);
        return;
    }

    retire.counting = true;
    retire.queries.AddCallback(
        CharacterDatabase
            .AsyncQuery(Acore::StringFormat(
                "SELECT COUNT(*) FROM characters WHERE account IN ({}) AND deleteDate IS NULL", JoinIds(accounts)))
            .WithCallback(
                [minutes, text](QueryResult result)
                {
                    GetRetire().counting = false;
                    LOG_INFO("playerbots", "[Population] retire summary (last {} min): {}, characters {}", minutes,
                             text, result ? std::to_string(result->Fetch()[0].Get<uint64>()) : std::string("?"));
                }));
}

// What a pass retires from, as text
std::string RetireRangesText(Retire const& retire)
{
    return retire.testTarget ? Acore::StringFormat("the top level down to {} bots", retire.testTarget)
                             : std::string("no top-level target, nothing is retired");
}

// `on`: the population follows the targets; `wasOn`: it did before this load
void LoadRetireConfig(bool reload, bool wasOn, bool on)
{
    Retire& retire = GetRetire();
    PopulationOptions const& options = Population::Options();
    retire.intervalSeconds = options.RetireIntervalSeconds;
    retire.maxPerPass = options.RetireMaxPerPass;
    retire.maxPerHour = options.RetireMaxPerHour;
    retire.testTarget = options.RetireTestTarget;

    // The live safeguard: the first pass after a start, or after the role value is switched on, waits one interval
    if (on && !wasOn)
        retire.nextPass = Now() + retire.intervalSeconds;

    retire.prepared = false;
    retire.refusedLogged.clear();
    retire.creates.paused = false;  // a reload resumes the retires a given-up replacement paused
    retire.lastSummary = Now();
    retire.nextSummary = retire.lastSummary + RetireSummarySeconds;
    retire.summaryBase = TotalsOf(retire);
    if (!reload)
        retire.seed = static_cast<uint32>(GetEpochTime().count());

    if (on)
        LOG_INFO("playerbots",
                 "[Population] {}retire (deletes and replaces characters): every {} s, at most {} per pass and {} per "
                 "hour; {}",
                 reload ? "reload: " : "", retire.intervalSeconds, retire.maxPerPass, retire.maxPerHour,
                 RetireRangesText(retire));
}

void PrintRetire(ChatHandler* handler, uint32 now)
{
    Retire& retire = GetRetire();
    std::string const owed = retire.creates.owed.empty()
                                 ? std::string()
                                 : Acore::StringFormat("; {} replacements still owed", retire.creates.owed.size());
    if (!s_followsTargets.load(std::memory_order_relaxed))
    {
        handler->PSendSysMessage("Retire: off{}", owed);
        return;
    }

    uint32 const left = PopulationPolicy::RetireHourLeft(retire.recent, now, retire.maxPerHour);
    handler->PSendSysMessage("Retire: on; every {} s, at most {} per pass and {} per hour ({} left); {}",
                             retire.intervalSeconds, retire.maxPerPass, retire.maxPerHour, left,
                             RetireRangesText(retire));
    handler->PSendSysMessage(
        "Retire totals: passes {}, retired {}, known bots refused {}; created {}, create failed {}, owed {}; last "
        "pass {}, {} bots in range; {} + {} rows per bot ({}), {} clone accounts",
        retire.passes, retire.retired, retire.refused, retire.creates.created, retire.creates.gaveUp,
        retire.creates.owed.size(),
        retire.lastPass ? Acore::StringFormat("{} s ago", now - retire.lastPass) : std::string("none"),
        retire.lastInRange, BotStores::RowCount(BotRowDb::Characters), BotStores::RowCount(BotRowDb::Playerbots),
        retire.prepared ? "prepared" : "not prepared", retire.cloneAccounts.size());
    handler->PSendSysMessage(
        "Create: {} tries per replacement, {} failed attempts{}; {} ms per creation on average, "
        "{} at most",
        RetireCreateAttempts, retire.creates.failures,
        retire.creates.paused ? ", retires paused until .reload config" : "",
        retire.made ? retire.createMsTotal / retire.made : 0, retire.createMsMax);
    for (RetireRecord const& record : retire.last)
        handler->PSendSysMessage("  retired {} (#{}), level {}, {} s ago", record.name, record.guid, record.level,
                                 now - record.at);

    for (RetireRecord const& record : retire.lastCreated)
        handler->PSendSysMessage("  created {} (#{}), level {}, {} s ago", record.name, record.guid, record.level,
                                 now - record.at);
}

// The roster as the stream counts it: race, class and the character cache's level (0, unknown, counts as young)
PopulationPolicy::StreamCensus StreamCensusOf(Rotation const& rotation)
{
    std::vector<PopulationPolicy::StreamBot> bots;
    bots.reserve(rotation.roster.Size());
    for (PopulationRoster::Entry const& entry : rotation.roster.Entries())
        bots.push_back({entry.race, entry.classId, CachedLevel(entry.guid)});

    return PopulationPolicy::StreamCount(bots, sWorld->getIntConfig(CONFIG_START_HEROIC_PLAYER_LEVEL));
}

// Whether the stream has room (a start area with room or a due Death Knight), from a census at most
// StreamCensusSeconds old; with no limit and a legal pair, room at once
bool StreamRoom(Stream& stream, Rotation const& rotation, uint32 now)
{
    if (!stream.settings.startAreaLimit && !stream.cells.empty())
        return true;

    if (now >= stream.nextCensus)
    {
        stream.census = StreamCensusOf(rotation);
        stream.nextCensus = now + StreamCensusSeconds;
    }

    return PopulationPolicy::StreamHasRoom(stream.cells, stream.deathKnightCells, stream.census, stream.settings,
                                           stream.wave);
}

// A wait's rows: one when it begins, one when it ends (off and none write none), never one per tick
void StreamNoteWait(Stream& stream, PopulationPolicy::StreamWait wait, uint32 roster, uint32 now)
{
    if (wait == stream.wait)
        return;

    if (PopulationPolicy::StreamWaitLogged(stream.wait))
    {
        uint32 const waited = now - stream.waitSince;
        LOG_INFO("playerbots", "[Population] stream: the wait for {} ends after {} s, roster {}",
                 PopulationPolicy::StreamWaitName(stream.wait), waited, roster);
        WorldLog::ServerDecision(WorldLogFormat::DecisionKind::Population, "wait_end",
                                 PopulationPolicy::StreamWaitName(stream.wait), static_cast<float>(roster),
                                 {{"waited_s", static_cast<float>(waited)}});
    }

    if (PopulationPolicy::StreamWaitLogged(wait))
    {
        LOG_INFO("playerbots", "[Population] stream: waits for {}, roster {}, ceiling {}",
                 PopulationPolicy::StreamWaitName(wait), roster, stream.settings.ceiling);
        WorldLog::ServerDecision(WorldLogFormat::DecisionKind::Population, "wait",
                                 PopulationPolicy::StreamWaitName(wait), static_cast<float>(roster));
    }

    stream.wait = wait;
    stream.waitSince = now;
}

// The made bot joins the roster once its row is found; a missing row is looked for again
void StartStreamConfirm(Stream& stream)
{
    uint32 const guid = stream.confirmGuid;
    stream.confirmQuerying = true;
    stream.queries.AddCallback(
        CharacterDatabase.AsyncQuery(ConfirmQuery(guid, stream.confirmAccount))
            .WithCallback(
                [guid](QueryResult result)
                {
                    Stream& stream = GetStream();
                    stream.confirmQuerying = false;
                    if (stream.confirmGuid != guid)
                        return;

                    if (result)
                    {
                        RosterInsertConfirmed(result);
                        stream.confirmGuid = 0;
                        stream.nextCensus = 0;
                        return;
                    }

                    if (++stream.confirmTries < RetireCreateAttempts)
                    {
                        stream.confirmAt = Now() + CreateConfirmRetrySeconds;
                        return;
                    }

                    LOG_ERROR("playerbots",
                              "[Population] stream create: #{} not in characters after {} looks; not in the roster "
                              "until the next start",
                              guid, RetireCreateAttempts);
                    stream.confirmGuid = 0;
                }));
}

// The owed bot's free slot: the first roster account with one
void StartStreamSlots(Stream& stream)
{
    stream.querying = true;
    stream.queries.AddCallback(
        CharacterDatabase.AsyncQuery(SlotQuery(GetRotation().accounts))
            .WithCallback(
                [](QueryResult result)
                {
                    Stream& stream = GetStream();
                    stream.querying = false;
                    if (!result)
                    {
                        stream.retryAt = Now() + StreamRetrySeconds;
                        LOG_ERROR("playerbots", "[Population] stream: the character count query failed; again in {} s",
                                  StreamRetrySeconds);
                        return;
                    }

                    uint32 free = 0;
                    std::vector<ResizeSlot> const slots = FreeSlots(result, free);
                    if (slots.empty())
                    {
                        stream.retryAt = Now() + StreamRetrySeconds;
                        LOG_WARN("playerbots",
                                 "[Population] stream: no free character slot on the {} roster accounts (at most {} "
                                 "per account); again in {} s",
                                 GetRotation().accounts.size(), ResizeCharactersPerAccount, StreamRetrySeconds);
                        return;
                    }

                    stream.account = slots.front().account;
                }));
}

// The owed bot: the pair furthest below its share whose start area has room, made by the startup factory at its
// class's start level on the slot's account (marked as_player: it starts as a player's character, GP14), timed;
// then its confirm
void StreamCreate(Stream& stream, Rotation const& rotation, uint32 roster, uint32 now)
{
    uint32 const account = stream.account;
    stream.account = 0;
    // A replaced bot's creation is spent here, made or not: from now on the confirm counts the made bot
    stream.replaceOwed = false;
    stream.census = StreamCensusOf(rotation);
    stream.nextCensus = now + StreamCensusSeconds;
    PopulationPolicy::StreamChoice const choice = PopulationPolicy::StreamChoose(
        stream.cells, stream.deathKnightCells, stream.census, stream.settings, stream.wave);
    // The areas filled since the last census: the next tick waits for area_full
    if (choice.index < 0)
        return;

    PopulationPolicy::StreamCell const cell =
        choice.deathKnight ? stream.deathKnightCells[choice.index] : stream.cells[choice.index];
    uint32 const start = getMSTime();
    MadeBot made;
    if (!MakeBot(account, cell.cls, 0, made, cell.race))
    {
        ++stream.failed;
        stream.owed = false;
        LOG_WARN("playerbots",
                 "[Population] stream create failed: account {} race {} class {}: the factory made no character; the "
                 "next bot comes at the pace",
                 account, cell.race, cell.cls);
        return;
    }

    // GP14: the stream's bot starts as a player's character (its mark at once: a stop before its confirm keeps it)
    sRandomPlayerbotMgr.MarkOrigin(made.guid, LifecycleRules::Origin::Stream);
    uint32 const ms = GetMSTimeDiffToNow(start);
    stream.owed = false;
    ++stream.created;
    stream.deathKnights += choice.deathKnight;
    // GP20: the wave counts the creations while Death Knights may be made
    if (stream.settings.deathKnightPercent)
    {
        ++stream.wave.made;
        stream.wave.deathKnights += choice.deathKnight;
    }

    stream.createMsTotal += ms;
    stream.createMsMax = std::max(stream.createMsMax, ms);
    stream.recent.push_back(now);
    stream.lastCreated.push_front({made.name, made.guid, made.level, now});
    if (stream.lastCreated.size() > RetireRecordsKept)
        stream.lastCreated.pop_back();

    LOG_INFO(
        "playerbots",
        "[Population] stream create: {} (#{}, level {}, class {}, race {}, account {}), roster {} of {}, took {} ms",
        made.name, made.guid, made.level, cell.cls, made.race, account, roster + 1, stream.settings.ceiling, ms);
    WorldLog::Decision(made.guid, WorldLogFormat::DecisionKind::Population, "create",
                       choice.deathKnight ? "death_knight" : "stream", static_cast<float>(roster + 1),
                       {{"race", static_cast<float>(made.race)}, {"class", static_cast<float>(cell.cls)}});
    stream.confirmGuid = made.guid;
    stream.confirmAccount = account;
    stream.confirmTries = 0;
    StartStreamConfirm(stream);
}

// The roster as the stream counts it: a made bot from its creation, before its confirm puts it into the roster; a
// retired bot's owed replacement (the retired bot left the roster at its delete, the replacement joins at its confirm);
// GP52: a replaced bot's creation from the delete on
uint32 StreamRosterCount(Stream const& stream, Rotation const& rotation, Retire const& retire)
{
    return static_cast<uint32>(rotation.roster.Size() + retire.creates.owed.size()) + (stream.confirmGuid ? 1 : 0) +
           (stream.replaceOwed ? 1 : 0);
}

bool StreamResizing()
{
    Resize const& resize = GetResize();
    return resize.stage != ResizeStage::Idle || resize.confirming;
}

// GP52: the replacement's pick as the world thread knows it, one pass over the roster: the bots at the level cap that
// are never met, unprotected in memory and not refused by the queries within StreamRefusedSeconds. With `batch` also
// the picked race and class's such bots in RetireOrderKey order, at most RetireCandidates: the bots the queries check.
PopulationPolicy::StreamReplacement StreamReplaceSearch(Stream& stream, Retire const& retire, Rotation const& rotation,
                                                        uint32 now,
                                                        std::vector<PopulationPolicy::StreamReplaceBot>* batch)
{
    uint32 const capLevel = sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
    std::vector<PopulationPolicy::StreamReplaceBot> bots;
    for (PopulationRoster::Entry const& entry : rotation.roster.Entries())
    {
        uint32 const level = CachedLevel(entry.guid);
        if (level < capLevel)
            continue;

        auto const refused = stream.refused.find(entry.guid);
        if (refused != stream.refused.end())
        {
            if (now < refused->second)
                continue;

            stream.refused.erase(refused);
        }

        PopulationPolicy::RetireCandidate const candidate = RetireCandidateOf(retire, entry.guid);
        if (candidate.score > RetireMaxScore || candidate.protect)
            continue;

        bots.push_back({entry.guid, entry.race, entry.classId, level, 0, 0});
    }

    stream.census = StreamCensusOf(rotation);
    stream.nextCensus = now + StreamCensusSeconds;
    PopulationPolicy::StreamReplacement const pick =
        PopulationPolicy::StreamReplacePick(stream.cells, stream.deathKnightCells, stream.census, stream.settings,
                                            stream.wave, bots, capLevel, retire.seed);
    if (!pick.guid || !batch)
        return pick;

    batch->clear();
    for (PopulationPolicy::StreamReplaceBot const& bot : bots)
        if (bot.race == pick.race && bot.cls == pick.cls)
            batch->push_back(bot);

    uint32 const seed = retire.seed;
    std::sort(batch->begin(), batch->end(),
              [seed](PopulationPolicy::StreamReplaceBot const& a, PopulationPolicy::StreamReplaceBot const& b)
              {
                  uint32 const keyA = PopulationPolicy::RetireOrderKey(a.guid, seed);
                  uint32 const keyB = PopulationPolicy::RetireOrderKey(b.guid, seed);
                  return keyA != keyB ? keyA < keyB : a.guid < b.guid;
              });
    if (batch->size() > RetireCandidates)
        batch->resize(RetireCandidates);

    return pick;
}

// GP52: whether the stream goes on at the ceiling: a replacement may run (StreamMayReplace; a retire pass's queries are
// no reason to wait) and a bot may be deleted, assumed until a search finds none. While the stream waits at the
// ceiling, the roster is searched again every StreamRetrySeconds, never every tick.
bool StreamReplaceable(Stream& stream, Retire const& retire, Rotation const& rotation, uint32 roster, bool resizing,
                       uint32 now)
{
    if (!PopulationPolicy::StreamMayReplace(stream.settings, roster, resizing, false, false) ||
        now < stream.replaceRetryAt)
        return false;

    if (stream.wait != PopulationPolicy::StreamWait::Ceiling ||
        StreamReplaceSearch(stream, retire, rotation, now, nullptr).guid)
        return true;

    stream.replaceRetryAt = now + StreamRetrySeconds;
    return false;
}

// GP52: deletes the picked bot (its decision row first, while the bot still has its rows) and owes its creation
void StreamReplaceDelete(Stream& stream, PopulationPolicy::StreamReplacement const& pick, uint32 roster, uint32 now)
{
    CharacterCacheEntry const* entry =
        sCharacterCache->GetCharacterCacheByGuid(ObjectGuid::Create<HighGuid::Player>(pick.guid));
    if (!entry)
    {
        stream.owed = false;
        return;
    }

    std::string const name = entry->Name;
    uint32 const account = entry->AccountId;
    uint32 const level = entry->Level;
    WorldLog::Decision(pick.guid, WorldLogFormat::DecisionKind::Population, "delete", "ceiling",
                       static_cast<float>(roster),
                       {{"race", static_cast<float>(pick.race)},
                        {"class", static_cast<float>(pick.cls)},
                        {"held", static_cast<float>(pick.held)},
                        {"target", static_cast<float>(pick.target)},
                        {"deletable", static_cast<float>(pick.deletable)}});
    uint32 const start = getMSTime();
    BotStores::Delete(pick.guid, account);
    uint32 const ms = GetMSTimeDiffToNow(start);
    stream.replaceOwed = true;
    ++stream.replaced;
    stream.replaceMsTotal += ms;
    stream.replaceMsMax = std::max(stream.replaceMsMax, ms);
    stream.replacedRecent.push_back(now);
    stream.lastReplaced.push_front({name, pick.guid, level, now});
    if (stream.lastReplaced.size() > RetireRecordsKept)
        stream.lastReplaced.pop_back();

    LOG_INFO("playerbots",
             "[Population] stream replace: {} (#{}, level {}, class {}, race {}, account {}) deleted at the ceiling "
             "{}; its race and class held {} for a share of {:.1f}, {} bots deletable; took {} ms",
             name, pick.guid, level, pick.cls, pick.race, account, stream.settings.ceiling, pick.held, pick.target,
             pick.deletable, ms);
}

// GP52: the replacement's second half (world thread, from the query callbacks in RetireTick, where the manager's
// online set is known): the batch checked again with the queries' protections, fresh levels and scores and the gate
// (the world moved on while the queries ran), then the delete. A bot the queries found protected is remembered.
void FinishStreamReplace(RetirePass const& pass)
{
    Retire& retire = GetRetire();
    Stream& stream = GetStream();
    retire.busy = false;
    stream.replaceQuerying = false;
    std::vector<PopulationPolicy::StreamReplaceBot> batch = std::move(stream.replaceBatch);
    stream.replaceBatch.clear();
    uint32 const now = Now();
    if (pass.failed)
    {
        stream.owed = false;
        stream.replaceRetryAt = now + StreamRetrySeconds;
        LOG_ERROR("playerbots", "[Population] stream replace: a protection query failed; again in {} s",
                  StreamRetrySeconds);
        return;
    }

    Rotation const& rotation = GetRotation();
    uint32 const roster = StreamRosterCount(stream, rotation, retire);
    if (!Population::StreamOn() || !stream.owed ||
        !PopulationPolicy::StreamMayReplace(stream.settings, roster, StreamResizing(), false, stream.replaceOwed))
        return;

    bool refused = false;
    for (PopulationPolicy::StreamReplaceBot& bot : batch)
    {
        PopulationPolicy::RetireCandidate candidate = RetireCandidateOf(retire, bot.guid);
        auto const it = pass.protect.find(bot.guid);
        if (it != pass.protect.end() && it->second)
        {
            candidate.protect |= it->second;
            stream.refused[bot.guid] = now + StreamRefusedSeconds;
            ++stream.replaceRefused;
            refused = true;
            // Bots the user knows through a guild or a friend list (DH.2): logged once each
            if (candidate.protect & (PopulationPolicy::RetireGuildWithReal | PopulationPolicy::RetireFriendOfReal))
                LogRetireRefusal(retire, candidate);
        }

        bot.level = candidate.level;
        bot.score = candidate.score;
        bot.protect = candidate.protect;
    }

    stream.census = StreamCensusOf(rotation);
    stream.nextCensus = now + StreamCensusSeconds;
    PopulationPolicy::StreamReplacement const pick = PopulationPolicy::StreamReplacePick(
        stream.cells, stream.deathKnightCells, stream.census, stream.settings, stream.wave, batch,
        sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL), retire.seed);
    if (!pick.guid)
    {
        // A batch with refused bots: the next search leaves them out, at the pace; else the ceiling's wait
        stream.owed = false;
        if (!refused)
            stream.replaceRetryAt = now + StreamRetrySeconds;

        LOG_DEBUG("playerbots", "[Population] stream replace: none of the {} bots checked may be deleted",
                  batch.size());
        return;
    }

    StreamReplaceDelete(stream, pick, roster, now);
}

// GP52: at the ceiling the owed bot first needs a place: the search, then the picked race and class's protection
// queries; with nothing to delete the bot is not owed and the stream waits at the ceiling
void StartStreamReplace(Stream& stream, Retire& retire, Rotation const& rotation, uint32 now)
{
    std::vector<PopulationPolicy::StreamReplaceBot> batch;
    PopulationPolicy::StreamReplacement const pick = StreamReplaceSearch(stream, retire, rotation, now, &batch);
    if (!pick.guid)
    {
        stream.owed = false;
        stream.replaceRetryAt = now + StreamRetrySeconds;
        LOG_DEBUG("playerbots", "[Population] stream replace: nothing to delete ({} bots deletable)", pick.deletable);
        return;
    }

    auto pass = std::make_shared<RetirePass>();
    for (PopulationPolicy::StreamReplaceBot const& bot : batch)
        pass->batch.push_back(bot.guid);

    pass->seed = retire.seed;
    stream.replaceBatch = std::move(batch);
    stream.replaceQuerying = true;
    QueryProtections(retire, pass, FinishStreamReplace);
}

// The stream's tick (world thread, every StreamTickMs): its query callbacks, the wait and its rows, the pace, then at
// most one step of the owed bot: the clone accounts, at the ceiling the replacement's delete (GP52), the free slot, the
// creation. Nothing while it is off with nothing in flight and no wait to end.
void StreamTick(Stream& stream, uint32 now)
{
    bool const on = Population::StreamOn();
    if (!on && !stream.querying && !stream.account && !stream.confirmGuid && !stream.replaceOwed &&
        !PopulationPolicy::StreamWaitLogged(stream.wait))
        return;

    PLAYERBOT_CHECK_WORLD_THREAD("Population::StreamTick");
    stream.queries.ProcessReadyCallbacks();
    Rotation const& rotation = GetRotation();
    // The roster's first load comes from the login fill; a ladder server that only hosts makes no bots
    if (on && (!rotation.rosterLoaded || rotation.accounts.empty() || LadderMgr::Instance().IsHostedOnly()))
        return;

    if (stream.confirmGuid && !stream.confirmQuerying && now >= stream.confirmAt)
        StartStreamConfirm(stream);

    PopulationOptions const& options = Population::Options();
    stream.settings.perHour = on ? options.StreamPerHour : 0;
    stream.settings.opening = options.StreamOpening;
    stream.settings.startAreaLimit = options.StreamStartAreaLimit;
    stream.settings.deathKnightPercent =
        RandomPlayerbotFactory::DeathKnightMayBeMade() ? options.StreamDeathKnightPercent : 0;
    stream.settings.ceiling = Population::RosterBotCount(sPlayerbotAIConfig.MaxRandomBots);
    Retire& retire = GetRetire();
    uint32 const roster = StreamRosterCount(stream, rotation, retire);
    bool const resizing = StreamResizing();
    // GP52: at the ceiling the stream goes on while a replacement runs or may run
    bool const replaceable = stream.replaceQuerying || stream.replaceOwed ||
                             StreamReplaceable(stream, retire, rotation, roster, resizing, now);
    PopulationPolicy::StreamWait const wait = PopulationPolicy::StreamWaitFor(
        stream.settings, roster, resizing, StreamRoom(stream, rotation, now), replaceable);
    StreamNoteWait(stream, wait, roster, now);
    stream.rate = PopulationPolicy::StreamRate(stream.settings, roster);
    if (PopulationPolicy::StreamDue(stream.pace, stream.rate, wait, static_cast<uint32>(GameTime::GetUptime().count())))
        stream.owed = true;

    // A wait owes nothing, a replaced bot's creation included (the roster is one short then, never more)
    if (wait != PopulationPolicy::StreamWait::None)
    {
        stream.owed = false;
        stream.replaceOwed = false;
        stream.account = 0;
        return;
    }

    if (!stream.owed || stream.querying || stream.confirmGuid || stream.replaceQuerying)
        return;

    // A slot on a lab clone account is never taken: the retire's preparation loads them (its callback runs in
    // RetireTick)
    if (!retire.prepared)
    {
        if (!retire.busy && now >= stream.prepareAt)
        {
            StartRetirePrepare(retire);
            stream.prepareAt = now + StreamRetrySeconds;
        }

        return;
    }

    // GP52: at the ceiling a bot is deleted first (a retire pass's queries in flight: the next tick)
    if (!stream.replaceOwed && roster >= stream.settings.ceiling)
    {
        if (PopulationPolicy::StreamMayReplace(stream.settings, roster, resizing, retire.busy, false))
            StartStreamReplace(stream, retire, rotation, now);

        return;
    }

    // The replaced bot's creation is counted in `roster` already
    if (stream.account)
        StreamCreate(stream, rotation, roster - (stream.replaceOwed ? 1 : 0), now);
    else if (now >= stream.retryAt)
        StartStreamSlots(stream);
}

// The legal race and class pairs (the creation masks, the expansion, the core's player info) and their shares; once
// per config load
void LoadStreamConfig(bool reload)
{
    Stream& stream = GetStream();
    uint32 const raceMask = sWorld->getIntConfig(CONFIG_CHARACTER_CREATING_DISABLED_RACEMASK);
    uint32 const classMask = sWorld->getIntConfig(CONFIG_CHARACTER_CREATING_DISABLED_CLASSMASK);
    uint32 const expansion = sWorld->getIntConfig(CONFIG_EXPANSION);
    std::vector<PopulationPolicy::StreamPair> legal;
    for (uint8 race = RACE_HUMAN; race < sRaceMgr->GetMaxRaces(); ++race)
        for (uint8 cls = CLASS_WARRIOR; cls < MAX_CLASSES; ++cls)
            if (!(raceMask & (1u << (race - 1))) && !(classMask & (1u << (cls - 1))) &&
                RandomPlayerbotFactory::IsValidRaceClassCombination(race, cls, expansion))
                legal.push_back({race, cls, static_cast<uint8>(IsAlliance(race) ? 0 : 1)});

    stream.cells = PopulationPolicy::StreamShares(legal);
    stream.deathKnightCells = PopulationPolicy::StreamDeathKnightShares(legal);
    stream.nextCensus = 0;
    if (!Population::StreamOn())
        return;

    PopulationOptions const& options = Population::Options();
    bool const deathKnights = RandomPlayerbotFactory::DeathKnightMayBeMade() && !stream.deathKnightCells.empty();
    LOG_INFO("playerbots",
             "[Population] {}level-1 stream: {} per hour, opening below {} roster bots, start area limit {}, ceiling "
             "{}; {} race and class pairs; Death Knights {}",
             reload ? "reload: " : "", options.StreamPerHour, options.StreamOpening, options.StreamStartAreaLimit,
             Population::RosterBotCount(sPlayerbotAIConfig.MaxRandomBots), stream.cells.size(),
             deathKnights ? Acore::StringFormat("up to {} % of the creations, {} races",
                                                options.StreamDeathKnightPercent, stream.deathKnightCells.size())
                          : std::string("none (they may not be made)"));
}

// A start area's name: the race id it is named by
char const* StreamAreaName(uint8 area)
{
    switch (area)
    {
        case RACE_HUMAN:
            return "Human";
        case RACE_ORC:
            return "Orc and Troll";
        case RACE_DWARF:
            return "Dwarf and Gnome";
        case RACE_NIGHTELF:
            return "Night elf";
        case RACE_UNDEAD_PLAYER:
            return "Undead";
        case RACE_TAUREN:
            return "Tauren";
        case RACE_BLOODELF:
            return "Blood elf";
        case RACE_DRAENEI:
            return "Draenei";
        default:
            return "?";
    }
}

void PrintStream(ChatHandler* handler, uint32 now)
{
    Stream& stream = GetStream();
    if (!Population::StreamOn())
    {
        handler->PSendSysMessage("Stream: off ({}); {} made since the start",
                                 BotKind::FollowsTargets() ? "Playerbots.Population.Stream.PerHour = 0"
                                                           : "needs Playerbots.Population.FollowTargets = 1",
                                 stream.created);
        return;
    }

    PopulationOptions const& options = Population::Options();
    Rotation const& rotation = GetRotation();
    stream.recent.erase(
        std::remove_if(stream.recent.begin(), stream.recent.end(), [now](uint32 t) { return now >= t + 3600; }),
        stream.recent.end());
    handler->PSendSysMessage(
        "Stream: on; {} per hour, opening below {} roster bots (a bot every {} s), start area limit {}; ceiling {}, "
        "roster {}; pace now {} per hour",
        options.StreamPerHour, options.StreamOpening, PopulationPolicy::StreamOpeningSeconds,
        options.StreamStartAreaLimit, Population::RosterBotCount(sPlayerbotAIConfig.MaxRandomBots),
        rotation.roster.Size(), stream.rate);
    std::string const waits =
        PopulationPolicy::StreamWaitLogged(stream.wait)
            ? Acore::StringFormat("{} for {} s", PopulationPolicy::StreamWaitName(stream.wait), now - stream.waitSince)
            : std::string(stream.wait == PopulationPolicy::StreamWait::None ? "nothing" : "the roster's first load");
    handler->PSendSysMessage(
        "Stream totals: created {} this hour, {} in all, {} failed; {} ms per creation on average, {} at most; waits "
        "for {}{}",
        stream.recent.size(), stream.created, stream.failed, stream.created ? stream.createMsTotal / stream.created : 0,
        stream.createMsMax, waits, stream.confirmGuid ? "; a creation is being confirmed" : "");
    PopulationPolicy::StreamCensus const census = StreamCensusOf(rotation);
    std::string areas;
    for (uint8 const area : PopulationPolicy::StreamStartAreas)
    {
        auto const it = census.young.find(area);
        areas += Acore::StringFormat("{}{} {}", areas.empty() ? "" : ", ", StreamAreaName(area),
                                     it == census.young.end() ? 0 : it->second);
    }

    handler->PSendSysMessage("Start areas (roster bots of level {} or lower): {}", PopulationPolicy::StreamYoungLevel,
                             areas);
    uint32 const heroicLevel = sWorld->getIntConfig(CONFIG_START_HEROIC_PLAYER_LEVEL);
    if (stream.settings.deathKnightPercent && !stream.deathKnightCells.empty())
        handler->PSendSysMessage(
            "Death Knights: {} of {} roster bots of level {} and up (their share is one in {}); {} of the {} creations "
            "since they may be made (at most {} %); {} made since the start",
            census.highDeathKnights, census.high, heroicLevel, PopulationPolicy::StreamDeathKnightParts,
            stream.wave.deathKnights, stream.wave.made, stream.settings.deathKnightPercent, stream.deathKnights);
    else
        handler->PSendSysMessage("Death Knights: none made ({}); {} of {} roster bots of level {} and up",
                                 RandomPlayerbotFactory::DeathKnightMayBeMade()
                                     ? "Playerbots.Population.Stream.DeathKnightPercent = 0"
                                     : "they may not be made: Playerbots.DisableDeathKnightLogin, "
                                       "the expansion or the level cap",
                                 census.highDeathKnights, census.high, heroicLevel);
    // GP52: the replacements at the ceiling
    stream.replacedRecent.erase(std::remove_if(stream.replacedRecent.begin(), stream.replacedRecent.end(),
                                               [now](uint32 t) { return now >= t + 3600; }),
                                stream.replacedRecent.end());
    handler->PSendSysMessage(
        "Replaced at the ceiling (never-met bots at level {} deleted for new ones): {} this hour, {} in all; {} bots "
        "refused by the protection queries, {} remembered; {} ms per delete on average, {} at most{}",
        sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL), stream.replacedRecent.size(), stream.replaced,
        stream.replaceRefused, stream.refused.size(), stream.replaced ? stream.replaceMsTotal / stream.replaced : 0,
        stream.replaceMsMax,
        stream.replaceQuerying ? "; a replacement's queries are in flight"
                               : (stream.replaceOwed ? "; a replaced bot's creation is owed" : ""));
    for (RetireRecord const& record : stream.lastCreated)
        handler->PSendSysMessage("  stream created {} (#{}), level {}, {} s ago", record.name, record.guid,
                                 record.level, now - record.at);

    for (RetireRecord const& record : stream.lastReplaced)
        handler->PSendSysMessage("  stream replaced {} (#{}), level {}, {} s ago", record.name, record.guid,
                                 record.level, now - record.at);
}
}  // namespace

PopulationPolicy::LogoutFacts Population::LogoutFactsOf(Player* bot)
{
    PopulationPolicy::LogoutFacts facts;
    facts.inWorld = bot->IsInWorld();
    facts.teleporting = bot->IsBeingTeleported();
    facts.inFlight = bot->IsInFlight();
    facts.inCombat = bot->IsInCombat();
    facts.grouped = bot->GetGroup() != nullptr;
    facts.inBgOrArena = bot->InBattleground() || bot->InArena() || bot->InBattlegroundQueue();
    facts.inBattlefield = bot->InBattlefield();
    facts.lfgActive = sLFGMgr->GetState(bot->GetGUID()) != lfg::LFG_STATE_NONE;
    // Logged in over the cap by a ladder move (PvP gear comes off before a depart), or its team arrives or departs
    for (uint8 slot = 0; slot < LoadoutGrantRules::ARENA_TEAM_SLOTS && !facts.ladderMoving; ++slot)
    {
        uint32 const teamId = bot->GetArenaTeamId(slot);
        facts.ladderMoving = teamId && TeamActivity::Instance().IsMoving(teamId);
    }

    Map* map = bot->FindMap();
    facts.onInstanceableMap = map && map->Instanceable();
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    facts.gameClientMaster = botAI && botAI->HasGameClientMaster();
    facts.dead = !bot->IsAlive();
    // The asker alone too, before its group exists (groups and guilds WS1a); the world thread reads the book itself
    Group const* group = bot->GetGroup();
    facts.purpose = GroupPurposeMgr::Instance().ByAsker(bot->GetGUID().GetCounter()) ||
                    (group && GroupPurposeMgr::Instance().ByGroup(group->GetGUID().GetCounter()));
    facts.keptTeam = KeptTeams::Instance().IsKept(bot->GetGUID());
    return facts;
}

bool Population::IsRotation() { return s_followsTargets.load(std::memory_order_relaxed); }

PopulationOptions& Population::Options()
{
    static PopulationOptions options;
    return options;
}

void Population::LoadConfig(bool reload)
{
    BotKind::LoadLivingWorld();

    LOG_INFO("playerbots", "[Population] {}living world {}; random bot levels never go down", reload ? "reload: " : "",
             BotKind::LivingWorld() ? "on" : "off");

    // Read from sConfigMgr, not PlayerbotAIConfig: on ".reload config" the level-management values there are
    // reloaded by another script whose order against this one is not fixed.
    std::vector<char const*> const refused =
        PopulationPolicy::RefusedOptions(sConfigMgr->GetOption<bool>("Playerbots.DowngradeMaxLevelBot", false),
                                         sConfigMgr->GetOption<bool>("Playerbots.ResetBotLevel.Enabled", false),
                                         sConfigMgr->GetOption<bool>("Playerbots.LevelBrackets.Enabled", false));
    if (!refused.empty())
    {
        std::string names;
        for (char const* option : refused)
            names.append(names.empty() ? "" : ", ").append(option);
        LOG_WARN("playerbots",
                 "[Population] {} = 1 ignored: bot levels never go down, so the level brackets and the level reset "
                 "never run; set it to 0",
                 names);
    }

    Rotation& rotation = GetRotation();
    PopulationPolicy::RotationSettings& settings = rotation.settings;
    PopulationOptions const& options = Options();
    settings.intervalSeconds = options.IntervalSeconds;
    settings.meanSessionSeconds = 60 * options.MeanSessionMinutes;
    settings.minSessionSeconds = std::min<uint32>(settings.meanSessionSeconds, 60 * options.MinSessionMinutes);
    settings.acquaintedSharePct = options.AcquaintedSharePct;
    rotation.acquaintedMinScore = options.AcquaintedMinScore;
    rotation.nextTick = 0;
    if (!reload)
        rotation.schedule.SetSeed(static_cast<uint32>(GetEpochTime().count()));

    bool const wasOn = s_followsTargets.load(std::memory_order_relaxed);
    bool const on = BotKind::FollowsTargets();
    s_followsTargets.store(on, std::memory_order_relaxed);
    if (on)
        LOG_INFO("playerbots",
                 "[Population] {}Playerbots.Population.FollowTargets = 1: interval {} s, mean session {} min, min "
                 "session {} min, acquainted share {} % (score >= {})",
                 reload ? "reload: " : "", settings.intervalSeconds, settings.meanSessionSeconds / 60,
                 settings.minSessionSeconds / 60, settings.acquaintedSharePct, rotation.acquaintedMinScore);
    else
        LOG_INFO("playerbots", "[Population] {}{}: no rotation, no retirement", reload ? "reload: " : "",
                 BotKind::LivingWorld() ? "Playerbots.Population.FollowTargets = 0"
                                        : "Playerbots.Population.FollowTargets is off outside a living world");

    LoadRetireConfig(reload, wasOn, on);
    LoadStreamConfig(reload);
}

uint32 Population::GuardLevel(Player* bot, uint32 requestedLevel, char const* site)
{
    if (!bot)
        return requestedLevel;

    uint32 const currentLevel = bot->GetLevel();
    if (PopulationPolicy::KeepLevel(currentLevel, requestedLevel) == requestedLevel)
        return requestedLevel;

    if (!sRandomPlayerbotMgr.IsRandomBot(bot))
        return requestedLevel;

    LOG_WARN("playerbots", "[Population] {}: refused to lower {} from level {} to {}, kept {}", site, bot->GetName(),
             currentLevel, requestedLevel, currentLevel);

    return currentLevel;
}

uint32 Population::RosterBotCount(uint32 upstreamCount)
{
    if (!BotKind::FollowsTargets())
        return upstreamCount;

    return std::max(upstreamCount, Options().RosterSize);
}

uint32 Population::RosterAccountBotCount(uint32 upstreamCount)
{
    uint32 const roster = RosterBotCount(upstreamCount);
    return BotKind::FollowsTargets() ? PopulationPolicy::RosterAccountBots(roster, RosterCharactersFound()) : roster;
}

bool Population::StreamOn() { return BotKind::FollowsTargets() && Options().StreamPerHour > 0; }

std::vector<PopulationPolicy::RotationSwap> Population::RotationTick(std::vector<uint32> const& accounts,
                                                                     std::unordered_set<uint32> const& online,
                                                                     uint32 cap)
{
    std::vector<PopulationPolicy::RotationSwap> swaps;
    if (!IsRotation())
        return swaps;

    PLAYERBOT_CHECK_WORLD_THREAD("Population::RotationTick");
    Rotation& rotation = GetRotation();
    uint32 const now = Now();
    if (now < rotation.nextTick)
        return swaps;

    rotation.nextTick = now + rotation.settings.intervalSeconds;
    EnsureRoster(rotation, accounts);

    rotation.acquainted.clear();
    AcquaintanceMgr::Instance().CollectBots(rotation.acquaintedMinScore, rotation.acquainted);

    bool const noDeathKnights = sPlayerbotAIConfig.DisableDeathKnightLogin;
    LadderMgr const& ladder = LadderMgr::Instance();
    // GP13d: while the stream is on, the unacquainted bots at the level cap (in no arena team: rated play keeps its
    // share) go offline first; with it off the shares are the plain ones
    rotation.settings.capOfflineFirst = StreamOn();
    uint32 const capLevel = sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
    rotation.entries.clear();
    rotation.entries.reserve(rotation.roster.Size());
    for (PopulationRoster::Entry const& bot : rotation.roster.Entries())
    {
        PopulationPolicy::RotationEntry entry;
        entry.guid = bot.guid;
        entry.team = Player::TeamIdForRace(bot.race) == TEAM_ALLIANCE ? 0 : 1;
        entry.acquainted = rotation.acquainted.contains(bot.guid);
        entry.blocked = ladder.IsAway(bot.guid) || (noDeathKnights && bot.classId == CLASS_DEATH_KNIGHT);
        entry.online = online.contains(bot.guid);
        entry.pinned = entry.online && IsPinned(sRandomPlayerbotMgr.GetPlayerBot(bot.guid));
        if (rotation.settings.capOfflineFirst && CachedLevel(bot.guid) >= capLevel)
        {
            CharacterCacheEntry const* cached =
                sCharacterCache->GetCharacterCacheByGuid(ObjectGuid::Create<HighGuid::Player>(bot.guid));
            entry.atCap = cached && !InArenaTeam(*cached);
        }

        rotation.entries.push_back(entry);
    }

    rotation.settings.cap = cap;
    rotation.last = rotation.schedule.Tick(now, rotation.entries, rotation.settings);
    rotation.lastTick = now;
    ++rotation.ticks;
    swaps = rotation.last.swaps;

    // Online bots outside the roster (accounts changed) go within the budget; the login fill
    // takes roster bots in their place
    rotation.lastExtra = 0;
    if (!rotation.roster.Empty())
        for (uint32 const guid : online)
        {
            if (rotation.lastExtra >= std::max<uint32>(1, rotation.last.budget))
                break;

            if (rotation.roster.Contains(guid))
                continue;

            Player* extra = sRandomPlayerbotMgr.GetPlayerBot(guid);
            if (IsPinned(extra) || InArenaTeam(extra))
                continue;

            swaps.push_back({guid, 0});
            ++rotation.lastExtra;
        }

    for (PopulationPolicy::RotationSwap const& swap : rotation.last.swaps)
    {
        if (!rotation.acquainted.contains(swap.in))
        {
            LOG_DEBUG("playerbots", "[Population] rotation: {} ({}) out, {} ({}) in", BotName(swap.out), swap.out,
                      BotName(swap.in), swap.in);
            continue;
        }

        ++rotation.acquaintedLogins;
        LOG_INFO("playerbots", "[Population] rotation: acquainted bot {} ({}) logs in for {} ({}), owed {:.0f} s",
                 BotName(swap.in), swap.in, BotName(swap.out), swap.out, rotation.schedule.Credit(swap.in));
    }

    rotation.swaps += rotation.last.swaps.size();
    rotation.extraLogouts += rotation.lastExtra;
    LOG_INFO("playerbots",
             "[Population] rotation: {} swaps (budget {}), {} out of the roster, online {}/{}, roster {} (eligible "
             "{}, blocked {}, acquainted {}), shares acquainted {:.2f} other {:.2f}",
             rotation.last.swaps.size(), rotation.last.budget, rotation.lastExtra, online.size(), cap,
             rotation.roster.Size(), rotation.last.eligible, rotation.last.blocked, rotation.last.acquainted,
             rotation.last.shares.acquainted, rotation.last.shares.other);

    return swaps;
}

bool Population::InRoster(uint32 guid)
{
    Rotation const& rotation = GetRotation();
    return rotation.roster.Empty() || rotation.roster.Contains(guid);
}

bool Population::LoginBefore(uint32 a, uint32 b)
{
    Rotation const& rotation = GetRotation();
    uint32 const now = Now();
    uint32 const minSession = rotation.settings.minSessionSeconds;
    return PopulationPolicy::RotationSchedule::Before(rotation.schedule.Key(a, now, minSession),
                                                      rotation.schedule.Key(b, now, minSession));
}

bool Population::LogoutBefore(uint32 a, uint32 b)
{
    Rotation const& rotation = GetRotation();
    uint32 const now = Now();
    uint32 const minSession = rotation.settings.minSessionSeconds;
    return PopulationPolicy::RotationSchedule::LogoutBefore(rotation.schedule.Key(a, now, minSession),
                                                            rotation.schedule.Key(b, now, minSession));
}

void Population::NoteLogin(uint32 guid) { GetRotation().schedule.Note(guid, true, Now()); }

std::vector<PopulationRoster::Entry> const& Population::Roster(std::vector<uint32> const& accounts)
{
    Rotation& rotation = GetRotation();
    EnsureRoster(rotation, accounts);
    return rotation.roster.Entries();
}

void Population::ReloadRoster() { s_rosterReloads.fetch_add(1, std::memory_order_relaxed); }

void Population::RemoveFromRoster(uint32 guid)
{
    PLAYERBOT_CHECK_WORLD_THREAD("Population::RemoveFromRoster");
    Rotation& rotation = GetRotation();
    rotation.roster.Erase(guid);
    rotation.schedule.Forget(guid);
}

bool Population::IsRetire() { return s_followsTargets.load(std::memory_order_relaxed); }

void Population::RetireTick(std::unordered_set<uint32> const& online)
{
    Retire& retire = GetRetire();
    Resize& resize = GetResize();
    // Owed replacements are made even after Retire is switched off: their bots are deleted already
    if (!retire.busy && !retire.counting && retire.creates.owed.empty() && resize.stage == ResizeStage::Idle &&
        !resize.confirming && !IsRetire())
        return;

    PLAYERBOT_CHECK_WORLD_THREAD("Population::RetireTick");
    retire.online = &online;
    retire.queries.ProcessReadyCallbacks();
    if (resize.stage != ResizeStage::Idle)
        ResizeTick(resize, retire);

    retire.online = nullptr;
    uint32 const now = Now();
    if (!retire.creates.owed.empty())
        CreateOwedBots(retire, now);

    if (!IsRetire())
        return;

    if (!retire.counting && now >= retire.nextSummary)
        StartRetireSummary(retire, now);

    // No pass while a resize runs: both would pick from the same offline bots
    if (retire.busy || now < retire.nextPass || resize.stage != ResizeStage::Idle)
        return;

    retire.nextPass = now + retire.intervalSeconds;
    if (!retire.prepared)
        StartRetirePrepare(retire);
    else
        StartRetirePass(retire, now);
}

void Population::NoteEnumeration(uint64 micros, uint32 characters)
{
    PLAYERBOT_CHECK_WORLD_THREAD("Population::NoteEnumeration");
    ++enumerationCost.calls;
    enumerationCost.micros += micros;
    enumerationCost.maxMicros = std::max(enumerationCost.maxMicros, micros);
    enumerationCost.characters = characters;

    // a ramp of 3000 bots takes dozens of passes: a line every few of them, not only when the ramp ends
    if (enumerationCost.calls >= 10)
        FlushEnumeration();
}

void Population::FlushEnumeration()
{
    PLAYERBOT_CHECK_WORLD_THREAD("Population::FlushEnumeration");
    if (!enumerationCost.calls)
        return;

    LOG_INFO("playerbots", "[Population] {}", EnumerationLine());
    enumerationCost.calls = 0;
    enumerationCost.micros = 0;
    enumerationCost.maxMicros = 0;
    enumerationCost.characters = 0;
}

bool Population::HandleStatusCommand(ChatHandler* handler, char const* /*args*/)
{
    Rotation const& rotation = GetRotation();
    PopulationPolicy::RotationSettings const& settings = rotation.settings;
    PopulationPolicy::RotationTickResult const& last = rotation.last;
    uint32 const now = Now();

    handler->PSendSysMessage("Population: living world {}, rotation {}; roster {} characters, cap {}",
                             BotKind::LivingWorld() ? "on" : "off", IsRotation() ? "on" : "off", rotation.roster.Size(),
                             settings.cap);
    handler->PSendSysMessage(
        "Settings: interval {} s, mean session {} min, min session {} min, acquainted share {} % (score >= {})",
        settings.intervalSeconds, settings.meanSessionSeconds / 60, settings.minSessionSeconds / 60,
        settings.acquaintedSharePct, rotation.acquaintedMinScore);
    handler->PSendSysMessage("[Population] {}", EnumerationLine());
    PrintRetire(handler, now);
    PrintResize(handler, now);
    PrintStream(handler, now);
    if (!rotation.ticks)
    {
        handler->PSendSysMessage("No rotation tick yet");
        return true;
    }

    handler->PSendSysMessage(
        "Last tick {} s ago: eligible {}, blocked {}, acquainted {}, online {}, budget {}, swaps {}, out of the "
        "roster {}; shares acquainted {:.2f}, other {:.2f}",
        now - rotation.lastTick, last.eligible, last.blocked, last.acquainted, last.online, last.budget,
        last.swaps.size(), rotation.lastExtra, last.shares.acquainted, last.shares.other);
    handler->PSendSysMessage("Totals: ticks {}, swaps {}, acquainted logins {}, out-of-roster logouts {}",
                             rotation.ticks, rotation.swaps, rotation.acquaintedLogins, rotation.extraLogouts);

    uint32 listed = 0;
    for (PopulationPolicy::RotationEntry const& entry : rotation.entries)
    {
        if (!entry.acquainted)
            continue;

        if (++listed > 20)
        {
            handler->PSendSysMessage("  ... {} acquainted bots in all", last.acquainted);
            break;
        }

        handler->PSendSysMessage("  acquainted {} ({}): {}{}, owed {:.0f} s", BotName(entry.guid), entry.guid,
                                 entry.blocked ? "blocked" : (entry.online ? "online" : "offline"),
                                 entry.pinned ? " (pinned)" : "", rotation.schedule.Credit(entry.guid));
    }

    return true;
}

bool Population::HandleResizeCommand(ChatHandler* handler, char const* args)
{
    std::string const text = args ? args : "";
    if (text.empty())
    {
        PrintResize(handler, Now());
        return true;
    }

    size_t const space = text.find(' ');
    std::string const count = text.substr(0, space);
    bool const planOnly = space != std::string::npos && text.substr(space + 1) == "plan";
    if (count.empty() || count.size() > 6 || count.find_first_not_of("0123456789") != std::string::npos ||
        (space != std::string::npos && !planOnly))
    {
        handler->SendSysMessage(
            "Usage: .playerbots population resize [<count> [plan]]: the roster's new number of "
            "characters; plan only logs the plan");
        return false;
    }

    if (!IsRotation())
    {
        handler->SendSysMessage("Resize: needs Playerbots.Population.FollowTargets = 1");
        return false;
    }

    Resize& resize = GetResize();
    if (resize.stage != ResizeStage::Idle)
    {
        PrintResize(handler, Now());
        handler->SendSysMessage("Resize: one runs already; ask again when it is done");
        return false;
    }

    if (GetRotation().accounts.empty())
    {
        handler->SendSysMessage("Resize: the rotation has not loaded its roster yet; ask again after its first tick");
        return false;
    }

    // The last resize's confirm queries may still be in flight: their callbacks count `confirming` down
    std::string const last = resize.last;
    uint32 const confirming = resize.confirming;
    resize = Resize();
    resize.last = last;
    resize.confirming = confirming;
    resize.stage = ResizeStage::Plan;
    resize.target = static_cast<uint32>(std::stoul(count));
    resize.planOnly = planOnly;
    resize.startedAt = Now();
    handler->PSendSysMessage(
        "Resize: roster toward {} characters{}; the plan and the result go to Playerbots.log ([Population] resize)",
        resize.target, planOnly ? " (plan only)" : "");
    return true;
}

bool Population::HandleRetireCommand(ChatHandler* handler, char const* args)
{
    std::string const target = args ? args : "";
    std::string name = target;
    ObjectGuid guid = ObjectGuid::Empty;
    if (normalizePlayerName(name))
        guid = sCharacterCache->GetCharacterGuidByName(name);

    CharacterCacheEntry const* entry = guid.IsEmpty() ? nullptr : sCharacterCache->GetCharacterCacheByGuid(guid);
    if (!entry)
    {
        handler->PSendSysMessage("RETIRE {} refused missing", target);
        return false;
    }

    // Copies: the core's delete drops the cache entry
    std::string const botName = entry->Name;
    uint32 const account = entry->AccountId;
    std::vector<uint32> const& accounts = sPlayerbotAIConfig.RandomBotAccounts;
    if (std::find(accounts.begin(), accounts.end(), account) == accounts.end())
    {
        handler->PSendSysMessage("RETIRE {} refused account", botName);
        return false;
    }

    if (ObjectAccessor::FindConnectedPlayer(guid) && sRandomPlayerbotMgr.GetPlayerBot(guid))
        sRandomPlayerbotMgr.LogoutPlayerBot(guid);
    if (ObjectAccessor::FindConnectedPlayer(guid))
    {
        handler->PSendSysMessage("RETIRE {} refused online", botName);
        return false;
    }

    uint32 const counter = guid.GetCounter();
    std::size_t const statements = BotPastMgr::Instance().Statements(counter).size();
    std::size_t const colours = BotPastMgr::Instance().Colours(counter).size();
    BotStores::Delete(counter, account);
    handler->PSendSysMessage("RETIRE {} #{} deleted, past {} statements {} colours", botName, counter, statements,
                             colours);
    LOG_INFO("playerbots", "[Population] test retire: {} (#{}, account {}), past {} statements {} colours", botName,
             counter, account, statements, colours);
    return true;
}

class PopulationWorldScript : public WorldScript
{
public:
    PopulationWorldScript() : WorldScript("PopulationWorldScript", {WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE}) {}

    // A reload comes from the config tables' hook (ConfigTablesWorldScript), after its walk
    void OnStartup() override
    {
        BotStores::RegisterForget("roster", Population::RemoveFromRoster);  // the last forget, after the stores'
        Population::LoadConfig(false);
    }

    // GP13: the level-1 stream's tick; nothing while it is off and idle
    void OnUpdate(uint32 diff) override
    {
        Stream& stream = GetStream();
        stream.timer += diff;
        if (stream.timer < StreamTickMs)
            return;

        stream.timer = 0;
        StreamTick(stream, Now());
    }
};

void AddSC_population() { new PopulationWorldScript(); }
