/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_DUNGEONRUNMGR_H
#define _PLAYERBOT_DUNGEONRUNMGR_H

#include <atomic>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Define.h"
#include "DungeonRunRules.h"
#include "GroupPurposeMgr.h"

class ChatHandler;
class Player;

// A dungeon run across a server stop (dungeons WD9c, plan section 3.8.3): the world thread's coordinator of
// DungeonRunRules::Book. It tracks every run a dungeon's or raid's driver started (keyed by the purpose's asker), holds
// them at the console's `prepare`, saves one row per run in playerbots_dungeon_run in one synchronous transaction
// when the preparation ends, and at the next start reads the rows before any bot logs in (Load), logs the members in
// at its first pass and gives each run its verdict: resumed, or `end abandoned <reason>` with its purpose ended
// failed (a run-step purpose without a row: `no_record`, once its members are online). One owner, no lock; only
// MayStartRuns is read from any thread. The rules are DungeonRunRules.h.
class DungeonRunMgr
{
public:
    // The driver's facts for a run in a pass: a sequence in progress (its name), the dungeon's boundary check
    struct DriverFacts
    {
        bool sequence = false;
        bool boundaryHolds = true;
        std::string sequenceName;
    };

    // The driver's answer to a start: the refusal's word (None once started) and its line for the log
    struct StartAnswer
    {
        bool started = false;
        GroupPurposeRules::StartWord word = GroupPurposeRules::StartWord::None;
        std::string text;
    };

    // The driver's hooks, function pointers registered at startup (mod-dungeon-clear, WD9d) and called on the world
    // thread. Without a driver: no sequence, an empty export, a resume refused (`version`), no walk out
    struct DriverHooks
    {
        DriverFacts (*facts)(uint32 asker) = nullptr;
        void (*hold)(uint32 asker) = nullptr;                   // the drain flag: the run starts no new pull
        void (*unhold)(uint32 asker) = nullptr;                 // the drain flag lifted
        std::string (*exportProgress)(uint32 asker) = nullptr;  // the run's progress for its row (version below)
        // The run goes on from its record's progress; false: refused, the run ends `refused`
        bool (*resume)(uint32 asker, DungeonRunRules::Record const& record) = nullptr;
        void (*release)(uint32 asker) = nullptr;  // the members inside walk out
        // PvE development WPE40: the run, if one is going, ends abandoned with the cause; then as release
        void (*stop)(uint32 asker, char const* cause) = nullptr;
        uint8 version = 0;  // the progress format the export writes and the resume reads
        // The start of an all-in party's run, called once a second by GroupPurposeMgr::StartRuns when all three are
        // set. sweep: first, what the driver keeps for purposes that ended goes. control: a Ready dungeon or raid
        // party's run is held, rested or ended as its facts say; true: its start is due. start: by a member in world
        void (*sweep)(GroupPurposeMgr::View const* view) = nullptr;
        bool (*control)(uint32 group, GroupPurposeMgr::ViewEntry const& party) = nullptr;
        StartAnswer (*start)(Player* member, std::string const& wing) = nullptr;
    };

    static DungeonRunMgr& Instance()
    {
        static DungeonRunMgr instance;
        return instance;
    }

    // OnBeforeWorldInitialized, right after GroupPurposeMgr::Load: one query, before any bot logs in
    void Load();
    // World thread, every world tick after GroupPurposeMgr's; once a second the book's pass (members read between map
    // updates), the first one after the purposes' group check the restore's start
    void Update(uint32 diff);
    // At startup, before the first world update (WD9d)
    void RegisterDriver(DriverHooks const& hooks);
    // World thread: the registered calls, every one null without a driver
    DriverHooks const& Driver() const { return _driver; }
    // Any thread, O(1): false while a preparation or its save is on (no run starts then)
    bool MayStartRuns() const { return _mayStart.load(std::memory_order_relaxed); }

    // World thread (GroupPurposeMgr::NoteRunStarted): the driver started the run of the asker's purpose; its place,
    // from a member inside, goes into the party's record. Not tracked while preparing or saved, or without a member
    // inside
    void NoteRunStarted(uint32 asker, uint32 group);
    // World thread (GroupPurposeMgr::ApplyDungeon): whether a person is in the party (DungeonRunRules::Book::SetPerson)
    void NotePerson(uint32 asker, bool withPerson);
    // World thread (GroupPurposeMgr's run end): the run ended and the party's record holds its end until all are out
    void NoteRunEnded(uint32 asker);
    // World thread (GroupPurposeMgr::EndRaid, PvE development WPE40): the purpose's own end stops its run, whose
    // members walk out; the end is held as after NoteRunEnded
    void StopRun(uint32 asker, GroupPurposeRules::EndReason end);
    // World thread (GroupPurposeMgr, groups-3 GC18): the members inside walk out by the driver
    void WalkOut(uint32 asker);
    // World thread (GroupPurposeMgr, dungeons-4 WJ23b): the asker's `start_refused <word>` row, value = seconds waited
    void NoteStartRefused(uint32 asker, std::string_view word, uint32 waited) const;
    // World thread (GroupPurposeMgr's deadlines and EndRaids, dungeons-4 WJ25): the saved runs are not read yet, or the
    // asker's is being restored
    bool AwaitsRestore(uint32 asker) const;
    // World thread (GroupPurposeMgr::EndPurpose, every end, ForgetBot too): the run goes, and its row
    void NotePurposeEnded(uint32 asker);

    // .playerbots dungeon prepare <seconds> | prepare cancel (GM)
    static bool HandlePrepareCommand(ChatHandler* handler, char const* args);
    // .playerbots dungeon runs: the preparation, then one line per run
    static bool HandleRunsCommand(ChatHandler* handler, char const* args);

private:
    // What held a run in this preparation (the `saved unsettled` row's tracking, plan section 3.8.2 choice 1)
    struct Held
    {
        DungeonRunRules::Unsettled reason = DungeonRunRules::Unsettled::None;  // the last pass's first unsettled input
        uint32 fightSince = 0;     // the pass that first saw this fight (0: none); no per-run fight start is known
        uint32 fightEntry = 0;     // the creature a fighting member attacks or is attacked by
        uint32 sequenceSince = 0;  // the pass that first saw this sequence (0: none)
        std::string sequenceName;
    };

    // The book reads GroupPurposeMgr's party records
    DungeonRunMgr();

    void Startup(uint32 now);
    void Pass(uint32 now);
    void Save(std::vector<DungeonRunRules::Record>& write, uint32 now);
    void Execute(DungeonRunRules::RestoreAct const& act, uint32 waited);
    void Release(DungeonRunRules::ReleaseResult const& release);
    DungeonRunRules::RunFacts RunFactsOf(uint32 asker, uint32 now);
    DungeonRunRules::RestoreFacts RestoreFactsOf(uint32 asker, DungeonRunRules::Record const& record) const;
    void EmitRow(uint32 asker, uint32 map, std::string const& word, uint32 index, uint32 value) const;
    void Refresh() { _mayStart.store(_book.MayStartRuns(), std::memory_order_relaxed); }
    static void DeleteRow(uint32 asker);
    static std::vector<uint32> MembersOf(uint32 asker);
    std::string Detail(uint32 asker, DungeonRunRules::Book::Run const& run) const;

    DungeonRunRules::Book _book;
    std::vector<DungeonRunRules::Record> _loaded;  // Load's rows until the restore's start takes them
    DriverHooks _driver;
    bool _hasDriver = false;
    bool _started = false;
    uint32 _restoreSince = 0;
    uint32 _prepareSince = 0;
    uint32 _passElapsed = 0;
    std::unordered_map<uint32, Held> _held;              // by asker, this preparation
    std::unordered_set<uint32> _settledRows;             // a `settled` row written in this preparation
    std::unordered_map<uint32, std::string> _savedText;  // the saved row's kind and reason, for `runs`
    std::atomic<bool> _mayStart{true};
};

#endif
