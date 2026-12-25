/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "StarterMgr.h"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <limits>

#include "BotWatch.h"
#include "BridgePerception.h"
#include "BridgeTexts.h"
#include "EventLog.h"
#include "EventLogFormat.h"
#include "EventWanted.h"
#include "Group.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Timer.h"
#include "WorldLog.h"

namespace
{
using StarterRules::Kind;

static_assert(std::size(BridgeTexts::Starters::SENTENCES) == StarterRules::KIND_COUNT, "a starter sentence per kind");
static_assert(std::size(BridgeTexts::Starters::DETAIL_LEADS) == StarterRules::KIND_COUNT, "a detail lead per kind");

uint64 NowMs()
{
    return static_cast<uint64>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Acore::Time::SteadyNow().time_since_epoch()).count());
}

uint8 RankOf(std::string_view word)
{
    for (uint32 rank = 0; rank < EventLog::RANK_COUNT; ++rank)
        if (word == EventLog::RANK_WORDS[rank])
            return static_cast<uint8>(rank);

    return RecordRules::RANK_NORMAL;
}

StarterRules::Facts FactsOf(Kind kind, std::string_view source, uint32 id, int64 amount)
{
    StarterRules::Facts facts;
    switch (kind)
    {
        case Kind::Loot:
            // An Equip event is an item the bot now wears; one in the bag is no starter
            facts.Worn = true;
            facts.HandedOut = RecordRules::HandedOut(EventLog::SourceWordOf(EventLog::CurrentSource()));
            facts.Record.ItemLevelGain = static_cast<int32>(std::clamp<int64>(amount, -1000, 1000));
            if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(id))
                facts.Record.Quality = static_cast<uint8>(proto->Quality);
            break;
        case Kind::Kill:
            facts.Record.Rank = RankOf(source);
            facts.Record.LevelDiff = static_cast<int32>(std::clamp<int64>(amount, -100, 100));
            break;
        case Kind::Level:
            facts.HandedOut = RecordRules::HandedOut(EventLog::SourceWordOf(EventLog::CurrentSource()));
            facts.Record.Level = id;
            facts.LevelUp = static_cast<int64>(id) > amount;
            break;
        case Kind::Quest:
            facts.HandedOut = RecordRules::HandedOut(EventLog::SourceWordOf(EventLog::CurrentSource()));
            break;
        case Kind::Visit:
            facts.First = true;
            break;
        case Kind::Need:
            facts.Begun = id == 1;
            break;
        default:
            break;
    }

    return facts;
}
}  // namespace

void StarterMgr::OnLogin(Player* player)
{
    if (!player || !IsPersonPlayer(player))
        return;

    std::lock_guard<std::mutex> guard(_lock);
    if (std::find(_listeners.begin(), _listeners.end(), player->GetGUID()) == _listeners.end())
        _listeners.push_back(player->GetGUID());
    _online.store(static_cast<uint32>(_listeners.size()), std::memory_order_release);
}

void StarterMgr::OnLogout(Player* player)
{
    if (!player)
        return;

    std::lock_guard<std::mutex> guard(_lock);
    _listeners.erase(std::remove(_listeners.begin(), _listeners.end(), player->GetGUID()), _listeners.end());
    _inbox.Forget(player->GetGUID().GetCounter());
    _online.store(static_cast<uint32>(_listeners.size()), std::memory_order_release);
}

bool Starters::Online() { return StarterMgr::Instance().Online(); }

void StarterMgr::OnEvent(Player* bot, EventLog::EventType type, std::string_view source, uint32 id, int64 amount)
{
    if (!Online() || !bot)
        return;

    StarterRules::Row const* row = StarterRules::RowFor(type);
    if (!row || IsPersonPlayer(bot) || !bot->IsInWorld())
        return;

    Offer(bot, *row, FactsOf(row->StarterKind, source, id, amount));
}

void StarterMgr::OnWish(Player* bot, StarterRules::Kind kind, std::string_view what)
{
    if (!Online() || !bot || IsPersonPlayer(bot) || !bot->IsInWorld())
        return;

    std::size_t const index = static_cast<std::size_t>(kind);
    if (index >= StarterRules::KIND_COUNT || (kind != Kind::Wish && kind != Kind::Suggest))
        return;

    Offer(bot, StarterRules::TABLE[index], {}, nullptr, StarterRules::Scope::Whisper, what);
}

void StarterMgr::OnWishStep(Player* bot, uint32 group, CompanyWishes::Ticked const& step)
{
    CompanyRules::Wish const& wish = step.wish;
    std::string_view const kind = CompanyRules::WishKindWord(wish.kind);
    CompanyRules::WishClass const cls = CompanyRules::ClassOf(wish.kind);
    if (step.say)
    {
        std::string_view const reason = step.errand.reason.empty() ? kind : std::string_view(step.errand.reason);
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Company, "wish", kind, wish.urgency,
                           {{CompanyRules::WishClassWord(cls), 0.0f}, {reason, 0.0f}}, group);
        Instance().OnWish(bot, cls == CompanyRules::WishClass::GroupChoice ? Kind::Suggest : Kind::Wish, kind);
    }
    if (step.before != wish.state)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Company, "wish_state",
                           CompanyRules::WishStateWord(wish.state), wish.urgency, {{kind, 0.0f}}, group);
}

void StarterMgr::OnAnswer(Player* bot, Player* person, std::string_view reply)
{
    if (!Online() || !bot || !person || IsPersonPlayer(bot) || !bot->IsInWorld())
        return;

    Offer(bot, StarterRules::TABLE[static_cast<std::size_t>(Kind::Answer)], {}, person, StarterRules::Scope::Whisper,
          reply);
}

void StarterMgr::OnAsk(Player* bot, Player* person, bool yell, std::string_view detail)
{
    if (!Online() || !bot || !person || IsPersonPlayer(bot) || !bot->IsInWorld())
        return;

    Offer(bot, StarterRules::TABLE[static_cast<std::size_t>(Kind::Ask)], {}, person,
          yell ? StarterRules::Scope::Yell : StarterRules::Scope::Whisper, detail);
}

void StarterMgr::Offer(Player* bot, StarterRules::Row const& rowRef, StarterRules::Facts const& facts, Player* to,
                       StarterRules::Scope toScope, std::string_view detail)
{
    StarterRules::Row const* row = &rowRef;
    std::vector<ObjectGuid> listeners;
    {
        std::lock_guard<std::mutex> guard(_lock);
        listeners = _listeners;
    }

    // A real player in the bot's group hears it in the party wherever it is; else the nearest one of its side that
    // perceives it within a say
    StarterRules::Seen seen;
    ObjectGuid heard;
    Group* const group = bot->GetGroup();
    if (to && to->IsInWorld())
    {
        seen.Perceived = true;
        seen.Where = toScope;
        seen.ScopeKey = bot->GetGUID().GetCounter();
        heard = to->GetGUID();
    }
    float nearest = std::numeric_limits<float>::max();
    for (ObjectGuid const& guid : to ? std::vector<ObjectGuid>{} : listeners)
    {
        Player* const player = ObjectAccessor::FindConnectedPlayer(guid);
        // A watcher (BotWatch) is an observer at the bot's side, not a player it meets
        if (!player || !player->IsInWorld() || BotWatch::IsWatcher(player))
            continue;

        if (group && group->IsMember(guid))
        {
            seen.Perceived = true;
            seen.Where = StarterRules::Scope::Party;
            seen.ScopeKey = group->GetGUID().GetCounter();
            heard = guid;
            break;
        }

        if (!PlayerbotBridge::Perceives(player, bot))
            continue;

        float const distance = player->GetExactDist(bot);
        if (StarterRules::TakesSay(player->GetTeamId() == bot->GetTeamId(), distance, nearest))
        {
            nearest = distance;
            seen.Perceived = true;
            seen.Where = StarterRules::Scope::Say;
            seen.ScopeKey = bot->GetGUID().GetCounter();
            heard = guid;
        }
    }

    uint32 const botId = bot->GetGUID().GetCounter();
    uint64 const now = NowMs();
    StarterRules::Verdict verdict;
    {
        std::lock_guard<std::mutex> guard(_lock);
        verdict = StarterRules::Decide(*row, facts, botId, seen, now, _book);
        if (verdict.Result == StarterRules::Outcome::Offer)
        {
            _book.Note(botId, seen, row->StarterKind, now);
            // The listener may have logged out since the copy: its queue then waits for nobody
            if (std::find(_listeners.begin(), _listeners.end(), heard) != _listeners.end())
            {
                StarterRules::Entry entry;
                entry.Bot = botId;
                entry.StarterKind = row->StarterKind;
                entry.Salience = verdict.Salience;
                entry.Where = seen.Where;
                entry.AtMs = now;
                entry.Detail = std::string(detail.substr(0, StarterRules::DETAIL_MAX));
                _inbox.Push(heard.GetCounter(), std::move(entry));
            }
        }
    }

    // The rows go out after the lock: Emit comes back through WorldLogWriter::OnEvent, which finds no row for them
    if (verdict.Result == StarterRules::Outcome::Offer)
        EventLog::Emit(bot, EventLog::EventType::Starter, StarterRules::Word(row->StarterKind), verdict.Salience,
                       static_cast<int64>(seen.Where));
    else if (verdict.Result == StarterRules::Outcome::Drop)
        EventLog::Emit(bot, EventLog::EventType::StarterDrop, StarterRules::Word(verdict.Why), verdict.Salience,
                       static_cast<int64>(row->StarterKind));
}

std::vector<StarterRules::Entry> StarterMgr::Queued(ObjectGuid listener) const
{
    return _inbox.Since(listener.GetCounter(), 0);
}

std::vector<StarterRules::Entry> StarterMgr::Since(ObjectGuid listener, uint64 afterSeq) const
{
    _read.store(true, std::memory_order_relaxed);
    return _inbox.Since(listener.GetCounter(), afterSeq);
}

std::vector<ObjectGuid> StarterMgr::Listeners() const
{
    std::lock_guard<std::mutex> guard(_lock);
    return _listeners;
}
