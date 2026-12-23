/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "FriendMgr.h"

#include <chrono>
#include <shared_mutex>
#include <string>
#include <string_view>

#include "AcquaintanceConfig.h"
#include "AcquaintanceMgr.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "FriendsConfig.h"
#include "GameTime.h"
#include "Group.h"
#include "GroupMgr.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "PlannerIndexes.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotsDatabase.h"
#include "RandomPlayerbotMgr.h"
#include "StringFormat.h"
#include "ThreadCheck.h"
#include "Timer.h"

namespace
{
constexpr uint32 MS_PER_SECOND = 1000;
constexpr size_t LIST_LIMIT = 50;
constexpr char const* CHECK_USAGE = "FRIENDS check: wants <bot> pairs=N seconds=S goals=G (at least one)";
constexpr char const* SET_USAGE = "FRIENDS set: wants <bot> <bot> <minutes>";

// The published view (WS11b): swapped whole, readers keep theirs
Planner::SharedSlot<FriendRules::FriendView> friendViewSlot;

uint32 Now() { return static_cast<uint32>(GameTime::GetGameTime().count()); }

std::string NameOf(uint32 guid)
{
    std::string name;
    if (!sCharacterCache->GetCharacterNameByGuid(ObjectGuid::Create<HighGuid::Player>(guid), name))
        name = "#" + std::to_string(guid);
    return name;
}

// A character's low guid by name, online or not; 0 when none
uint32 GuidByName(std::string_view name)
{
    if (name.empty())
        return 0;
    std::string const text(name);
    if (Player* online = ObjectAccessor::FindPlayerByName(text))
        return online->GetGUID().GetCounter();
    return sCharacterCache->GetCharacterGuidByName(text).GetCounter();
}

// Whole seconds that elapsed reached the interval: returns them and keeps the remainder; 0 otherwise
uint32 TakeSeconds(uint32& elapsed, uint32 diff, uint32 intervalSeconds)
{
    if (!intervalSeconds)
        return 0;

    elapsed += diff;
    if (elapsed < intervalSeconds * MS_PER_SECOND)
        return 0;

    uint32 const seconds = elapsed / MS_PER_SECOND;
    elapsed -= seconds * MS_PER_SECOND;
    return seconds;
}

std::string DescribePair(FriendRules::Pair const& pair, uint32 bot, uint32 now, FriendRules::Tuning const& tuning)
{
    uint32 const partner = pair.a == bot ? pair.b : pair.a;
    uint32 const score = FriendRules::Effective(pair, now, tuning);
    return Acore::StringFormat("{} score {} seconds {} goals {} met {}s ago{}", NameOf(partner), score,
                               pair.groupSeconds, pair.goals, FriendRules::Apart(pair.lastMet, now),
                               score >= tuning.friendScore ? " friend" : "");
}
}  // namespace

FriendRules::Tuning FriendMgr::TuningNow()
{
    FriendsConfig const& config = sPlayerbotAIConfig.Friends;
    FriendRules::Tuning tuning;
    tuning.pointsPerGroupMinute = config.PointsPerGroupMinute;
    tuning.pointsPerGoal = config.PointsPerGoal;
    tuning.maxScore = config.MaxScore;
    tuning.friendScore = config.FriendScore;
    tuning.maxFriends = config.MaxFriends;
    tuning.fadeSeconds = config.FadeSeconds;
    return tuning;
}

void FriendMgr::Load()
{
    // Runs in OnBeforeWorldInitialized, before the world thread is known to the thread checks
    uint32 const start = getMSTime();
    uint32 const now = Now();
    FriendRules::Tuning const tuning = TuningNow();
    PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_FRIENDSHIP_ALL);
    if (PreparedQueryResult result = PlayerbotsDatabase.Query(stmt))
    {
        do
        {
            Field* fields = result->Fetch();
            FriendRules::Pair pair;
            pair.a = fields[0].Get<uint32>();
            pair.b = fields[1].Get<uint32>();
            pair.firstMet = fields[2].Get<uint32>();
            pair.lastMet = fields[3].Get<uint32>();
            pair.groupSeconds = fields[4].Get<uint32>();
            pair.goals = fields[5].Get<uint32>();
            pair.score = fields[6].Get<uint32>();
            // An expired or malformed row is deleted at the first flush (by its stored columns)
            if (!_book.Load(pair, now, tuning))
                _deletes.insert((static_cast<uint64>(pair.a) << 32) | pair.b);
        } while (result->NextRow());
    }

    PublishView();
    LOG_INFO("server.loading", ">> Loaded {} bot friendship pairs of {} bots ({} faded out) in {} ms", _book.Size(),
             _book.Bots(), _deletes.size(), GetMSTimeDiffToNow(start));
}

void FriendMgr::Update(uint32 diff)
{
    PLAYERBOT_CHECK_WORLD_THREAD("FriendMgr::Update");
    Sample(diff);

    _flushElapsed += diff;
    if (_flushElapsed >= sPlayerbotAIConfig.Friends.FlushSeconds * MS_PER_SECOND)
    {
        _flushElapsed = 0;
        Flush();
    }
}

void FriendMgr::Shutdown()
{
    PLAYERBOT_CHECK_WORLD_THREAD("FriendMgr::Shutdown");
    // Asynchronous like every flush, so it runs after the earlier ones; closing the pool waits for the queue
    Flush();
    LOG_INFO("playerbots", "Friends: {} pairs, {} rows written and {} deleted since startup", _book.Size(),
             _rowsWritten, _rowsDeleted);
}

void FriendMgr::ForgetBot(uint32 bot)
{
    PLAYERBOT_CHECK_WORLD_THREAD("FriendMgr::ForgetBot");
    for (uint64 const key : _book.Forget(bot))
    {
        _dirty.erase(key);
        _viewStale = true;
    }
}

void FriendMgr::AddGoal(uint32 groupId)
{
    PLAYERBOT_CHECK_WORLD_THREAD("FriendMgr::AddGoal");
    Group* group = groupId ? sGroupMgr->GetGroupByGUID(groupId) : nullptr;
    if (!group)
        return;

    _members.clear();
    for (Group::MemberSlot const& slot : group->GetMemberSlots())
        if (sRandomPlayerbotMgr.IsRandomBot(slot.guid.GetCounter()))
            _members.push_back(slot.guid.GetCounter());

    uint32 const now = Now();
    FriendRules::Tuning const tuning = TuningNow();
    for (size_t i = 0; i < _members.size(); ++i)
        for (size_t j = i + 1; j < _members.size(); ++j)
            _book.Goal(_members[i], _members[j], now, tuning, _changes);
    _members.clear();
    Apply(_changes);
}

void FriendMgr::Befriend(uint32 a, uint32 b)
{
    PLAYERBOT_CHECK_WORLD_THREAD("FriendMgr::Befriend");
    _book.Befriend(a, b, Now(), TuningNow(), _changes);
    Apply(_changes);
}

// World thread, while no map update runs: players and groups are only read here. Each player costs a pointer test
// (most bots have no group); the pair work is per group and its online random bots. A battleground or battlefield
// raid is skipped: its members' own groups are their original groups, which count
void FriendMgr::Sample(uint32 diff)
{
    uint32 const seconds = TakeSeconds(_groupElapsed, diff, sPlayerbotAIConfig.Acquaintance.GroupSampleSeconds);
    if (!seconds)
        return;

    PLAYERBOT_CHECK_WORLD_THREAD("FriendMgr::Sample");
    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_TOTAL, "Friends group pass");
    auto const start = std::chrono::steady_clock::now();
    {
        std::shared_lock<std::shared_mutex> guard(*HashMapHolder<Player>::GetLock());
        for (auto const& entry : ObjectAccessor::GetPlayers())
        {
            Player* player = entry.second;
            if (!player || !player->IsInWorld())
                continue;

            Group* group = player->GetGroup();
            if (group && !group->isBGGroup() && !group->isBFGroup() && _seen.insert(group).second)
                _groups.push_back(group);

            Group* original = player->GetOriginalGroup();
            if (original && original != group && _seen.insert(original).second)
                _groups.push_back(original);
        }
    }

    uint32 const now = Now();
    FriendRules::Tuning const tuning = TuningNow();
    for (Group* group : _groups)
        MeetGroup(group, now, seconds, tuning);
    Apply(_changes);

    ++_passes;
    _lastPassGroups = static_cast<uint32>(_groups.size());
    _groups.clear();
    _seen.clear();
    _lastPassMicroseconds = static_cast<uint32>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
    if (pmo)
        pmo->finish();
}

void FriendMgr::MeetGroup(Group* group, uint32 now, uint32 seconds, FriendRules::Tuning const& tuning)
{
    if (group->GetMembersCount() < 2)
        return;

    _members.clear();
    for (GroupReference* reference = group->GetFirstMember(); reference; reference = reference->next())
    {
        Player* member = reference->GetSource();
        if (member && member->IsInWorld() && sRandomPlayerbotMgr.IsRandomBot(member))
            _members.push_back(member->GetGUID().GetCounter());
    }

    for (size_t i = 0; i < _members.size(); ++i)
        for (size_t j = i + 1; j < _members.size(); ++j)
            _book.Meet(_members[i], _members[j], now, seconds, tuning, _changes);
    _members.clear();
}

void FriendMgr::Apply(FriendRules::Changes& changes)
{
    // In order: the last entry of a key decides; a flush deletes before it writes, so an erased and re-created pair
    // ends as its new row
    if (!changes.empty())
        _viewStale = true;
    for (FriendRules::Change const& change : changes)
    {
        if (change.erased)
        {
            _dirty.erase(change.key);
            _deletes.insert(change.key);
        }
        else
            _dirty.insert(change.key);
    }
    changes.clear();
}

void FriendMgr::Flush()
{
    // Before the early return: a forgotten bot leaves the book without a row to write
    if (_viewStale)
        PublishView();
    if (_dirty.empty() && _deletes.empty())
        return;

    PlayerbotsDatabaseTransaction transaction = PlayerbotsDatabase.BeginTransaction();
    for (uint64 const key : _deletes)
    {
        PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_FRIENDSHIP);
        stmt->SetData(0, FriendRules::KeyA(key));
        stmt->SetData(1, FriendRules::KeyB(key));
        transaction->Append(stmt);
    }

    for (uint64 const key : _dirty)
    {
        FriendRules::Pair const* pair = _book.FindKey(key);
        if (!pair)
            continue;

        PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_REP_FRIENDSHIP);
        stmt->SetData(0, pair->a);
        stmt->SetData(1, pair->b);
        stmt->SetData(2, pair->firstMet);
        stmt->SetData(3, pair->lastMet);
        stmt->SetData(4, pair->groupSeconds);
        stmt->SetData(5, pair->goals);
        stmt->SetData(6, pair->score);
        transaction->Append(stmt);
    }

    _rowsDeleted += _deletes.size();
    _rowsWritten += _dirty.size();
    _deletes.clear();
    _dirty.clear();
    PlayerbotsDatabase.CommitTransaction(transaction);
}

// No thread check: Load runs before the world thread is known to the checks; the other callers check themselves
void FriendMgr::PublishView()
{
    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_TOTAL, "Friends view");
    auto view = std::make_shared<FriendRules::FriendView>(FriendRules::BuildView(_book, Now(), TuningNow()));
    view->sequence = ++_viewSequence;
    friendViewSlot.Publish(std::move(view));
    _viewStale = false;
    if (pmo)
        pmo->finish();
}

std::shared_ptr<FriendRules::FriendView const> Friends::View()
{
    static std::shared_ptr<FriendRules::FriendView const> const empty =
        std::make_shared<FriendRules::FriendView const>();
    std::shared_ptr<FriendRules::FriendView const> view = friendViewSlot.Current();
    return view ? view : empty;
}

std::vector<std::pair<uint32, uint32>> FriendMgr::FriendsOf(uint32 bot) const
{
    PLAYERBOT_CHECK_WORLD_THREAD("FriendMgr::FriendsOf");
    return _book.FriendsOf(bot, Now(), TuningNow());
}

uint32 FriendMgr::Knows(uint32 bot, uint32 other)
{
    PLAYERBOT_CHECK_WORLD_THREAD("FriendMgr::Knows");
    if (!bot || !other || bot == other)
        return 0;

    if (!sRandomPlayerbotMgr.IsRandomBot(other))
        return AcquaintanceMgr::Instance().GetScore(other, bot);

    FriendRules::Pair const* pair = Instance()._book.Find(bot, other);
    FriendRules::Tuning const tuning = TuningNow();
    return pair && !FriendRules::Expired(*pair, Now(), tuning) ? FriendRules::Effective(*pair, Now(), tuning) : 0;
}

bool FriendMgr::HandleListCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("FriendMgr::HandleListCommand");
    FriendMgr& mgr = Instance();
    std::vector<std::string_view> const words = GroupPurposeRules::Words(args ? std::string_view(args) : "");
    if (words.empty())
    {
        handler->PSendSysMessage(
            "FRIENDS: {} pairs of {} bots, {} dirty, {} deletes queued, {} rows written and {} "
            "deleted; {} group passes, the last {} us over {} groups",
            mgr._book.Size(), mgr._book.Bots(), mgr._dirty.size(), mgr._deletes.size(), mgr._rowsWritten,
            mgr._rowsDeleted, mgr._passes, mgr._lastPassMicroseconds, mgr._lastPassGroups);
        return true;
    }

    std::string const name(words[0]);
    uint32 const bot = GuidByName(name);
    if (!bot)
    {
        handler->SendErrorMessage("FRIENDS {}: refused, no such character", name);
        return false;
    }

    uint32 const now = Now();
    FriendRules::Tuning const tuning = TuningNow();
    std::vector<std::pair<uint32, uint32>> const list = mgr._book.FriendsOf(bot, now, tuning);
    uint32 friends = 0;
    for (auto const& [partner, score] : list)
        if (score >= tuning.friendScore)
            ++friends;
    handler->PSendSysMessage("FRIENDS {}: {} pairs, {} friends (friend score {}, at most {})", name, list.size(),
                             friends, tuning.friendScore, tuning.maxFriends);
    for (size_t i = 0; i < list.size() && i < LIST_LIMIT; ++i)
        if (FriendRules::Pair const* pair = mgr._book.Find(bot, list[i].first))
            handler->PSendSysMessage("FRIENDS {}: {}", name, DescribePair(*pair, bot, now, tuning));

    // The view other threads read (WS11b): equal to the lines above right after a publish
    std::shared_ptr<FriendRules::FriendView const> const view = Friends::View();
    std::vector<std::pair<uint32, uint32>> const& seen = view->Of(bot);
    std::string pairs;
    for (size_t i = 0; i < seen.size() && i < LIST_LIMIT; ++i)
        pairs += Acore::StringFormat(", {} {}", NameOf(seen[i].first), seen[i].second);
    handler->PSendSysMessage("FRIENDS {} view #{}: {} pairs{}", name, view->sequence, seen.size(), pairs);
    return true;
}

bool FriendMgr::HandleSetCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("FriendMgr::HandleSetCommand");
    std::vector<std::string_view> const words = GroupPurposeRules::Words(args ? std::string_view(args) : "");
    uint32 minutes = 0;
    if (words.size() != 3 || !GroupPurposeRules::ParseUint(words[2], minutes))
    {
        handler->SendErrorMessage(SET_USAGE);
        return false;
    }

    std::string const first(words[0]);
    std::string const second(words[1]);
    uint32 const a = GuidByName(first);
    uint32 const b = GuidByName(second);
    if (!a || !b || a == b || !sRandomPlayerbotMgr.IsRandomBot(a) || !sRandomPlayerbotMgr.IsRandomBot(b))
    {
        handler->SendErrorMessage("FRIENDS set {} {}: refused, wants two different random bots", first, second);
        return false;
    }

    FriendMgr& mgr = Instance();
    uint32 const now = Now();
    FriendRules::Tuning const tuning = TuningNow();
    mgr._book.Set(a, b, now, minutes, tuning, mgr._changes);
    mgr.Apply(mgr._changes);
    // At once, so the console and a scenario read the new pair in the view too
    mgr.PublishView();
    FriendRules::Pair const* pair = mgr._book.Find(a, b);
    if (!pair)
        handler->PSendSysMessage("FRIENDS set {} {}: ok, the pair is gone ({})", first, second,
                                 minutes ? "it left at once, the weakest over a cap" : "0 minutes");
    else
        handler->PSendSysMessage("FRIENDS set {} {}: ok, {}", first, second, DescribePair(*pair, a, now, tuning));
    return true;
}

bool FriendMgr::HandleCheckCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("FriendMgr::HandleCheckCommand");
    std::string_view const text = args ? std::string_view(args) : std::string_view();
    std::vector<std::string_view> const words = GroupPurposeRules::Words(text);
    FriendRules::CheckWants wants;
    if (words.empty() || !FriendRules::ParseCheck(
                             text.substr(static_cast<size_t>(words[0].data() + words[0].size() - text.data())), wants))
    {
        handler->SendErrorMessage(CHECK_USAGE);
        return false;
    }

    std::string const name(words[0]);
    uint32 const bot = GuidByName(name);
    if (!bot)
    {
        handler->SendErrorMessage("FRIENDS check {}: refused, no such character", name);
        return false;
    }

    FriendMgr& mgr = Instance();
    uint32 const now = Now();
    FriendRules::Tuning const tuning = TuningNow();
    std::vector<std::pair<uint32, uint32>> const list = mgr._book.FriendsOf(bot, now, tuning);
    std::vector<FriendRules::Pair const*> pairs;
    std::string facts = "pairs " + std::to_string(list.size());
    for (auto const& [partner, score] : list)
        if (FriendRules::Pair const* pair = mgr._book.Find(bot, partner))
        {
            pairs.push_back(pair);
            facts += ", mate " + DescribePair(*pair, bot, now, tuning);
        }

    // One sample interval either side: the samples add whole intervals
    std::string const gaps = FriendRules::CheckGaps(wants, pairs, sPlayerbotAIConfig.Acquaintance.GroupSampleSeconds);
    std::string const reply = gaps.empty() ? Acore::StringFormat("FIXTURE check {}: ok, {}", name, facts)
                                           : Acore::StringFormat("FIXTURE check {}: gap, {}; {}", name, gaps, facts);
    LOG_INFO("playerbots", "{}", reply);
    handler->SendSysMessage(reply);
    return true;
}
