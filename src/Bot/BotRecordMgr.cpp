/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BotRecordMgr.h"

#include <algorithm>
#include <sstream>

#include "CharacterCache.h"
#include "Chat.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "EventLog.h"
#include "EventLogFormat.h"
#include "EventWanted.h"
#include "GameTime.h"
#include "Group.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "PlayerbotsDatabase.h"
#include "ReachRule.h"
#include "SharedDefines.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StarterMgr.h"
#include "StringFormat.h"
#include "ThreadCheck.h"
#include "World.h"

using RecordRules::Kind;
using RecordRules::Row;

namespace
{
constexpr char const* COLUMNS = "guid, event_id, kind, time, map, zone, area, score, others, facts, expires";
constexpr std::size_t TEXT_LIMIT = 255;
// The fight row's cause: the bot's combat ended
constexpr std::string_view FIGHT_CAUSE = "combat_over";

uint32 Now() { return static_cast<uint32>(GameTime::GetGameTime().count()); }

bool IsBot(Player* player)
{
    PlayerbotAI* const botAI = player ? GET_PLAYERBOT_AI(player) : nullptr;
    return botAI && botAI->IsBotAI();
}

// "b<guid>" for a bot, "p<guid>" for a real player
std::string PersonToken(Player* player)
{
    return Acore::StringFormat("{}{}", IsBot(player) ? 'b' : 'p', player->GetGUID().GetCounter());
}

void AppendToken(std::string& out, std::string const& token)
{
    if (out.size() + token.size() + 1 > TEXT_LIMIT)
        return;
    if (!out.empty())
        out.push_back(' ');
    out += token;
}

uint8 RankOf(std::string_view word)
{
    for (uint32 rank = 0; rank < EventLog::RANK_COUNT; ++rank)
        if (word == EventLog::RANK_WORDS[rank])
            return static_cast<uint8>(rank);

    return RecordRules::RANK_NORMAL;
}

bool TeachesMount(uint32 spellId)
{
    SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
    if (!info)
        return false;

    for (SpellEffectInfo const& effect : info->Effects)
        if (effect.ApplyAuraName == SPELL_AURA_MOUNTED ||
            (effect.Effect == SPELL_EFFECT_SKILL && effect.MiscValue == SKILL_RIDING))
            return true;

    return false;
}

bool IsCraft(uint32 skillId)
{
    SkillLineEntry const* line = sSkillLineStore.LookupEntry(skillId);
    return line && (line->categoryId == SKILL_CATEGORY_PROFESSION || line->categoryId == SKILL_CATEGORY_SECONDARY);
}

std::string ZoneName(uint32 zone)
{
    AreaTableEntry const* area = sAreaTableStore.LookupEntry(zone);
    return area ? area->area_name[sWorld->GetDefaultDbcLocale()] : "an unknown place";
}

std::string InsertStatement(uint32 guid, Row const& row)
{
    return Acore::StringFormat(
        "INSERT IGNORE INTO playerbots_bot_record ({}) VALUES ({}, {}, {}, {}, {}, {}, {}, {}, "
        "'{}', '{}', {})",
        COLUMNS, guid, row.EventId, static_cast<uint32>(row.EventKind), row.Time, row.Map, row.Zone, row.Area,
        static_cast<uint32>(row.Score), row.Others, row.Facts, row.Expires);
}

std::string MovedStatement(uint32 guid, Row const& row)
{
    return Acore::StringFormat(
        "UPDATE playerbots_bot_record SET time = {} WHERE guid = {} AND event_id = {} AND kind = {}", row.Time, guid,
        row.EventId, static_cast<uint32>(row.EventKind));
}

std::string DeleteStatement(uint32 guid, Row const& row)
{
    return Acore::StringFormat("DELETE FROM playerbots_bot_record WHERE guid = {} AND event_id = {} AND kind = {}",
                               guid, row.EventId, static_cast<uint32>(row.EventKind));
}
}  // namespace

std::optional<uint32> ContinentOfZone(uint32 mapId, uint32 zone)
{
    uint32 const counted = GetVirtualMapForMapAndZone(mapId, zone);
    MapEntry const* map = sMapStore.LookupEntry(counted);
    return map && map->IsContinent() ? std::optional<uint32>(counted) : std::nullopt;
}

bool BotRecord::Active() { return BotRecordMgr::Instance().Active(); }

void BotRecordMgr::Load()
{
    std::lock_guard<std::mutex> guard(_lock);
    if (_active.load(std::memory_order_relaxed))
        return;

    // One query for all bots (startup, world thread)
    std::size_t count = 0;
    std::size_t visits = 0;
    if (QueryResult result = PlayerbotsDatabase.Query("SELECT MAX(event_id) FROM playerbots_bot_record"))
        _lastEventId = result->Fetch()[0].Get<uint32>();

    uint32 const now = Now();
    if (QueryResult result = PlayerbotsDatabase.Query(Acore::StringFormat(
            "SELECT {} FROM playerbots_bot_record WHERE expires = 0 OR expires > {}", COLUMNS, now)))
    {
        do
        {
            Field* fields = result->Fetch();
            std::optional<Kind> const kind = RecordRules::KindOf(fields[2].Get<uint8>());
            if (!kind)
                continue;

            Row row;
            row.EventId = fields[1].Get<uint32>();
            row.EventKind = *kind;
            row.Time = fields[3].Get<uint32>();
            row.Map = fields[4].Get<uint32>();
            row.Zone = fields[5].Get<uint32>();
            row.Area = fields[6].Get<uint32>();
            row.Score = fields[7].Get<uint8>();
            row.Others = fields[8].Get<std::string>();
            row.Facts = fields[9].Get<std::string>();
            row.Expires = fields[10].Get<uint32>();
            uint32 const guid = fields[0].Get<uint32>();
            if (row.EventKind == Kind::Visit)
            {
                RecordRules::CountTo(row, ContinentOfZone(row.Map, row.Zone));
                visits += _visits[guid].Load(std::move(row)) ? 1 : 0;
            }
            else
            {
                _rows[guid].push_back(std::move(row));
                ++count;
            }
        } while (result->NextRow());
    }

    PlayerbotsDatabase.Execute(
        Acore::StringFormat("DELETE FROM playerbots_bot_record WHERE expires <> 0 AND expires <= {}", now));

    _active.store(true, std::memory_order_release);
    LOG_INFO("playerbots", "Bot record loaded: {} rows of {} bots, {} visits, last event id {}", count, _rows.size(),
             visits, _lastEventId);
}

void BotRecordMgr::OnEvent(Player* player, EventLog::EventType type, std::string_view source, uint32 id, int64 amount)
{
    if (!player || !Active())
        return;

    using EventLog::EventType;
    Kind kind = Kind::Kill;
    switch (type)
    {
        case EventType::Kill:
            kind = Kind::Kill;
            break;
        case EventType::QuestDone:
            kind = Kind::Quest;
            break;
        case EventType::Equip:
            kind = Kind::Equip;
            break;
        case EventType::Level:
            kind = Kind::Level;
            break;
        case EventType::SkillUp:
            kind = Kind::Skill;
            break;
        case EventType::SpellLearn:
            kind = Kind::Spell;
            break;
        case EventType::TaxiNode:
            kind = Kind::Flight;
            break;
        case EventType::Death:
            kind = Kind::Death;
            break;
        case EventType::Resurrect:
            kind = Kind::Resurrect;
            break;
        case EventType::MapChange:
            if (source != "dungeon" && source != "raid")
                return;
            kind = Kind::Dungeon;
            break;
        default:
            return;
    }

    bool const bot = IsBot(player);
    if (!RecordRules::Records(kind, bot, player->GetGroup() != nullptr))
        return;

    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_TOTAL, "Record event");
    RecordRules::Facts facts;
    Event event;
    bool group = false;
    bool const handedOut = RecordRules::HandedOut(EventLog::SourceWordOf(EventLog::CurrentSource()));
    switch (kind)
    {
        case Kind::Kill:
            facts.Rank = RankOf(source);
            facts.LevelDiff = static_cast<int32>(std::clamp<int64>(amount, -100, 100));
            event.Facts = Acore::StringFormat("entry={};rank={};above={};", id, static_cast<uint32>(facts.Rank),
                                              std::max(facts.LevelDiff, 0));
            event.Others = Acore::StringFormat("n{}", id);
            group = true;
            break;
        case Kind::Quest:
            event.Facts = Acore::StringFormat("quest={};", id);
            break;
        case Kind::Equip:
            if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(id))
                facts.Quality = static_cast<uint8>(proto->Quality);
            facts.ItemLevelGain = static_cast<int32>(std::clamp<int64>(amount, -1000, 1000));
            event.Facts = Acore::StringFormat("item={};quality={};gain={};", id, static_cast<uint32>(facts.Quality),
                                              std::max(facts.ItemLevelGain, 0));
            break;
        case Kind::Level:
            facts.Level = id;
            event.Facts = Acore::StringFormat("level={};", id);
            break;
        case Kind::Skill:
            facts.Craft = IsCraft(id);
            facts.Skill = static_cast<uint32>(std::max<int64>(amount, 0));
            event.Facts = Acore::StringFormat("skill={};value={};", id, facts.Skill);
            break;
        case Kind::Spell:
            facts.Mount = TeachesMount(id);
            // A paid lesson keeps its price (the trainer's debit, SpellLearn's amount; a free spell has none)
            event.Facts = amount > 0 ? Acore::StringFormat("spell={};cost={};", id, amount)
                                     : Acore::StringFormat("spell={};", id);
            break;
        case Kind::Flight:
            event.Facts = Acore::StringFormat("node={};", id);
            break;
        case Kind::Death:
            event.Facts = Acore::StringFormat("by={};", source);
            if (source == "creature")
                event.Others = Acore::StringFormat("n{}", id);
            else if (source == "player" || source == "player_pet")
            {
                Player* const killer = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(id));
                event.Others = Acore::StringFormat("{}{}", killer && IsBot(killer) ? 'b' : 'p', id);
            }
            break;
        case Kind::Resurrect:
            event.Facts = Acore::StringFormat("how={};", source);
            break;
        case Kind::Dungeon:
            facts.Raid = source == "raid";
            event.Facts = Acore::StringFormat("map={};", id);
            break;
        default:
            break;
    }

    event.EventKind = kind;
    event.Score = RecordRules::Score(kind, facts);
    if (!RecordRules::Kept(event.Score) || (RecordRules::PlayOnly(kind) && handedOut))
    {
        if (pmo)
            pmo->finish();
        return;
    }

    // A kill above the low mark is shared by the killer's group: its bots alive on the map within reward distance. The
    // shared row's others name everyone at it, the killer too, so each participant's row names the others
    std::vector<Player*> participants;
    if (bot)
        participants.push_back(player);
    std::size_t const alone = event.Others.size();
    if (Group* const party = group ? player->GetGroup() : nullptr)
        for (GroupReference* ref = party->GetFirstMember(); ref; ref = ref->next())
        {
            Player* const member = ref->GetSource();
            if (!member || member == player || !ReachRule::InReach(player, member) || !member->IsAlive() ||
                !member->IsAtGroupRewardDistance(player))
                continue;

            AppendToken(event.Others, PersonToken(member));
            if (IsBot(member))
                participants.push_back(member);
        }
    if (event.Others.size() > alone)
        AppendToken(event.Others, PersonToken(player));

    // A person's kill with no bot at it leaves nothing
    if (!participants.empty())
        Record(participants, event);

    if (pmo)
        pmo->finish();
}

void BotRecordMgr::OnCombatEnter(Player* player)
{
    if (!player || player->GetCombatManager().GetPvPCombatRefs().empty() || !Active() || !IsBot(player))
        return;

    Map* const map = player->GetMap();
    if (!map || map->IsBattlegroundOrArena())
        return;

    Player const* const opponent = player->duel ? player->duel->Opponent : nullptr;
    std::vector<RecordRules::FightNotes::Person> enemies;
    for (auto const& [guid, reference] : player->GetCombatManager().GetPvPCombatRefs())
    {
        Unit* const other = reference ? reference->GetOther(player) : nullptr;
        Player* const enemy = other ? other->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
        if (enemy && enemy != player && enemy != opponent)
            enemies.push_back({enemy->GetGUID().GetCounter(), PersonToken(enemy)});
    }
    if (enemies.empty())
        return;

    std::lock_guard<std::mutex> guard(_lock);
    _fights.Enter({player->GetGUID().GetCounter(), PersonToken(player)}, enemies, Now());
    _openFights.store(_fights.Size(), std::memory_order_relaxed);
}

void BotRecordMgr::OnCombatLeave(Player* player, bool logout)
{
    if (!player || !_openFights.load(std::memory_order_relaxed))
        return;

    std::optional<RecordRules::FightNotes::Ended> ended;
    {
        std::lock_guard<std::mutex> guard(_lock);
        ended = _fights.Leave(player->GetGUID().GetCounter(), Now());
        _openFights.store(_fights.Size(), std::memory_order_relaxed);
    }
    if (ended && !logout)
        OnFightEnd(player, ended->Key, ended->Seconds, FIGHT_CAUSE, std::move(ended->Others));
}

void BotRecordMgr::OnFightEnd(Player* player, uint64 fightId, uint32 seconds, std::string_view cause,
                              std::string others)
{
    if (!player || !fightId || !Active() || !IsBot(player))
        return;

    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_TOTAL, "Record event");
    Event event;
    event.EventKind = Kind::Fight;
    event.Score = RecordRules::Score(Kind::Fight, {});
    event.Facts = Acore::StringFormat("fight={};cause={};seconds={};", fightId, cause, seconds);
    event.Others = std::move(others);
    if (event.Others.size() > TEXT_LIMIT)
        event.Others.resize(event.Others.rfind(' ', TEXT_LIMIT));
    event.ShareKey = fightId;
    Record({player}, event);
    if (pmo)
        pmo->finish();
}

void BotRecordMgr::OnZoneEnter(Player* player, uint32 zone, uint32 area)
{
    if (!player || !Active())
        return;

    PlayerbotAI* const botAI = PlayerbotsMgr::instance().GetPlayerbotAI(player);
    // A zone flown over is no visit; the update after the landing comes here again
    if (!botAI || !botAI->IsBotAI() || !RecordRules::EntersZone(player->IsInFlight(), botAI->landingDue))
        return;

    Map* const map = player->GetMap();
    if (!map || map->IsBattlegroundOrArena())
        return;

    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_TOTAL, "Record visit");
    RecordRules::VisitAt at;
    at.Map = map->GetId();
    at.Zone = zone;
    at.Area = area;
    at.Instance = map->IsDungeon();
    at.Continent = ContinentOfZone(at.Map, zone);
    uint32 const guid = player->GetGUID().GetCounter();
    std::vector<RecordRules::Visited> written;
    {
        std::lock_guard<std::mutex> guard(_lock);
        written = _visits[guid].Enter(at, Now(), _lastEventId);
    }

    for (RecordRules::Visited const& visited : written)
    {
        PlayerbotsDatabase.Execute(visited.Added ? InsertStatement(guid, visited.Visit)
                                                 : MovedStatement(guid, visited.Visit));
        EventLog::Emit(player, EventLog::EventType::Record, RecordRules::Word(Kind::Visit), visited.Visit.EventId,
                       visited.Visit.Score);
        if (visited.Added)
            StarterMgr::Instance().OnEvent(player, EventLog::EventType::Visit, RecordRules::Word(Kind::Visit),
                                           visited.Visit.EventId, visited.Visit.Score);
    }
    if (pmo)
        pmo->finish();
}

void BotRecordMgr::Record(std::vector<Player*> const& participants, Event const& event)
{
    uint32 const now = Now();
    std::vector<std::string> statements;
    std::vector<Player*> written;
    uint32 eventId = 0;
    {
        std::lock_guard<std::mutex> guard(_lock);
        eventId = event.ShareKey ? _share.Find(event.EventKind, event.ShareKey, now) : 0;
        if (!eventId)
        {
            eventId = ++_lastEventId;
            if (event.ShareKey)
                _share.Note(event.EventKind, event.ShareKey, eventId, now);
        }

        for (Player* const participant : participants)
        {
            Row row;
            row.EventId = eventId;
            row.EventKind = event.EventKind;
            row.Time = now;
            row.Map = participant->GetMapId();
            row.Zone = participant->GetZoneId();
            row.Area = participant->GetAreaId();
            row.Score = event.Score;
            row.Others = event.Others;
            row.Facts = event.Facts;
            row.Expires = RecordRules::Expires(event.Score, now);
            if (InsertLocked(participant->GetGUID().GetCounter(), std::move(row), now, statements))
                written.push_back(participant);
        }
    }

    for (std::string const& statement : statements)
        PlayerbotsDatabase.Execute(statement);

    char const* const word = RecordRules::Word(event.EventKind);
    for (Player* const participant : written)
        EventLog::Emit(participant, EventLog::EventType::Record, word, eventId, event.Score);
}

bool BotRecordMgr::InsertLocked(uint32 guid, Row row, uint32 now, std::vector<std::string>& statements)
{
    std::vector<Row>& rows = _rows[guid];
    for (Row const& existing : rows)
        if (existing.EventId == row.EventId && existing.EventKind == row.EventKind)
            return false;

    statements.push_back(InsertStatement(guid, row));
    rows.push_back(std::move(row));
    for (Row const& removed : RecordRules::Prune(rows, now))
        statements.push_back(DeleteStatement(guid, removed));

    std::optional<RecordRules::MergePlan> plan = RecordRules::PlanMerge(rows, now);
    if (!plan)
        return true;

    for (auto it = plan->Merged.rbegin(); it != plan->Merged.rend(); ++it)
    {
        statements.push_back(DeleteStatement(guid, rows[*it]));
        rows.erase(rows.begin() + static_cast<std::ptrdiff_t>(*it));
    }

    plan->Stay.EventId = ++_lastEventId;
    statements.push_back(InsertStatement(guid, plan->Stay));
    rows.push_back(std::move(plan->Stay));
    return true;
}

std::vector<Row> BotRecordMgr::Rows(uint32 guid)
{
    std::lock_guard<std::mutex> guard(_lock);
    auto const found = _rows.find(guid);
    return found == _rows.end() ? std::vector<Row>() : found->second;
}

std::vector<Row> BotRecordMgr::Visits(uint32 guid)
{
    std::lock_guard<std::mutex> guard(_lock);
    auto const found = _visits.find(guid);
    return found == _visits.end() ? std::vector<Row>() : found->second.Rows();
}

void BotRecordMgr::Forget(uint32 guid)
{
    PLAYERBOT_CHECK_WORLD_THREAD("BotRecordMgr::Forget");
    std::lock_guard<std::mutex> guard(_lock);
    _rows.erase(guid);
    _visits.erase(guid);
}

bool BotRecordMgr::HandleRecordCommand(ChatHandler* handler, char const* args)
{
    std::istringstream in(args ? args : "");
    std::string target;
    in >> target;
    BotRecordMgr& mgr = Instance();
    if (target.empty())
    {
        std::size_t rows = 0;
        std::size_t bots = 0;
        std::size_t visits = 0;
        {
            std::lock_guard<std::mutex> guard(mgr._lock);
            bots = mgr._rows.size();
            for (auto const& [guid, list] : mgr._rows)
                rows += list.size();
            for (auto const& [guid, book] : mgr._visits)
                visits += book.Size();
        }

        handler->PSendSysMessage("Bot record: {} rows of {} bots, {} visits, {}", rows, bots, visits,
                                 mgr.Active() ? "taking events" : "not loaded");
        handler->PSendSysMessage("Usage: .playerbots record <bot name|guid>");
        return true;
    }

    ObjectGuid guid = ObjectGuid::Empty;
    std::string name = target;
    if (std::optional<uint32> const number = Acore::StringTo<uint32>(target))
        guid = ObjectGuid::Create<HighGuid::Player>(*number);
    else if (normalizePlayerName(name))
        guid = sCharacterCache->GetCharacterGuidByName(name);

    CharacterCacheEntry const* character = guid.IsEmpty() ? nullptr : sCharacterCache->GetCharacterCacheByGuid(guid);
    if (!character)
    {
        handler->PSendSysMessage("No character {}.", target);
        return false;
    }

    std::vector<Row> rows = mgr.Rows(guid.GetCounter());
    std::sort(rows.begin(), rows.end(), [](Row const& a, Row const& b) { return a.Time < b.Time; });
    std::size_t const permanent =
        static_cast<std::size_t>(std::count_if(rows.begin(), rows.end(), [](Row const& row) { return !row.Expires; }));
    std::vector<Row> visits = mgr.Visits(guid.GetCounter());
    std::sort(visits.begin(), visits.end(), [](Row const& a, Row const& b) { return a.Time < b.Time; });
    handler->PSendSysMessage("Record of {}: {} rows, {} permanent, {} visits", character->Name, rows.size(), permanent,
                             visits.size());
    for (Row const& row : rows)
        handler->PSendSysMessage("RECORD {} {} {} score {} {} {}", character->Name, row.EventId,
                                 RecordRules::Word(row.EventKind), static_cast<uint32>(row.Score),
                                 row.Expires ? "recent" : "permanent", ZoneName(row.Zone));
    // LC18e: "VISIT <name> <event id> zone|dungeon|continent map <map> zone <zone> time <unix seconds> <zone name>"
    for (Row const& row : visits)
    {
        std::optional<RecordRules::VisitPlace> const place = RecordRules::VisitPlaceOf(row);
        handler->PSendSysMessage("VISIT {} {} {} map {} zone {} time {} {}", character->Name, row.EventId,
                                 place ? RecordRules::VisitWord(*place) : "other", row.Map, row.Zone, row.Time,
                                 ZoneName(row.Zone));
    }

    return true;
}
