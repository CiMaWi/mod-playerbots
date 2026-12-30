/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_DUNGEONRUNRULES_H
#define _PLAYERBOT_DUNGEONRUNRULES_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "GroupPurposeRules.h"
#include "PartyRecord.h"

// A dungeon run across a server stop (dungeons WD9b, plan section 3.8.3). Game-free: the runs' states at a stop, the
// settled predicate, what the save writes, and the restore's verdict at the next start. The world thread's coordinator
// (WD9c) feeds facts in and executes the actions out; the driver's sequence and boundary facts and its progress text
// are opaque here. The selftest dungeon-run-selftest.cpp compiles it.
namespace DungeonRunRules
{
constexpr size_t MAX_MEMBERS = 40;         // a raid (PvE development WPE43)
constexpr size_t MAX_REASON_CHARS = 32;    // playerbots_dungeon_run.reason
constexpr size_t MAX_MEMBERS_CHARS = 440;  // playerbots_dungeon_run.members: 40 guids of up to 10 digits

enum class State : uint8_t
{
    Running,
    Preparing,
    Settled,
    Leaving,  // the run ended; its purpose holds its end until the members are out
    Saved,
    Restoring
};
constexpr std::array<std::string_view, 6> STATE_WORDS = {"running", "preparing", "settled",
                                                         "leaving", "saved",     "restoring"};

// Append only: the number is stored (playerbots_dungeon_run.kind)
enum class SaveKind : uint8_t
{
    Settled = 0,
    Unsettled = 1,
    Leaving = 2
};
constexpr std::array<std::string_view, 3> SAVE_KIND_WORDS = {"settled", "unsettled", "leaving"};

// The settled predicate's inputs in their order; the first false one is an unsettled run's reason
enum class Unsettled : uint8_t
{
    None,
    Offline,
    Dead,
    Outside,
    Transfer,
    Fight,
    Roll,
    Sequence  // the driver's sequence in progress, or its boundary check failed
};
constexpr std::array<std::string_view, 8> UNSETTLED_WORDS = {"",         "offline", "dead", "outside",
                                                             "transfer", "fight",   "roll", "sequence"};

// The restore's end reasons (`end abandoned <reason>`)
enum class EndReason : uint8_t
{
    None,
    Unsettled,
    NoRecord,
    MemberMissing,
    MemberOutside,
    MemberDead,
    InstanceGone,  // the instance or the bind to it is gone, or a member stands in another instance
    ProgressChanged,
    RosterChanged,
    Version,  // no driver, or a progress format the driver does not write
    Refused   // the driver refused the resume (its progress unreadable or its start refused; its log line says why)
};
constexpr std::array<std::string_view, 11> END_WORDS = {"",
                                                        "unsettled",
                                                        "no_record",
                                                        "member_missing",
                                                        "member_outside",
                                                        "member_dead",
                                                        "instance_gone",
                                                        "progress_changed",
                                                        "roster_changed",
                                                        "version",
                                                        "refused"};

enum class Phase : uint8_t
{
    None,
    Preparing,
    Saved
};

inline std::string_view StateWord(State state)
{
    return GroupPurposeRules::WordOf(STATE_WORDS, static_cast<uint8_t>(state));
}
inline std::string_view SaveKindWord(SaveKind kind)
{
    return GroupPurposeRules::WordOf(SAVE_KIND_WORDS, static_cast<uint8_t>(kind));
}
inline std::string_view UnsettledWord(Unsettled reason)
{
    return GroupPurposeRules::WordOf(UNSETTLED_WORDS, static_cast<uint8_t>(reason));
}
inline std::string_view EndWord(EndReason reason)
{
    return GroupPurposeRules::WordOf(END_WORDS, static_cast<uint8_t>(reason));
}
inline std::optional<SaveKind> ParseSaveKind(uint32_t stored)
{
    return stored < SAVE_KIND_WORDS.size() ? std::optional<SaveKind>(static_cast<SaveKind>(stored)) : std::nullopt;
}
inline std::optional<Unsettled> ParseUnsettled(std::string_view word)
{
    return GroupPurposeRules::ParseWord<Unsettled>(UNSETTLED_WORDS, word);
}
inline std::optional<EndReason> ParseEndReason(std::string_view word)
{
    return GroupPurposeRules::ParseWord<EndReason>(END_WORDS, word);
}

// The members' guids, space separated (playerbots_dungeon_run.members); empty for no members or more than MAX_MEMBERS
inline std::string FormatMembers(std::vector<uint32_t> const& members)
{
    if (members.empty() || members.size() > MAX_MEMBERS)
        return {};
    std::string text;
    for (uint32_t const guid : members)
    {
        if (!text.empty())
            text += ' ';
        text += std::to_string(guid);
    }

    return text;
}

// Refuses an empty list, a 0, a word that is not digits, a duplicate, more than MAX_MEMBERS or a too long text
inline std::optional<std::vector<uint32_t>> ParseMembers(std::string_view text)
{
    if (text.size() > MAX_MEMBERS_CHARS)
        return std::nullopt;
    std::vector<uint32_t> members;
    for (std::string_view const word : GroupPurposeRules::Words(text))
    {
        uint32_t guid = 0;
        if (word.find_first_not_of("0123456789") != std::string_view::npos ||
            !GroupPurposeRules::ParseUint(word, guid) || !guid ||
            std::find(members.begin(), members.end(), guid) != members.end() || members.size() >= MAX_MEMBERS)
            return std::nullopt;
        members.push_back(guid);
    }
    if (members.empty())
        return std::nullopt;

    return members;
}

// One row of playerbots_dungeon_run. Not stored: wing, difficulty, roles, any time
struct Record
{
    uint32_t asker = 0;  // the purpose's key: one run per purpose
    SaveKind kind = SaveKind::Settled;
    std::string reason;  // unsettled: UnsettledWord; leaving: the purpose's held end (GroupPurposeRules::EndWord)
    uint32_t map = 0;
    uint32_t instance = 0;
    uint32_t killMask = 0;  // the instance's completed-encounter mask at the save
    std::vector<uint32_t> members;
    uint8_t version = 0;   // the driver's progress format
    std::string progress;  // the driver's export, not read here
};

// The purpose end a leaving row carries; nullopt for another kind or a word that is not a live end
inline std::optional<GroupPurposeRules::EndReason> StoredEnd(Record const& record)
{
    if (record.kind != SaveKind::Leaving)
        return std::nullopt;
    std::optional<GroupPurposeRules::EndReason> const end =
        GroupPurposeRules::ParseWord<GroupPurposeRules::EndReason>(GroupPurposeRules::END_WORDS, record.reason);
    if (!end || *end == GroupPurposeRules::EndReason::None)
        return std::nullopt;

    return end;
}

// A loaded row the restore may judge: an asker, 1 to MAX_MEMBERS distinct members, a reason of its kind
inline bool Admissible(Record const& record)
{
    if (!record.asker || record.members.empty() || record.members.size() > MAX_MEMBERS ||
        record.reason.size() > MAX_REASON_CHARS || !ParseMembers(FormatMembers(record.members)))
        return false;
    switch (record.kind)
    {
        case SaveKind::Settled:
            return record.reason.empty();
        case SaveKind::Unsettled:
        {
            std::optional<Unsettled> const reason = ParseUnsettled(record.reason);
            return reason && *reason != Unsettled::None;
        }
        case SaveKind::Leaving:
            return StoredEnd(record).has_value();
    }

    return false;
}

struct MemberFacts
{
    uint32_t guid = 0;
    bool online = false;
    bool alive = false;
    uint32_t map = 0;
    uint32_t instance = 0;
    bool transfer = false;  // in a map transfer
    bool combat = false;
};

// One run's facts in a pass. WD9c may add tracking fields (what held an unsettled run); the rules read only these
struct RunFacts
{
    std::vector<MemberFacts> members;  // the group's members
    bool rollOpen = false;             // the group has a loot roll open
    bool sequence = false;             // the driver reports a sequence in progress
    bool boundaryHolds = true;         // the dungeon's boundary check holds
};

// The settled predicate: None when settled, else its first false input, check by check over all members. A run
// without members counts as offline
inline Unsettled FirstUnsettled(RunFacts const& facts, uint32_t map, uint32_t instance)
{
    auto const any = [&facts](auto const& test)
    { return std::any_of(facts.members.begin(), facts.members.end(), test); };

    if (facts.members.empty() || any([](MemberFacts const& m) { return !m.online; }))
        return Unsettled::Offline;
    if (any([](MemberFacts const& m) { return !m.alive; }))
        return Unsettled::Dead;
    if (any([map, instance](MemberFacts const& m) { return m.map != map || m.instance != instance; }))
        return Unsettled::Outside;
    if (any([](MemberFacts const& m) { return m.transfer; }))
        return Unsettled::Transfer;
    if (any([](MemberFacts const& m) { return m.combat; }))
        return Unsettled::Fight;
    if (facts.rollOpen)
        return Unsettled::Roll;
    if (facts.sequence || !facts.boundaryHolds)
        return Unsettled::Sequence;

    return Unsettled::None;
}

// What the restore may do: the closed act set (it grants and completes nothing)
enum class Act : uint8_t
{
    Resume,  // the driver starts with the record's progress
    WalkOut  // the purpose ends (failed with the reason, or the leaving row's stored end); members inside walk out
};

enum class Verdict : uint8_t
{
    Wait,
    Resume,
    End,         // end abandoned <reason>, the purpose ends failed
    EndAsStored  // a leaving row: the walk out and the purpose's stored end, no second end row
};

struct RestoreMember
{
    uint32_t guid = 0;
    bool online = false;
    bool alive = false;
    uint32_t map = 0;
    uint32_t instance = 0;
};

struct RestoreFacts
{
    std::vector<RestoreMember> members;  // the record's members found online or offline; a missing one is offline
    bool instanceAlive = false;          // the record's instance and the party's bind to it exist
    std::vector<uint32_t> roster;        // the group's members now
    uint32_t killMask = 0;               // the instance's completed-encounter mask now
    bool driver = false;                 // a driver hook is registered
    uint8_t version = 0;                 // the driver's progress format
};

struct Judgement
{
    Verdict verdict = Verdict::Wait;
    EndReason reason = EndReason::None;
};

inline RestoreMember const* FindMember(RestoreFacts const& facts, uint32_t guid)
{
    for (RestoreMember const& member : facts.members)
        if (member.guid == guid)
            return &member;

    return nullptr;
}

// The first failing check of a settled row, in the restore's order; None: it resumes
inline EndReason FirstFailing(Record const& record, RestoreFacts const& facts)
{
    std::vector<RestoreMember const*> found;
    for (uint32_t const guid : record.members)
    {
        RestoreMember const* member = FindMember(facts, guid);
        if (!member || !member->online)
            return EndReason::MemberMissing;
        found.push_back(member);
    }
    auto const any = [&found](auto const& test) { return std::any_of(found.begin(), found.end(), test); };

    if (any([](RestoreMember const* m) { return !m->alive; }))
        return EndReason::MemberDead;
    if (!facts.instanceAlive)
        return EndReason::InstanceGone;
    if (any([&record](RestoreMember const* m) { return m->map != record.map; }))
        return EndReason::MemberOutside;
    if (any([&record](RestoreMember const* m) { return m->instance != record.instance; }))
        return EndReason::InstanceGone;

    std::unordered_set<uint32_t> const stored(record.members.begin(), record.members.end());
    std::unordered_set<uint32_t> const now(facts.roster.begin(), facts.roster.end());
    if (stored != now)
        return EndReason::RosterChanged;
    if (facts.killMask != record.killMask)
        return EndReason::ProgressChanged;
    if (!facts.driver || facts.version != record.version)
        return EndReason::Version;

    return EndReason::None;
}

// Every one of `members` is online
inline bool AllOnline(std::vector<uint32_t> const& members, RestoreFacts const& facts)
{
    return std::all_of(members.begin(), members.end(),
                       [&facts](uint32_t guid)
                       {
                           RestoreMember const* member = FindMember(facts, guid);
                           return member && member->online;
                       });
}

// The restore's verdict on an admissible row after `waited` of the restore wait's `wait` seconds. A settled row
// resumes once every check holds and otherwise ends at the wait with its first failing reason; an unsettled or
// leaving row ends as soon as every member is online (for the walk out), at the latest at the wait
inline Judgement Judge(Record const& record, RestoreFacts const& facts, uint32_t waited, uint32_t wait)
{
    bool const waitOver = waited >= wait;
    if (record.kind != SaveKind::Settled)
    {
        if (!AllOnline(record.members, facts) && !waitOver)
            return {};
        if (record.kind == SaveKind::Unsettled)
            return {Verdict::End, EndReason::Unsettled};
        return {Verdict::EndAsStored, EndReason::None};
    }

    EndReason const failing = FirstFailing(record, facts);
    if (failing == EndReason::None)
        return {Verdict::Resume, EndReason::None};
    if (!waitOver)
        return {};

    return {Verdict::End, failing};
}

// A run-step purpose without a row ends no_record as soon as its group's members are online (the walk out reaches
// only members in the world), at the latest at the wait
inline Judgement JudgeNoRecord(std::vector<uint32_t> const& members, RestoreFacts const& facts, uint32_t waited,
                               uint32_t wait)
{
    if (!AllOnline(members, facts) && waited < wait)
        return {};

    return {Verdict::End, EndReason::NoRecord};
}

// A live purpose at the start
struct PurposeFacts
{
    uint32_t asker = 0;
    uint8_t step = 0;               // GroupPurposeRules::RUN_STEP marks a run-step purpose
    std::vector<uint32_t> members;  // its group's members: a run-step purpose without a row waits for them
    bool withPerson = false;        // a person is in its group: nothing is restored (Book::SetPerson)
};

// One restore act for the coordinator to execute; the row of `asker` is deleted with it
struct RestoreAct
{
    uint32_t asker = 0;
    Act act = Act::WalkOut;
    EndReason reason = EndReason::None;  // WalkOut: the failed end's reason, None for a leaving row's stored end
    GroupPurposeRules::EndReason storedEnd = GroupPurposeRules::EndReason::None;  // WalkOut of a leaving row
    Record record;                                                                // Resume: map, instance, progress
};

struct StartupResult
{
    std::vector<uint32_t> dropRows;  // rows without a live purpose, or not admissible: deleted, no verdict
    std::vector<uint32_t> login;     // askers whose members are logged in (records and no_record purposes)
    std::vector<uint32_t> waiting;   // askers whose bots are logged in and wait for their person
};

struct PrepareResult
{
    bool first = false;  // false: a preparation or save was already on, its deadline stays
    uint32_t deadline = 0;
    std::vector<uint32_t> held;  // runs that get the driver's drain flag
};

struct ReleaseResult
{
    std::vector<uint32_t> released;    // runs back to running: the drain flag is lifted
    std::vector<uint32_t> deleteRows;  // rows written in this stop
};

struct PassResult
{
    bool saved = false;            // this pass ended the preparation: write `write` in one transaction
    std::vector<Record> write;     // kind, reason, map, instance, members; the caller adds kill mask, version, progress
    ReleaseResult release;         // the saved phase expired without a shutdown
    std::vector<RestoreAct> acts;  // restore verdicts
};

// The coordinator's book: one owner on the world thread, no lock. Runs by asker; at most one preparation per stop. It
// keeps what a stop does to a run; the run's place, its held end and its person are the party record's
class Book
{
public:
    // `parties` outlives the book
    explicit Book(PartyRecord::Records const& parties) : _parties(parties) {}

    struct Run
    {
        State state = State::Running;
        bool ended = false;     // the run ended (End): a cancel returns it to leaving
        bool written = false;   // its row was written in this stop
        Record record;          // Restoring: the loaded row; for a purpose without one, only asker and members
        bool noRecord = false;  // Restoring: a run-step purpose without a row, it ends no_record
    };

    // A run start: refused while preparing or saved, or for an asker with a run. True: the caller puts the run's place
    // into the party's record
    bool Start(uint32_t asker)
    {
        if (!MayStartRuns() || !asker || _runs.count(asker))
            return false;
        _runs.emplace(asker, Run());
        return true;
    }

    // Groups-3 GC19: a person is in the run's party, or no longer. Neither the person's presence nor its safety can be
    // had for a stop, so such a run is not held, waited for or saved; its purpose stays, and the run begins anew at the
    // person's word (GroupPurposeRules::Book::RunStopped). Called at each change of the record's person, and again
    // without one. True: the driver's hold changes, on without a person
    bool SetPerson(uint32_t asker, bool withPerson)
    {
        auto const it = _runs.find(asker);
        if (it == _runs.end() || _phase != Phase::Preparing)
            return false;
        Run& run = it->second;
        if (withPerson && (run.state == State::Preparing || run.state == State::Settled))
            run.state = State::Running;
        else if (!withPerson && run.state == State::Running)
            run.state = State::Preparing;
        else
            return false;
        return true;
    }

    // The run ended (the driver's end row) and the party's record holds its end until the members are out. After the
    // save the written record stands; a cancel then returns the run to leaving
    bool End(uint32_t asker)
    {
        auto const it = _runs.find(asker);
        if (it == _runs.end() || it->second.state == State::Leaving || it->second.state == State::Restoring)
            return false;
        it->second.ended = true;
        if (it->second.state != State::Saved)
            it->second.state = State::Leaving;
        return true;
    }

    // The run or its purpose is gone (all out, or the purpose ended). True: delete its row
    bool Gone(uint32_t asker)
    {
        auto const it = _runs.find(asker);
        if (it == _runs.end())
            return false;
        bool const row = it->second.written || (it->second.state == State::Restoring && !it->second.noRecord);
        _runs.erase(it);
        return row;
    }

    // A second call keeps the first deadline. Leaving and restoring runs keep their state
    PrepareResult Prepare(uint32_t now, uint32_t seconds)
    {
        PrepareResult result;
        if (_phase != Phase::None)
        {
            result.deadline = _deadline;
            return result;
        }
        _phase = Phase::Preparing;
        _seconds = seconds;
        _deadline =
            seconds > std::numeric_limits<uint32_t>::max() - now ? std::numeric_limits<uint32_t>::max() : now + seconds;
        result.first = true;
        result.deadline = _deadline;
        for (auto& [asker, run] : _runs)
        {
            if (PersonIn(asker) || run.state != State::Running)
                continue;
            run.state = State::Preparing;
            result.held.push_back(asker);
        }

        return result;
    }

    // Every preparing, settled or saved run back to running (one that ended meanwhile to leaving), rows deleted,
    // holds lifted; nothing ends. A second cancel does nothing
    ReleaseResult Cancel()
    {
        ReleaseResult result;
        if (_phase == Phase::None)
            return result;
        _phase = Phase::None;
        for (auto& [asker, run] : _runs)
        {
            if (run.written)
                result.deleteRows.push_back(asker);
            run.written = false;
            if (run.state != State::Preparing && run.state != State::Settled && run.state != State::Saved)
                continue;
            if (run.ended)
                run.state = State::Leaving;
            else
            {
                run.state = State::Running;
                result.released.push_back(asker);
            }
        }

        return result;
    }

    // The first world pass after the start, once: records without a live purpose go; a run-step purpose without an
    // admissible record and the records are restoring from `now`; such a purpose ends no_record once its members are
    // online. The caller puts the restoring records' places into their parties' records
    StartupResult Startup(uint32_t now, std::vector<Record> const& records, std::vector<PurposeFacts> const& purposes)
    {
        StartupResult result;
        if (_started)
            return result;
        _started = true;
        _restoreSince = now;

        std::unordered_set<uint32_t> live;
        for (PurposeFacts const& purpose : purposes)
        {
            if (!purpose.withPerson)
                live.insert(purpose.asker);
            else if (purpose.step >= GroupPurposeRules::SET_OUT_STEP)
                result.waiting.push_back(purpose.asker);
        }
        std::unordered_set<uint32_t> restored;
        for (Record const& record : records)
        {
            if (!live.count(record.asker) || !Admissible(record) || restored.count(record.asker) ||
                _runs.count(record.asker))
            {
                result.dropRows.push_back(record.asker);
                continue;
            }
            restored.insert(record.asker);
            Run& run = _runs[record.asker];
            run.state = State::Restoring;
            run.record = record;
            result.login.push_back(record.asker);
        }
        for (PurposeFacts const& purpose : purposes)
        {
            if (purpose.withPerson || purpose.step != GroupPurposeRules::RUN_STEP || restored.count(purpose.asker) ||
                _runs.count(purpose.asker))
                continue;
            Run& run = _runs[purpose.asker];
            run.state = State::Restoring;
            run.noRecord = true;
            run.record.asker = purpose.asker;
            run.record.members = purpose.members;
            result.login.push_back(purpose.asker);
        }

        return result;
    }

    // One pass, once a second between map updates. runFacts(asker) gives a preparing, settled or (at the save) leaving
    // run's facts; restoreFacts(asker, record) a restoring run's. `wait` is the restore wait in seconds
    template <typename RunFactsOf, typename RestoreFactsOf>
    PassResult Pass(uint32_t now, RunFactsOf&& runFacts, RestoreFactsOf&& restoreFacts, uint32_t wait)
    {
        PassResult result;
        if (_phase == Phase::Preparing)
            PassPreparing(now, runFacts, result);
        else if (_phase == Phase::Saved && now > _savedAt && now - _savedAt > _seconds)
            result.release = Cancel();
        PassRestoring(now, restoreFacts, wait, result);
        return result;
    }

    bool MayStartRuns() const { return _phase == Phase::None; }
    Phase CurrentPhase() const { return _phase; }
    uint32_t Deadline() const { return _deadline; }
    uint32_t SecondsLeft(uint32_t now) const { return _deadline > now ? _deadline - now : 0; }

    // The console's `runs`: none, preparing <left> s, saved
    std::string PhaseText(uint32_t now) const
    {
        if (_phase == Phase::Preparing)
            return "preparing " + std::to_string(SecondsLeft(now)) + " s";
        return _phase == Phase::Saved ? "saved" : "none";
    }

    Run const* Find(uint32_t asker) const
    {
        auto const it = _runs.find(asker);
        return it == _runs.end() ? nullptr : &it->second;
    }

    std::unordered_map<uint32_t, Run> const& Runs() const { return _runs; }

    // From the party's record: where its run is, the end it holds, whether a person is in it
    PartyRecord::RunPlace PlaceOf(uint32_t asker) const
    {
        PartyRecord::Record const* party = PartyRecord::Find(_parties, asker);
        return party && party->run ? *party->run : PartyRecord::RunPlace();
    }
    GroupPurposeRules::EndReason EndOf(uint32_t asker) const
    {
        PartyRecord::Record const* party = PartyRecord::Find(_parties, asker);
        return party && party->heldEnd ? party->heldEnd->reason : GroupPurposeRules::EndReason::None;
    }
    bool PersonIn(uint32_t asker) const
    {
        PartyRecord::Record const* party = PartyRecord::Find(_parties, asker);
        return party && party->persons;
    }

private:
    template <typename RunFactsOf>
    void PassPreparing(uint32_t now, RunFactsOf& runFacts, PassResult& result)
    {
        std::unordered_map<uint32_t, RunFacts> facts;
        bool allSettled = true;
        for (auto& [asker, run] : _runs)
        {
            if (PersonIn(asker))
                continue;
            if (run.state == State::Leaving)
                allSettled = false;
            if (run.state != State::Preparing && run.state != State::Settled)
                continue;
            RunFacts const& got = facts.emplace(asker, runFacts(asker)).first->second;
            PartyRecord::RunPlace const place = PlaceOf(asker);
            run.state =
                FirstUnsettled(got, place.map, place.instance) == Unsettled::None ? State::Settled : State::Preparing;
            allSettled = allSettled && run.state == State::Settled;
        }
        if (!allSettled && now < _deadline)
            return;

        result.saved = true;
        _phase = Phase::Saved;
        _savedAt = now;
        for (auto& [asker, run] : _runs)
        {
            if (PersonIn(asker) ||
                (run.state != State::Preparing && run.state != State::Settled && run.state != State::Leaving))
                continue;
            auto known = facts.find(asker);
            if (known == facts.end())
                known = facts.emplace(asker, runFacts(asker)).first;
            Record record;
            record.asker = asker;
            PartyRecord::RunPlace const place = PlaceOf(asker);
            record.map = place.map;
            record.instance = place.instance;
            for (MemberFacts const& member : known->second.members)
                record.members.push_back(member.guid);
            if (run.state == State::Settled)
                record.kind = SaveKind::Settled;
            else if (run.state == State::Preparing)
            {
                record.kind = SaveKind::Unsettled;
                record.reason = std::string(UnsettledWord(FirstUnsettled(known->second, place.map, place.instance)));
            }
            else
            {
                record.kind = SaveKind::Leaving;
                record.reason = std::string(GroupPurposeRules::EndWord(EndOf(asker)));
            }
            run.state = State::Saved;
            run.written = true;
            result.write.push_back(std::move(record));
        }
    }

    // A verdict deletes the row and the run; a resume waits while preparing or saved
    template <typename RestoreFactsOf>
    void PassRestoring(uint32_t now, RestoreFactsOf& restoreFacts, uint32_t wait, PassResult& result)
    {
        uint32_t const waited = now > _restoreSince ? now - _restoreSince : 0;
        for (auto it = _runs.begin(); it != _runs.end();)
        {
            Run& run = it->second;
            if (run.state != State::Restoring)
            {
                ++it;
                continue;
            }
            RestoreFacts const facts = restoreFacts(it->first, run.record);
            Judgement const judgement = run.noRecord ? JudgeNoRecord(run.record.members, facts, waited, wait)
                                                     : Judge(run.record, facts, waited, wait);
            if (judgement.verdict == Verdict::Wait || (judgement.verdict == Verdict::Resume && !MayStartRuns()))
            {
                ++it;
                continue;
            }
            RestoreAct act;
            act.asker = it->first;
            act.reason = judgement.reason;
            if (judgement.verdict == Verdict::Resume)
            {
                act.act = Act::Resume;
                act.record = run.record;
                run.state = State::Running;
                run.record = Record();
                result.acts.push_back(std::move(act));
                ++it;
                continue;
            }
            if (judgement.verdict == Verdict::EndAsStored)
                act.storedEnd = StoredEnd(run.record).value_or(GroupPurposeRules::EndReason::Failed);
            result.acts.push_back(std::move(act));
            it = _runs.erase(it);
        }
    }

    PartyRecord::Records const& _parties;
    std::unordered_map<uint32_t, Run> _runs;
    Phase _phase = Phase::None;
    uint32_t _deadline = 0;
    uint32_t _seconds = 0;
    uint32_t _savedAt = 0;
    uint32_t _restoreSince = 0;
    bool _started = false;
};
}  // namespace DungeonRunRules

#endif
