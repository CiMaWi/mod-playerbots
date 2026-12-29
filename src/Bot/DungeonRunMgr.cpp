/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DungeonRunMgr.h"

#include <string_view>

#include "Chat.h"
#include "DungeonRunConfig.h"
#include "EventLog.h"
#include "GameTime.h"
#include "Group.h"
#include "GroupMgr.h"
#include "GroupPurposeMgr.h"
#include "InstanceSaveMgr.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "Playerbots.h"
#include "PlayerbotsDatabase.h"
#include "RandomPlayerbotMgr.h"
#include "ThreadCheck.h"
#include "Timer.h"

using namespace DungeonRunRules;

namespace
{
constexpr uint32 PASS_MS = 1000;
constexpr uint32 MAX_PREPARE_SECONDS = 3600;
constexpr char const* PREPARE_USAGE = "DUNGEON prepare: usage prepare <seconds 1..3600> | prepare cancel";

uint32 Now() { return static_cast<uint32>(GameTime::GetGameTime().count()); }

ObjectGuid PlayerGuid(uint32 counter) { return ObjectGuid::Create<HighGuid::Player>(counter); }

// The creature a fighting member attacks, else one that attacks it; 0 for none
uint32 FightEntry(Player const* member)
{
    if (Unit const* victim = member->GetVictim(); victim && victim->IsCreature())
        return victim->GetEntry();
    for (Unit const* attacker : member->getAttackers())
        if (attacker && attacker->IsCreature())
            return attacker->GetEntry();

    return 0;
}

uint32 Since(uint32 now, uint32 since) { return since && now > since ? now - since : 0; }

// The dungeon map of the asker's purpose (its target's catalogue entry); 0 without a purpose or a target
uint32 DungeonMap(uint32 asker)
{
    std::shared_ptr<GroupPurposeMgr::View const> const view = GroupPurposeMgr::Instance().CurrentView();
    auto const entry = view->byAsker.find(asker);
    return entry != view->byAsker.end() ? GroupPurposeMgr::DungeonMapOf(entry->second) : 0;
}

CompanyRules::Roster RosterOf(uint32 groupId)
{
    return GroupPurposeMgr::RosterOf(groupId ? sGroupMgr->GetGroupByGUID(groupId) : nullptr);
}
}  // namespace

DungeonRunMgr::DungeonRunMgr() : _book(GroupPurposeMgr::Instance().Parties()) {}

void DungeonRunMgr::Load()
{
    // Runs in OnBeforeWorldInitialized, before the world thread is known to the thread checks
    uint32 const start = getMSTime();
    PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_DUNGEON_RUN_ALL);
    if (PreparedQueryResult result = PlayerbotsDatabase.Query(stmt))
    {
        do
        {
            Field* fields = result->Fetch();
            Record record;
            record.asker = fields[0].Get<uint32>();
            // A stored kind beyond the enum stays unknown: Startup drops a row that is not Admissible
            record.kind = static_cast<SaveKind>(fields[1].Get<uint8>());
            record.reason = fields[2].Get<std::string>();
            record.map = fields[3].Get<uint16>();
            record.instance = fields[4].Get<uint32>();
            record.killMask = fields[5].Get<uint32>();
            record.members = ParseMembers(fields[6].Get<std::string>()).value_or(std::vector<uint32_t>());
            record.version = fields[7].Get<uint8>();
            record.progress = fields[8].Get<std::string>();
            _loaded.push_back(std::move(record));
        } while (result->NextRow());
    }

    LOG_INFO("server.loading", ">> Loaded {} saved dungeon runs in {} ms", _loaded.size(), GetMSTimeDiffToNow(start));
}

void DungeonRunMgr::RegisterDriver(DriverHooks const& hooks)
{
    _driver = hooks;
    _hasDriver = true;
}

void DungeonRunMgr::Update(uint32 diff)
{
    PLAYERBOT_CHECK_WORLD_THREAD("DungeonRunMgr::Update");
    _passElapsed += diff;
    if (_passElapsed < PASS_MS)
        return;
    _passElapsed = 0;

    uint32 const now = Now();
    if (!_started)
    {
        // After the purposes' group check: a purpose whose group is gone has ended, its row goes with Startup
        if (!GroupPurposeMgr::Instance().GroupsChecked())
            return;
        Startup(now);
    }
    Pass(now);
}

// The first pass, once: rows without a live dungeon or raid purpose and rows that are not admissible go; every member
// of a remaining row and of a run-step purpose without one logs in now, ahead of the population; such a purpose ends
// no_record once its members are online (a later pass), so that the walk out reaches them
void DungeonRunMgr::Startup(uint32 now)
{
    _started = true;
    _restoreSince = now;
    std::vector<PurposeFacts> purposes;
    for (GroupPurposeRules::Purpose const* purpose : GroupPurposeMgr::Instance().All())
        if (GroupPurposeRules::EntersInstance(purpose->kind))
            purposes.push_back(
                {purpose->asker, purpose->step,
                 purpose->step == GroupPurposeRules::RUN_STEP ? MembersOf(purpose->asker) : std::vector<uint32>(),
                 CompanyRules::FirstPerson(RosterOf(purpose->group)) != 0});

    StartupResult const result = _book.Startup(now, _loaded, purposes);
    for (uint32 const asker : result.dropRows)
    {
        LOG_INFO("playerbots",
                 "Dungeon run: the saved run of {} has no live dungeon purpose or is not admissible, its "
                 "row deleted",
                 asker);
        DeleteRow(asker);
    }

    std::vector<uint32> logins;
    size_t noRecord = 0;
    uint32 const uptime = static_cast<uint32>(GameTime::GetUptime().count());
    for (uint32 const asker : result.login)
    {
        Book::Run const* run = _book.Find(asker);
        std::vector<uint32> const members = run ? run->record.members : MembersOf(asker);
        logins.insert(logins.end(), members.begin(), members.end());
        if (!run || run->noRecord)
        {
            ++noRecord;
            continue;
        }
        GroupPurposeMgr::Instance().NoteRunPlace(asker, {run->record.map, run->record.instance});
        _savedText[asker] =
            std::string(SaveKindWord(run->record.kind)) + (run->record.reason.empty() ? "" : " " + run->record.reason);
        // The record taken: the members it names and the seconds since the server started
        EmitRow(asker, run->record.map, "restored", static_cast<uint32>(run->record.members.size()), uptime);
    }
    // Groups-3 GC19: a party with a person has no record. Its bots are there when the person comes back
    for (uint32 const asker : result.waiting)
        if (GroupPurposeRules::Purpose const* purpose = GroupPurposeMgr::Instance().ByAsker(asker))
            for (CompanyRules::Member const& member : RosterOf(purpose->group))
                if (member.who == CompanyRules::Who::RandomBot)
                    logins.push_back(member.guid);
    _loaded.clear();
    if (!logins.empty())
    {
        // The `rndbot login` path (RandomPlayerbotMgr): each member gets its "add" mark and logs in now, the bot
        // count follows the marked bots; it logs its own reply line
        std::string command = "login";
        for (uint32 const guid : logins)
            command += " " + std::to_string(guid);
        LOG_INFO("playerbots",
                 "Dungeon run: {} saved runs, {} purposes without a record, {} with a person; their members log in",
                 result.login.size() - noRecord, noRecord, result.waiting.size());
        RandomPlayerbotMgr::HandlePlayerbotConsoleCommand(nullptr, command.c_str());
    }
    Refresh();
}

void DungeonRunMgr::Pass(uint32 now)
{
    uint32 const wait = DungeonRunConfigStorage().RestoreWaitSeconds;
    PassResult result = _book.Pass(
        now, [this, now](uint32 asker) { return RunFactsOf(asker, now); },
        [this](uint32 asker, Record const& record) { return RestoreFactsOf(asker, record); }, wait);

    if (result.saved)
        Save(result.write, now);
    Release(result.release);
    uint32 const waited = now > _restoreSince ? now - _restoreSince : 0;
    for (RestoreAct const& act : result.acts)
        Execute(act, waited);

    // A run that became settled in this preparation: its row, once
    if (_book.CurrentPhase() == Phase::Preparing)
        for (auto const& [asker, run] : _book.Runs())
            if (run.state == State::Settled && _settledRows.insert(asker).second)
                EmitRow(asker, _book.PlaceOf(asker).map, "settled", 0, Since(now, _prepareSince));
    Refresh();
}

// One transaction, DELETE then INSERT per asker; the rows of the save follow it. The driver's export fills version
// and progress (none: 0 and empty), the instance's save the kill mask
void DungeonRunMgr::Save(std::vector<Record>& write, uint32 now)
{
    PlayerbotsDatabaseTransaction trans = PlayerbotsDatabase.BeginTransaction();
    for (Record& record : write)
    {
        if (InstanceSave* save = sInstanceSaveMgr->GetInstanceSave(record.instance))
            record.killMask = save->GetCompletedEncounterMask();
        if (_hasDriver && _driver.exportProgress)
        {
            record.version = _driver.version;
            record.progress = _driver.exportProgress(record.asker);
        }

        PlayerbotsDatabasePreparedStatement* del = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_DUNGEON_RUN);
        del->SetData(0, record.asker);
        trans->Append(del);
        PlayerbotsDatabasePreparedStatement* ins = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_INS_DUNGEON_RUN);
        ins->SetData(0, record.asker);
        ins->SetData(1, static_cast<uint8>(record.kind));
        ins->SetData(2, record.reason);
        ins->SetData(3, static_cast<uint16>(record.map));
        ins->SetData(4, record.instance);
        ins->SetData(5, record.killMask);
        ins->SetData(6, FormatMembers(record.members));
        ins->SetData(7, record.version);
        ins->SetData(8, record.progress);
        trans->Append(ins);
    }
    PlayerbotsDatabase.DirectCommitTransaction(trans);

    uint32 const prepared = Since(now, _prepareSince);
    for (Record const& record : write)
    {
        std::string text = std::string(SaveKindWord(record.kind));
        if (!record.reason.empty())
            text += " " + record.reason;
        uint32 index = 0;
        uint32 value = prepared;
        if (record.kind == SaveKind::Settled && _settledRows.insert(record.asker).second)
            EmitRow(record.asker, record.map, "settled", 0, prepared);
        else if (record.kind == SaveKind::Unsettled)
        {
            // What held the run: a fight's creature and its seconds so far, a sequence's name and its seconds
            Held const& held = _held[record.asker];
            if (held.reason == Unsettled::Fight)
            {
                index = held.fightEntry;
                value = Since(now, held.fightSince);
            }
            else if (held.reason == Unsettled::Sequence)
            {
                if (!held.sequenceName.empty())
                    text += " " + held.sequenceName;
                value = Since(now, held.sequenceSince);
            }
        }
        _savedText[record.asker] = text;
        EmitRow(record.asker, record.map, "saved " + text, index, value);
    }
    LOG_INFO("playerbots", "Dungeon run: the preparation ended after {} s, {} runs saved", prepared, write.size());
}

// A restore verdict; the act's row is deleted. A walk out ends the purpose through its held end (failed with the
// reason, or a leaving row's stored end, which writes no second end row)
void DungeonRunMgr::Execute(RestoreAct const& act, uint32 waited)
{
    if (act.reason != EndReason::NoRecord)
        DeleteRow(act.asker);
    EndReason reason = act.reason;
    if (act.act == Act::Resume)
    {
        if (_hasDriver && _driver.resume && _driver.resume(act.asker, act.record))
        {
            EmitRow(act.asker, act.record.map, "resumed", 0, waited);
            LOG_INFO("playerbots", "Dungeon run: the run of {} resumed after {} s", act.asker, waited);
            return;
        }
        // The driver refused the resume (its progress unreadable, or its start refused; its warning says why): the run
        // cannot go on and its members walk out. Its row is deleted above
        _book.Gone(act.asker);
        reason = EndReason::Refused;
    }

    GroupPurposeRules::EndReason end = act.storedEnd;
    if (reason != EndReason::None)
    {
        end = GroupPurposeRules::EndReason::Failed;
        EmitRow(act.asker, DungeonMap(act.asker), "end abandoned " + std::string(EndWord(reason)), 0, waited);
    }
    LOG_INFO("playerbots", "Dungeon run: the restore of {} ends its purpose {} ({}) after {} s", act.asker,
             GroupPurposeRules::EndWord(end), reason != EndReason::None ? EndWord(reason) : "as stored", waited);
    if (_hasDriver && _driver.release)
        _driver.release(act.asker);
    GroupPurposeMgr::Instance().HoldRunEnd(act.asker, end);
}

void DungeonRunMgr::Release(ReleaseResult const& release)
{
    for (uint32 const asker : release.released)
        if (_hasDriver && _driver.unhold)
            _driver.unhold(asker);
    for (uint32 const asker : release.deleteRows)
    {
        DeleteRow(asker);
        _savedText.erase(asker);
    }
}

RunFacts DungeonRunMgr::RunFactsOf(uint32 asker, uint32 now)
{
    RunFacts facts;
    bool combat = false;
    uint32 entry = 0;
    for (uint32 const guid : MembersOf(asker))
    {
        MemberFacts member;
        member.guid = guid;
        if (Player* player = ObjectAccessor::FindConnectedPlayer(PlayerGuid(guid)))
        {
            member.online = true;
            member.alive = player->IsAlive();
            member.map = player->GetMapId();
            member.instance = player->GetInstanceId();
            member.transfer = !player->IsInWorld() || player->IsBeingTeleported();
            member.combat = player->IsInCombat();
            if (member.combat && !entry)
                entry = FightEntry(player);
            combat = combat || member.combat;
        }
        facts.members.push_back(member);
    }
    GroupPurposeRules::Purpose const* purpose = GroupPurposeMgr::Instance().ByAsker(asker);
    if (Group* group = purpose && purpose->group ? sGroupMgr->GetGroupByGUID(purpose->group) : nullptr)
        facts.rollOpen = !group->GetRollSnapshots().empty();
    DriverFacts driver;
    if (_hasDriver && _driver.facts)
        driver = _driver.facts(asker);
    facts.sequence = driver.sequence;
    facts.boundaryHolds = driver.boundaryHolds;

    // The tracking: since when this fight and this sequence hold the run (first seen by a pass of this preparation)
    Held& held = _held[asker];
    PartyRecord::RunPlace const place = _book.PlaceOf(asker);
    held.reason = _book.Find(asker) ? FirstUnsettled(facts, place.map, place.instance) : Unsettled::None;
    if (!combat)
    {
        held.fightSince = 0;
        held.fightEntry = 0;
    }
    else
    {
        if (!held.fightSince)
            held.fightSince = now;
        if (entry)
            held.fightEntry = entry;
    }
    bool const sequence = driver.sequence || !driver.boundaryHolds;
    if (!sequence || driver.sequenceName != held.sequenceName)
        held.sequenceSince = 0;
    if (sequence && !held.sequenceSince)
        held.sequenceSince = now;
    held.sequenceName = sequence ? driver.sequenceName : std::string();

    return facts;
}

RestoreFacts DungeonRunMgr::RestoreFactsOf(uint32 asker, Record const& record) const
{
    RestoreFacts facts;
    for (uint32 const guid : record.members)
    {
        RestoreMember member;
        member.guid = guid;
        if (Player* player = ObjectAccessor::FindConnectedPlayer(PlayerGuid(guid)))
        {
            // Online once its bot AI is attached too: the core adds a logging-in bot to the world before playerbots
            // gives it its AI, and the driver's resume and walk out need that AI (a start refused "holds a player or
            // an offline member" ended three runs when 115 members logged in at once; dungeons WD9e)
            member.online = player->IsInWorld() && !player->IsBeingTeleported() && GET_PLAYERBOT_AI(player);
            member.alive = player->IsAlive();
            member.map = player->GetMapId();
            member.instance = player->GetInstanceId();
        }
        facts.members.push_back(member);
    }

    // The instance and a member's bind to it (the party's)
    if (InstanceSave* save = sInstanceSaveMgr->GetInstanceSave(record.instance); save && save->GetMapId() == record.map)
    {
        facts.killMask = save->GetCompletedEncounterMask();
        for (uint32 const guid : record.members)
        {
            InstancePlayerBind const* bind =
                sInstanceSaveMgr->PlayerGetBoundInstance(PlayerGuid(guid), record.map, save->GetDifficulty());
            if (bind && bind->save == save)
            {
                facts.instanceAlive = true;
                break;
            }
        }
    }
    facts.roster = MembersOf(asker);
    facts.driver = _hasDriver;
    facts.version = _hasDriver ? _driver.version : 0;
    return facts;
}

// One row per run, on the asker: on its map when online, else at its purpose's meeting place
void DungeonRunMgr::EmitRow(uint32 asker, uint32 map, std::string const& word, uint32 index, uint32 value) const
{
    if (Player* player = ObjectAccessor::FindConnectedPlayer(PlayerGuid(asker)))
    {
        EventLog::DungeonRun(player, map, word.c_str(), index, value);
        return;
    }

    WorldLogFormat::Place place;
    place.map = map;
    if (GroupPurposeRules::Purpose const* purpose = GroupPurposeMgr::Instance().ByAsker(asker))
    {
        place.map = purpose->map;
        place.x = purpose->x;
        place.y = purpose->y;
    }
    EventLog::EmitAt(asker, place, EventLog::EventType::DungeonRun, word.c_str(), map,
                     EventLog::DungeonRunAmount(index, value));
}

void DungeonRunMgr::DeleteRow(uint32 asker)
{
    // Synchronous, as the save is: an asynchronous delete could land after a later save's insert
    PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_DUNGEON_RUN);
    stmt->SetData(0, asker);
    PlayerbotsDatabase.DirectExecute(stmt);
}

// The purpose's members: its group's, or the lone asker
std::vector<uint32> DungeonRunMgr::MembersOf(uint32 asker)
{
    std::vector<uint32> members;
    GroupPurposeRules::Purpose const* purpose = GroupPurposeMgr::Instance().ByAsker(asker);
    if (Group* group = purpose && purpose->group ? sGroupMgr->GetGroupByGUID(purpose->group) : nullptr)
        for (Group::MemberSlot const& slot : group->GetMemberSlots())
            members.push_back(slot.guid.GetCounter());
    if (members.empty())
        members.push_back(asker);

    return members;
}

void DungeonRunMgr::NoteRunStarted(uint32 asker, uint32 groupId)
{
    PLAYERBOT_CHECK_WORLD_THREAD("DungeonRunMgr::NoteRunStarted");
    Group* group = groupId ? sGroupMgr->GetGroupByGUID(groupId) : nullptr;
    if (!group)
        return;
    for (Group::MemberSlot const& slot : group->GetMemberSlots())
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid);
        Map* map = member && member->IsInWorld() ? member->FindMap() : nullptr;
        if (!map || !map->IsDungeon())
            continue;
        if (_book.Start(asker))
            GroupPurposeMgr::Instance().NoteRunPlace(asker, {member->GetMapId(), member->GetInstanceId()});
        else
            LOG_INFO("playerbots", "Dungeon run: the run of {} is not tracked ({})", asker,
                     _book.MayStartRuns() ? "tracked already" : "a stop is being prepared");
        NotePerson(asker, CompanyRules::FirstPerson(RosterOf(groupId)) != 0);
        return;
    }
    LOG_INFO("playerbots", "Dungeon run: the run of {} is not tracked (no member inside)", asker);
}

void DungeonRunMgr::NotePerson(uint32 asker, bool withPerson)
{
    PLAYERBOT_CHECK_WORLD_THREAD("DungeonRunMgr::NotePerson");
    if (!_book.SetPerson(asker, withPerson) || !_hasDriver)
        return;

    if (auto const hook = withPerson ? _driver.unhold : _driver.hold)
        hook(asker);
}

void DungeonRunMgr::NoteRunEnded(uint32 asker)
{
    PLAYERBOT_CHECK_WORLD_THREAD("DungeonRunMgr::NoteRunEnded");
    _book.End(asker);
}

void DungeonRunMgr::StopRun(uint32 asker, GroupPurposeRules::EndReason end)
{
    PLAYERBOT_CHECK_WORLD_THREAD("DungeonRunMgr::StopRun");
    _book.End(asker);
    // The words are literals, so their data ends with a 0
    if (_hasDriver && _driver.stop)
        _driver.stop(asker, GroupPurposeRules::EndWord(end).data());
}

void DungeonRunMgr::WalkOut(uint32 asker)
{
    PLAYERBOT_CHECK_WORLD_THREAD("DungeonRunMgr::WalkOut");
    if (_hasDriver && _driver.release)
        _driver.release(asker);
}

void DungeonRunMgr::NoteStartRefused(uint32 asker, std::string_view word, uint32 waited) const
{
    PLAYERBOT_CHECK_WORLD_THREAD("DungeonRunMgr::NoteStartRefused");
    EmitRow(asker, DungeonMap(asker), "start_refused " + std::string(word), 0, waited);
}

bool DungeonRunMgr::AwaitsRestore(uint32 asker) const
{
    if (!_started)
        return true;
    Book::Run const* run = _book.Find(asker);
    return run && run->state == State::Restoring;
}

void DungeonRunMgr::NotePurposeEnded(uint32 asker)
{
    PLAYERBOT_CHECK_WORLD_THREAD("DungeonRunMgr::NotePurposeEnded");
    if (_book.Gone(asker))
        DeleteRow(asker);
    _held.erase(asker);
    _settledRows.erase(asker);
    _savedText.erase(asker);
}

std::string DungeonRunMgr::Detail(uint32 asker, Book::Run const& run) const
{
    switch (run.state)
    {
        case State::Preparing:
        {
            auto const held = _held.find(asker);
            return held != _held.end() ? std::string(UnsettledWord(held->second.reason)) : std::string();
        }
        case State::Leaving:
            return std::string(GroupPurposeRules::EndWord(_book.EndOf(asker)));
        case State::Saved:
        case State::Restoring:
        {
            auto const saved = _savedText.find(asker);
            return saved != _savedText.end() ? saved->second : std::string();
        }
        default:
            return _book.PersonIn(asker) ? "with a person" : std::string();
    }
}

bool DungeonRunMgr::HandlePrepareCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("DungeonRunMgr::HandlePrepareCommand");
    DungeonRunMgr& mgr = Instance();
    std::string_view const text = args ? std::string_view(args) : std::string_view();
    std::vector<std::string_view> const words = GroupPurposeRules::Words(text);
    if (words.size() == 1 && words[0] == "cancel")
    {
        ReleaseResult const release = mgr._book.Cancel();
        mgr.Release(release);
        mgr._held.clear();
        mgr._settledRows.clear();
        mgr.Refresh();
        handler->PSendSysMessage("DUNGEON prepare: cancelled, {} runs running again, {} rows deleted",
                                 release.released.size(), release.deleteRows.size());
        return true;
    }

    uint32 seconds = 0;
    if (words.size() != 1 || !GroupPurposeRules::ParseUint(words[0], seconds) || !seconds ||
        seconds > MAX_PREPARE_SECONDS)
    {
        handler->SendSysMessage(PREPARE_USAGE);
        return true;
    }

    uint32 const now = Now();
    PrepareResult const result = mgr._book.Prepare(now, seconds);
    if (result.first)
    {
        mgr._prepareSince = now;
        mgr._held.clear();
        mgr._settledRows.clear();
        for (uint32 const asker : result.held)
        {
            if (mgr._hasDriver && mgr._driver.hold)
                mgr._driver.hold(asker);
            mgr.EmitRow(asker, mgr._book.PlaceOf(asker).map, "prepare", 0, seconds);
        }
        LOG_INFO("playerbots", "Dungeon run: preparing a stop, {} runs held, deadline in {} s", result.held.size(),
                 seconds);
    }
    mgr.Refresh();

    uint32 preparing = 0;
    for (auto const& [asker, run] : mgr._book.Runs())
        if (run.state == State::Preparing || run.state == State::Settled)
            ++preparing;
    handler->PSendSysMessage("preparing {} runs, deadline {} s", preparing, mgr._book.SecondsLeft(now));
    return true;
}

bool DungeonRunMgr::HandleRunsCommand(ChatHandler* handler, char const* /*args*/)
{
    PLAYERBOT_CHECK_WORLD_THREAD("DungeonRunMgr::HandleRunsCommand");
    DungeonRunMgr const& mgr = Instance();
    handler->PSendSysMessage("preparation: {}", mgr._book.PhaseText(Now()));
    for (auto const& [asker, run] : mgr._book.Runs())
    {
        std::string const detail = mgr.Detail(asker, run);
        PartyRecord::RunPlace const place = mgr._book.PlaceOf(asker);
        handler->PSendSysMessage("{} map {} instance {} {}{}", asker, place.map, place.instance, StateWord(run.state),
                                 detail.empty() ? "" : " " + detail);
    }
    return true;
}
