/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GROUPPURPOSEMGR_H
#define _PLAYERBOT_GROUPPURPOSEMGR_H

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "CompanyRules.h"
#include "Define.h"
#include "DungeonCompanyRules.h"
#include "GroupPurposeRules.h"

namespace DungeonCatalog
{
struct Entry;
}

class ChatHandler;
class Group;
class Player;
class WorldPacket;

// The purposes of bot-led groups (groups and guilds WS10, plan section 3.2): why a group exists and when it ends. The
// world thread owns the book (GroupPurposeRules::Book): it loads the table playerbots_group_purpose at startup, sets,
// moves and ends purposes, ends those whose deadline has come, and writes every change asynchronously (a live row per
// asker, deleted at the end). Map threads and the planner's workers read the published view. At a purpose's end its
// bot members leave the group (`GroupLeave purpose_end`). The group hooks run on any thread and only queue; the world
// thread drains the queue in Update, and before each entry of its own.
class GroupPurposeMgr
{
public:
    // What the map threads and the planner's workers read: one immutable copy per change
    struct ViewEntry
    {
        uint32 asker = 0;
        uint32 group = 0;
        GroupPurposeRules::Kind kind = GroupPurposeRules::Kind::Meet;
        GroupPurposeRules::State state = GroupPurposeRules::State::Assembling;
        uint32 deadline = 0;
        // The meeting place (WS12d: a Gathering purpose's bots walk there)
        uint32 map = 0;
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        uint8 step = 0;           // assembly's current step (WS12e: city sends the asker to a capital)
        uint32 target = 0;        // the kind's target (a dungeon's catalogue id, dungeons WD6a), 0 for none
        bool withPerson = false;  // a dungeon's party that holds a person (groups-3 GC8), as of the last publish
        // Groups-3 GC9, of such a party: a person stands on the dungeon's map; its run ended; the members that stay
        // outside (DungeonCompanyRules::Judge), 0 for none
        bool personInside = false;
        bool ending = false;
        bool byFinder = false;  // the dungeon finder took the group there (groups-3 GC12)
        std::array<uint32, CompanyRules::MAX_BOTS> stays{};
        // Groups-3 GC13: who goes first and whether the run may start, is held or ends; of a party of bots only
        // whether all are in
        DungeonCompanyRules::Facts run;
        // A set-out raid's leader stood inside (WPE34, GroupPurposeRules::WayInOf): the others go in behind it
        bool leaderIn = false;
    };
    struct View
    {
        std::unordered_map<uint32, ViewEntry> byGroup;  // grouped purposes
        std::unordered_map<uint32, ViewEntry> byAsker;  // every live purpose
    };

    static GroupPurposeMgr& Instance()
    {
        static GroupPurposeMgr instance;
        return instance;
    }

    // Startup (OnBeforeWorldInitialized, before the world thread is known to the thread checks and before any bot
    // logs in): one synchronous query for all rows
    void Load();
    // World thread, every world tick: drains the hook events; once a second ends the purposes whose deadline has come
    // (and, at the first pass, those whose group did not survive the restart) and sets out the dungeon parties that
    // wait at their meeting place (dungeons WD5f)
    void Update(uint32 diff);

    // World thread, the manager's one entry for a new purpose (the console now; assembly and the bridge later): the
    // asker's party (or the asker alone, group 0) gets the purpose. Empty on success, else why it was refused
    std::string Set(Player* asker, GroupPurposeRules::SetOrder const& order);
    // World thread: a legal move of the asker's purpose; at Ready a Meet is done
    bool Move(uint32 asker, GroupPurposeRules::State to);
    // World thread: ends the asker's purpose and releases its bot members; false when it has none
    bool End(uint32 asker, GroupPurposeRules::EndReason reason, uint8 step = 0);
    // World thread, a deleted bot (BotStores::Delete): its own purpose ends cancelled; its row goes with the delete
    void ForgetBot(uint32 guid);

    // World thread: the live purpose of a group id (0: none) or of an asker
    GroupPurposeRules::Purpose const* ByGroup(uint32 group) const { return _book.ByGroup(group); }
    GroupPurposeRules::Purpose const* ByAsker(uint32 asker) const { return _book.ByAsker(asker); }
    // World thread: ByGroup after the member changes the hooks queued, so a join of this tick has its company (GR21c:
    // a stepped order's follow or group_aim after its own join_group)
    GroupPurposeRules::Purpose const* ByGroupNow(uint32 group);
    // World thread (and AssemblyMgr::Load at startup): every live purpose, in asker order
    std::vector<GroupPurposeRules::Purpose const*> All() const { return _book.All(); }
    // World thread (WS12b): assembly's needs and current step of a live purpose, saved asynchronously; not in the
    // published view (no publish). False when the asker has none
    bool SetNeeds(uint32 asker, std::string const& needs, uint8 step);
    // World thread (dungeons WD5c, WS3b): assembly hands over a Ready purpose of a kind that goes on (Book::HandOver):
    // it takes the kind it goes on as, its needs and step are cleared, its deadline is now + seconds (0: none, for a
    // kind without one); saved and published. False when the book refuses it
    bool HandOver(uint32 asker, uint32 seconds);
    // World thread (groups-2 GR20, group_aim): the company of `group` serves `aim` (Book::SetAim): saved, published,
    // `Purpose aim`. False when the group holds no company
    bool SetAim(uint32 group, CompanyRules::Aim const& aim);
    // World thread (groups-3 GC10, group_aim with a dungeon): what the bots of `group` answer to the catalogue's
    // `dungeon`, asked through `bot` (DungeonCompanyRules::CompanyReply). Reads only, says nothing
    static CompanyRules::AimReply DungeonReply(Group const* group, uint32 dungeon, uint32 bot);
    // World thread (groups-3 GC10): the person's company becomes the party of the dungeon it named: a willing bot asks,
    // assembly seeks the open seats, the willing meet at the entrance and wait for the person. A person that stands
    // inside already is followed (WalkIn); a named dungeon that nobody entered yet gives way to the new one. False when
    // it cannot
    bool NameDungeon(uint32 group, uint32 dungeon);
    // World thread (groups-3 GC10): the company's person may name a dungeon again (DungeonCompanyRules::NamesAgain)
    bool NamesAgain(GroupPurposeRules::Purpose const& purpose) const;
    // World thread (groups-3 GC10, assembly): the search for a named dungeon's seats ends before every seat is taken:
    // the party keeps the dungeon with those it has, `answer seats` where some stay open. False for any other purpose,
    // whose request ends
    bool KeepDungeon(uint32 asker);
    // World thread (groups-3 GC13): what the dungeon party of `group` answers to its person's word (Hear); a group
    // that is none answers NoDungeon to a lead, NoWish to the rest. HearAnswer reads only; HearPerson keeps the word
    // with the purpose, answers the party's open question with it and publishes the facts
    DungeonCompanyRules::Refused HearAnswer(uint32 group, DungeonCompanyRules::Heard heard);
    DungeonCompanyRules::Refused HearPerson(uint32 group, DungeonCompanyRules::Heard heard);
    // World thread (groups-3 GC13): the group is a dungeon party with a person, whose words go to HearPerson
    bool HearsRunWords(uint32 group);
    // World thread (WS3b): a questing group asks for an elite quest's helpers: its Ready purpose reopens as the
    // order's request (Book::Reopen); saved, published, `Purpose assembling`. False when the book refuses it
    bool Reopen(uint32 asker, GroupPurposeRules::SetOrder const& order);
    // World thread (WS12c): the group assembly made at a lone asker's first take, with the needs that hold its first
    // members; saved in one write, published, `Purpose grouped`. False when the asker has no purpose, the purpose a
    // group, or the group a purpose
    bool AttachGroup(uint32 asker, uint32 group, std::string const& needs, uint8 step);
    // World thread (WS12d): assembly takes a group of two apart (its member cannot come, so the core disbands the
    // group): the purpose goes on alone, group 0, saved and published. False when it has no group
    bool DetachGroup(uint32 asker);
    // World thread (dungeons WD6b, mod-dungeon-clear): the driver started the run of a party whose purpose is all in
    // (step GroupPurposeRules::ALL_IN_STEP, which the once-a-second pass sets); RUN_STEP, saved and published, once.
    // False when the asker's party is not all in
    bool NoteRunStarted(uint32 asker);
    // World thread (mod-dungeon-clear, dungeons-4 WJ25): the driver resumed the asker's run after a server stop,
    // `elapsedSeconds` into it: the deadline is what the run had left (ResumedDeadline), saved and published
    void NoteRunResumed(uint32 asker, uint32 elapsedSeconds);
    // World thread (groups-3 GC14, mod-dungeon-clear): the driver of the dungeon party of `group` cannot go on by
    // itself (a refused start, a door it cannot open): the party's speaker says so to its person. The caller calls it
    // once per occasion; nothing without a person
    void SayNeedsYou(uint32 group);
    // World thread (dungeons WD9c): a restored run that cannot go on ends its purpose `reason` (failed, or a leaving
    // row's stored end) as a run end does: held until no bot member stands in a dungeon, at the latest
    // Playerbots.Assembly.DungeonLeaveSeconds. False without a purpose or with an end already held
    bool HoldRunEnd(uint32 asker, GroupPurposeRules::EndReason reason);
    // World thread (the dungeon driver, dungeons-4 WJ23b): the start of the asker's all-in party was refused with
    // `word`. A lasting word ends the party (StartEnds): the `start_refused` row, the members inside walk out and the
    // purpose is held until all are out, then ends failed. True: the word is news
    bool NoteStartRefused(uint32 asker, GroupPurposeRules::StartWord word);
    // World thread: the purpose is held for its end; no run of it starts any more
    bool EndHeld(uint32 asker) const { return _heldEnds.count(asker) != 0; }
    // World thread (dungeons WD9c): the first pass's check of the stored purposes' groups ran (a purpose whose group
    // did not survive the restart has ended); the dungeon runs' restore starts after it
    bool GroupsChecked() const { return !_checkGroups; }

    // Any thread: the published view (never null after Load)
    std::shared_ptr<View const> CurrentView() const;
    // Any thread (groups-3 GC13): the driver's one read of the group's dungeon party: who goes first, whether its run
    // may start, is held or ends; nothing for a group without a dungeon purpose
    DungeonCompanyRules::Facts RunFactsOf(uint32 group) const;
    // Any thread: the group has a live purpose
    bool HasLivePurpose(uint32 group) const;
    // Any thread (WS1a): the group serves a live purpose: its own, or its leader's as an asker whose group the world
    // thread has not joined to the purpose yet. Its bot members keep their own engines and planner, get no master from
    // a bot and follow no bot leader; the login check keeps the group
    bool ServesPurpose(Group const* group) const;
    // Any thread (WS1a): the live purpose the bot serves (its group's, else its own as a lone asker), or none
    std::optional<ViewEntry> PurposeOf(Player const* bot) const;
    // The same rule on a view the caller holds (WS11b: the crowding pass takes the view once for every bot). The bot's
    // group is read: the bot's own thread, or the world thread while no map update runs
    static std::optional<ViewEntry> PurposeIn(View const& view, Player const* bot);
    // Any thread (dungeons WD6a): the purpose's dungeon map, from its target's catalogue entry; 0 when it names none
    static uint32 DungeonMapOf(ViewEntry const& purpose);
    // The bot's own thread (dungeons WD6a; groups-3 GC9: DungeonCompanyRules::GoesInWithPerson): the bot is a member of
    // a set-out dungeon party and not on the dungeon's map yet; with a person in the party, it goes and a person stands
    // inside
    static bool GoesIn(ViewEntry const& purpose, Player const* bot);
    // The bot's own thread (DungeonCompanyRules::MeetsWithPerson, PlannedState): it walks to the purpose's meeting
    // place and waits there; the state its plan reads
    static bool Meets(ViewEntry const& purpose, Player const* bot);
    static GroupPurposeRules::State PlannedState(ViewEntry const& purpose, Player const* bot);
    // The bot's own thread: how it goes in, none while GoesIn is false (DungeonCompanyRules::WayInOf)
    static GroupPurposeRules::WayIn WayInOf(ViewEntry const& purpose, Player const* bot, bool finder);
    // Any thread, O(1) (WS13b, WS.33): whether the bot's group keeps it from its errands (NQ.15): every group but one
    // whose purpose lets its members play free (a Questing group: its member runs its errand and the group waits for
    // it); false for a lone bot. The bot's group is read: the bot's own thread
    bool HoldsErrands(Player const* bot) const;
    // Any thread, O(1): counts the published views; a reader that keeps what it read with this number reads again
    // only when it changed
    uint32 Generation() const { return _generation.load(std::memory_order_acquire); }
    // Groups-2 GR12a: what a player is as a group member (CompanyRules::WhoOf); the player's own thread or the world
    // thread
    static CompanyRules::Who WhoIs(Player* player);
    // The group's members in its order, a logged-out one known by its account; the world thread, or a member's own
    static CompanyRules::Roster RosterOf(Group const* group);
    // The seats the quest-group cap counts (CompanyRules::BotSeats): every member but the persons
    static uint32 BotSeats(Group const* group);

    // Any thread (the group hooks): queue only
    void QueueJoin(uint32 group, uint32 member, bool leader);
    void QueueKick(uint32 group, uint32 member);
    void QueueLeave(uint32 group, uint32 member);
    void QueueDisband(uint32 group);
    // Any thread (dungeons WD5c, mod-dungeon-clear's run end): queue only. The group's dungeon purpose ends done or
    // failed once no bot member stands in a dungeon, or after Playerbots.Assembly.DungeonLeaveSeconds; the members are
    // released then. Another group, or one without a purpose, ignores it. Not stored: a restart leaves the purpose to
    // its deadline
    void QueueRunEnd(uint32 group, bool done);
    // Any thread (PvE development WPE40): the same for a raid whose driver gave up every boss that is left
    void QueueRunStuck(uint32 group);

    // Groups-3 GC9. The player's map thread, every map arrival: a person whose group is a company arrived in an
    // instance, or one of a finder group whose party holds a dungeon (GC12); queue only, the world thread makes the
    // company a dungeon party (WalkIn)
    void NotePersonArrived(Player* player);
    // Any thread: no way leads the member into its dungeon (its trip's answer); queue only. It stays outside
    void QueueNoWay(uint32 group, uint32 member);
    // Any thread (dungeons-4 WJ16b): the core refused the member for good at its dungeon's door; queue only
    // (GroupPurposeRules::DoorRefusalMove)
    void QueueDoorRefused(uint32 group, uint32 member);
    // The bot's own thread (groups-3 GC12): the finder asks the bot for its role in a group with a person, where the
    // world thread answers for all its bots at once (AnswerRoleCheck); queue only. False: the bot answers itself
    bool QueueRoleCheck(Player* bot);
    // Any thread (groups-3 GC13): a packet of a ready check as a person got it: the check it opened itself, or a
    // member's answer to it; queue only. Once all have said ready it is the person's word (Heard::ReadyCheck)
    void NoteReadyCheck(Player* person, WorldPacket const& packet);
    // Any thread (groups-3 GC17, DungeonCompanyRules::RaiseOffers): a raise was offered to the player (its packet went
    // out), the player died, and whether a dead member had its one raise. Every way a bot raises a member asks the last
    void NoteRaiseOffered(Player* player);
    void NoteDied(Player const* player);
    bool HadItsRaise(Player const* member) const;

    // playerbots group list | purpose <bot> <kind> <map> <x> <y> <z> [<seconds> [<target>]] | purpose end <bot> |
    // purpose left <bot> <seconds> | check <bot> ..
    static bool HandleListCommand(ChatHandler* handler, char const* args);
    static bool HandlePurposeCommand(ChatHandler* handler, char const* args);
    static bool HandlePurposeEndCommand(ChatHandler* handler, char const* args);
    static bool HandlePurposeLeftCommand(ChatHandler* handler, char const* args);
    static bool HandleCheckCommand(ChatHandler* handler, char const* args);

private:
    enum class HookKind : uint8
    {
        Join,
        JoinLeader,
        Kick,
        Leave,  // any other removal (WS12d: assembly loses the member)
        Disband,
        RunDone,  // dungeons WD5c: the driver's run end
        RunFailed,
        RunStuck,       // PvE development: the run ended for want of a way on
        PersonArrived,  // groups-3 GC9: a company's person stands in an instance
        NoWay,          // groups-3 GC9: no way leads the member into its dungeon
        DoorRefused,    // dungeons-4 WJ16b: the member's lasting refusal at the door
        RoleCheck,      // groups-3 GC12: the finder asks the group's bots for their roles
        ReadyOpened,    // groups-3 GC13: a person opened a ready check
        ReadyAnswer     // groups-3 GC13: a member's answer to it (map: 1 ready)
    };
    // A run end held until the members are out (dungeons WD5c)
    struct HeldEnd
    {
        GroupPurposeRules::EndReason reason;
        uint32 since;
    };
    struct HookEvent
    {
        HookKind kind;
        uint32 group;
        uint32 member;
        uint32 map = 0;
    };
    // Groups-3 GC9: a dungeon purpose whose group holds a person
    struct PersonParty
    {
        bool inside = false;    // a person stands on the dungeon's map, as of the last pass
        bool byFinder = false;  // the finder took the group to the dungeon, as of the last pass (GC12)
        uint32 personInAt = 0;  // since when (game seconds), the entry bound's start; 0: none inside
        // A company's members' answers to the dungeon (Judge, the trip's), by guid; empty for a party bots made, whose
        // members agreed when they took its offer
        std::unordered_map<uint32, DungeonCompanyRules::Answer> answers;
        // Groups-3 GC13: the run's words. What is kept between two looks, the published facts, where the person came
        // in (Look::userYards), its open ready check
        DungeonCompanyRules::Watch watch;
        DungeonCompanyRules::Facts facts;
        float entryX = 0.0f;
        float entryY = 0.0f;
        float entryZ = 0.0f;
        DungeonCompanyRules::ReadyCheck readyCheck;
        DungeonCompanyRules::Ending ending;  // the last look's (GC18): the pass ends the purpose at End
    };

    GroupPurposeMgr() = default;

    void Push(HookEvent const& event);
    void Drain();
    void Save(GroupPurposeRules::Purpose const& purpose) const;
    void Publish();
    void Emit(GroupPurposeRules::Purpose const& purpose, char const* source, int64 amount) const;
    bool EndPurpose(uint32 asker, GroupPurposeRules::EndReason reason, uint8 step, bool release);
    void EndHeldRuns(uint32 now);
    // PvE development WPE40: a raid ends when its evening is over or too few members are left (RaidEnds); EndRaid holds
    // the end until the members are out, as a run end, and has the driver stop and lead them out
    void EndRaids(uint32 now);
    void EndRaid(uint32 asker, GroupPurposeRules::EndReason reason);
    bool NoteRunEnd(GroupPurposeRules::Purpose const& purpose, GroupPurposeRules::EndReason reason);
    bool GoOnWithoutLate(GroupPurposeRules::Purpose const& purpose, DungeonCatalog::Entry const& entry);
    void SetOutParties(uint32 now);
    void JoinFinderParties();
    void NoteEntries(uint32 now);
    void NoteEntryRows(GroupPurposeRules::Purpose const& purpose, DungeonCatalog::Entry const& entry, uint32 now);
    static std::vector<Player*> BotMembers(GroupPurposeRules::Purpose const& purpose);
    std::vector<DungeonCompanyRules::Place> MemberPlaces(uint32 group) const;
    // World thread, between map updates (WPE34): the group's leader stands on the map
    static bool LeaderInside(uint32 group, uint32 map);
    static bool AnyBotInDungeon(uint32 group);
    // WS3b: an elite request's purpose that holds a living group quests on instead of ending (Book::Return), and a
    // questing group's dungeon at its end (dungeons WD26) once no bot member stands in a dungeon; the request ends with
    // the reason. False when it does not apply
    bool QuestOn(uint32 asker, GroupPurposeRules::EndReason reason, uint8 step);
    // Dungeons WD26: a questing group back from a dungeon keeps the questing rule's members (QuestingLeavers)
    static void TrimToQuesting(uint32 group, uint32 asker);
    // WS13c: the asker left its questing group while two members or more stay: the purpose passes to the group's
    // leader (the core's pick after the leave), saved and published, so the one who left is free
    void Reseat(uint32 group, uint32 asker);
    // Groups-2 GR12a: a member change of the group moves its company (CompanyRules::Step): set, replace the purpose it
    // held, pass to the next person, or end
    void ApplyCompany(uint32 group, CompanyRules::Event event);
    void SetCompany(uint32 group, uint32 owner, CompanyRules::Aim const& aim);
    // Groups-3 GC9: the company's person stands in an instance: its purpose becomes the dungeon's
    // (DungeonCompanyRules::Transition), or its bots say why none goes
    void WalkIn(uint32 group, uint32 person, uint32 map);
    // Groups-3 GC12: once every person has chosen, the group's bots answer the finder's role check with the seats left
    // (GroupPurposeRules::PartyRoles)
    static void AnswerRoleCheck(uint32 group);
    // Groups-3 GC9: a member or an answer changed in a group that holds a dungeon purpose. False when it holds none
    // or bots alone
    bool ApplyDungeon(uint32 group);
    // The once-a-second look at the dungeon parties with a person: whether one stands inside
    void WatchPersons(uint32 now);
    // Groups-3 GC13: what the look at the group's party reads (DungeonCompanyRules::See)
    DungeonCompanyRules::Look LookOf(GroupPurposeRules::Purpose const& purpose, Group const* group,
                                     DungeonCompanyRules::Party const& members, PersonParty const& party) const;
    // Groups-3 GC13: the group's answer to a word, and the question that is open
    DungeonCompanyRules::Hearing HearingOf(uint32 group, DungeonCompanyRules::Heard heard,
                                           CompanyRules::WishKind& open);
    // Groups-3 GC13: one look at the group's party with a person: its speaker's question and line, its word and its
    // facts. True when the facts changed: the caller publishes
    bool SeeParty(uint32 group);
    // The group's party has no person any more, or its purpose ended: its speaker's question goes with it
    void DropParty(uint32 group);
    // The answers of the group's bots that have none yet; one that stays outside says why. entry null: the place is not
    // in the catalogue. Where the finder took the group every bot goes: the finder's own locks judged it
    static void JudgeMembers(Group const* group, uint32 map, DungeonCatalog::Entry const* entry, PersonParty& party);
    static std::vector<DungeonCompanyRules::Member> PartyOf(Group const* group, DungeonCatalog::Entry const* entry,
                                                            PersonParty const& party);
    // Groups-3 GC10: the asker tells the person that seats stay open; nothing with none open or the person inside
    void SayOpenSeats(uint32 group);
    // The dungeon purpose passes from its asker to another member, with all that is kept by asker
    void PassDungeon(uint32 from, uint32 to);
    // Deletes the asker's stored row
    static void DeleteRow(uint32 asker);
    // The person takes the group's lead; false when it leads already or cannot
    static bool PassLead(uint32 group, uint32 person);
    // The group's bots leave it, or of them those in `only`
    static void Release(uint32 group, std::vector<uint32> const* only = nullptr);
    static void RebuildMembers(uint32 group);

    // Shared with the hooks
    DungeonCompanyRules::RaiseOffers _raises;

    std::mutex _queueMutex;
    std::vector<HookEvent> _queue;
    std::atomic<bool> _queued{false};
    std::atomic<uint32> _generation{0};

    // World thread only
    GroupPurposeRules::Book _book;
    std::vector<HookEvent> _draining;
    std::unordered_map<uint32, HeldEnd> _heldEnds;  // by asker; EndPurpose drops an entry
    // Dungeons WD5f: when a waiting party's provisions wait began (game seconds), by asker; set at the first pass that
    // sees it waiting (a restart starts the wait again), dropped at its set-out and by EndPurpose
    std::unordered_map<uint32, uint32> _setOutWaits;
    // Dungeons WD6a: what NoteEntries saw of each set-out party's members (by asker, then member); EndPurpose drops an
    // asker's entry, a restart starts empty
    std::unordered_map<uint32, std::unordered_map<uint32, GroupPurposeRules::EntrySeen>> _entries;
    // Dungeons WD6c: each set-out finder party's joins of the dungeon finder in this server run (by asker; the queue is
    // not stored, a restart joins again); EndPurpose drops an asker's entry
    std::unordered_map<uint32, uint32> _finderJoins;
    // Dungeons-2 WE5: when each set-out party was first seen set out (game seconds, by asker), the entry bound's
    // start (DungeonCompanyRules::EntryMoveOf moves it on); a restart starts it again; dropped at the run's start
    // and by EndPurpose
    std::unordered_map<uint32, uint32> _setOutAt;
    // PvE development WPE34: the askers of set-out raids whose leader stood inside (ViewEntry::leaderIn); dropped by
    // EndPurpose, a restart looks again
    std::unordered_set<uint32> _leaderIn;
    // Dungeons-4 WJ23b: the last refused start of an all-in party, by asker; a restart starts empty, dropped at the
    // run's start and by EndPurpose
    std::unordered_map<uint32, GroupPurposeRules::StartRefusal> _startRefusals;
    // Groups-3 GC9: the dungeon purposes with a person, by group; set at the change that makes one (a restart: at the
    // first pass), dropped when the last person leaves and at the purpose's end
    std::unordered_map<uint32, PersonParty> _personParties;
    bool _inDrain = false;
    uint32 _passElapsed = 0;
    bool _checkGroups = true;
};

void AddSC_group_purpose();

#endif
