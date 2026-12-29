/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ASSEMBLYMGR_H
#define _PLAYERBOT_ASSEMBLYMGR_H

#include <atomic>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "AssemblyDesk.h"
#include "Define.h"

class ChatHandler;
class Player;

// Assembly (groups and guilds WS12b, plan section 3.5): a bot's request for members runs through its steps (friends,
// guild, earshot, zone) on the world thread. The request is the asker's purpose in Assembling (GroupPurposeMgr owns
// the record; its needs and current step are saved there); the desk (AssemblyDesk.h) keeps the live requests and a
// due heap, so a pass looks only at the requests whose step time or deadline has come, never at the bots. A step reads
// its candidates once from the views (Planner::Who, Friends::View, the purpose view), files an offer for each in the
// per-bot inbox and waits its time; an offer without an answer counts as declined. The candidates' answers come
// from their planners (PushAnswer) and are counted at the next pass, which looks at the asker at once; at the step's
// end its takers join the asker's group in the same pass that withdraws the step's offers (WS12c). Once every slot
// has its member the purpose is Gathering (WS12d): each member's and the asker's goal Join is the way to the meeting
// place (NewRpgDoJoinAction); the request is looked at every GATHER_LOOK_SECONDS for who stands within MEET_YARDS,
// and all there moves the purpose to Ready (a meet ends done). A member that cannot come (PushCannotCome) or leaves
// is lost: out of the group, its slot sought again from the first step while the deadline allows.
// Every end of the purpose, whoever ends it, reaches OnPurposeEnded: the one place that drops the request and lets
// the memory (AssemblyRules::FailedMemory) remember a failed one. Map threads read the inbox through its published
// copy. The memory is in memory only; after a restart an Assembling request starts its current step again.
class AssemblyMgr
{
public:
    // An offer in a bot's inbox: the request it belongs to (an answer names the serial) and when its step ends
    struct OfferNote
    {
        uint32 asker = 0;
        uint32 serial = 0;
        AssemblyRules::Kind kind = AssemblyRules::Kind::Meet;
        uint32 target = 0;
        uint32 map = 0;
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        uint32 ends = 0;  // game time of its step's end
        // WS3b: the step that offers it (a candidate's relation to the asker: friend, guildmate, within earshot) and an
        // elite request's figures (Request::worth, workMinutes), which the kind's worth provider reads
        AssemblyRules::Step step = AssemblyRules::Step::None;
        float worth = 0.0f;
        float workMinutes = 0.0f;
        uint32 crew = 0;  // the request's test crew (Request::crew): who reads it (TestConstraints::ReadsOffer)
        // The step's open slots (role, level band; member 0): the candidate's own check reads them (WS12c)
        std::vector<AssemblyRules::Slot> open;
    };
    // What map threads read: one immutable copy per pass that changed an offer or the memory of a dungeon or elite
    // request
    struct Inbox
    {
        std::unordered_map<uint32, std::vector<OfferNote>> byBot;
        // Planner PX2d: asker -> its city step's capitals worth the walk (Request::cities), a bit per spot of its
        // side's TravelMgr::CapitalSpots; read only while its purpose assembles at that step
        std::unordered_map<uint32, uint8> cities;
        uint64 sequence = 0;
        // Dungeons WD5e-ii: the memory's blocks of dungeon requests, (asker << 32 | catalogue id) -> until (game
        // time); an expired one may stay until the next copy, so a reader compares with its now
        std::unordered_map<uint64, uint32> dungeonBlocks;

        // Groups and guilds WS20b (WS.80, one memory): the memory's blocks of elite requests by asker, (quest, until);
        // the asker's planner reads its own (Goals::EliteAskedOf), comparing with its now
        std::unordered_map<uint32, std::vector<std::pair<uint32, uint32>>> eliteBlocks;

        bool DungeonBlocked(uint32 asker, uint32 target, uint32 now) const
        {
            auto const it = dungeonBlocks.find((static_cast<uint64>(asker) << 32) | target);
            return it != dungeonBlocks.end() && it->second > now;
        }

        std::span<std::pair<uint32, uint32> const> EliteBlocksOf(uint32 asker) const
        {
            auto const it = eliteBlocks.find(asker);
            if (it == eliteBlocks.end())
                return {};
            return it->second;
        }
    };
    // A bot's own request queued from its map thread (dungeons WD5e-ii, DungeonAsk::Request) with what its
    // decision:dungeon row says: the reason word and the figures the bot weighed (0 where none, the console's)
    struct QueuedWant
    {
        uint32 asker = 0;
        AssemblyRules::WantOrder order;
        std::string reason;
        float worth = 0.0f;
        float quests = 0.0f;
        float minutes = 0.0f;
    };

    static AssemblyMgr& Instance()
    {
        static AssemblyMgr instance;
        return instance;
    }

    // Startup, after GroupPurposeMgr::Load: every live purpose with needs is a request again; an Assembling one starts
    // its current step again once its asker is in the who snapshot
    void Load();
    // World thread, every world tick: the requests whose look has come (O(1) when none); the memory pruned now and then
    void Update(uint32 diff);

    // World thread: a lone random bot asks; empty on success, else why it was refused (and, when given, the
    // `Assembly refused` row's code)
    std::string Want(Player* asker, AssemblyRules::WantOrder const& order, int64* refusal = nullptr);
    // Any thread (the asker's map thread: a bot's own dungeon request, dungeons WD5e-ii; its planner's EliteQuest
    // goal, WS3b): a want queued for the world thread's next pass, which asks (Ask) if the bot is still online. No map
    // thread calls Want
    void PushWant(QueuedWant want);
    void PushWant(uint32 guid, AssemblyRules::WantOrder const& order) { PushWant(QueuedWant{guid, order}); }
    // World thread (the queued wants, the console): Want; for a dungeon request the bot's decision:dungeon row says
    // want or refused. Empty on success, else why
    std::string Ask(Player* asker, QueuedWant const& want);
    // World thread (groups-3 GC10, GroupPurposeMgr::NameDungeon): the asker's dungeon purpose, just reopened from a
    // person's company, seeks the request's open slots (the needs the purpose holds). The memory of failed requests is
    // not asked: the person's word is no ask of the bot's own. False when the request cannot begin
    bool AskSeats(Player* asker, AssemblyRules::Request request);
    // World thread (groups-3 GC10, GroupPurposeMgr::KeepDungeon): the asker's request ends as if every slot were
    // filled: handed over, not failed, nothing remembered
    void HandOverOpen(uint32 asker);
    // World thread, GroupPurposeMgr::EndPurpose: every end of a purpose (assembly's own failure comes back here too)
    // neverIn: the dungeon a handed-over party never got into (AssemblyRules::NeverGotIn), 0 none; remembered when the
    // desk holds no request for it
    void OnPurposeEnded(uint32 asker, AssemblyRules::EndReason reason, uint8 step, uint32 neverIn = 0);
    // Any thread (a candidate's map thread, groups and guilds WS12c): its answer to the asker's offer (a take or a
    // decline, naming the step's serial), queued for the world thread's next pass
    void PushAnswer(uint32 asker, AssemblyRules::Answer const& answer);
    // Any thread (a member's map thread, WS12d): its trip to the meeting place was refused or given up. The world
    // thread's next pass takes it out of the group (`GroupLeave cannot_come`) and seeks its slot again
    void PushCannotCome(uint32 asker, uint32 guid);
    // World thread (GroupPurposeMgr's drain): a bot left the group of the asker's purpose some other way; a member is
    // lost the same way (no row, no removal), the asker's leave ends the request cancelled while the group lives
    void PushLeft(uint32 asker, uint32 guid);
    // World thread (the bridge row take_seat, the test player's `take`; groups-2 GR19b): a person's yes to the seat the
    // asker's request offered it. Seated: the person joins the asker's group at once (a party filled by it gathers at
    // the next pass); else full, over or no_offer (no request, never offered, or the join failed). One
    // `decision:assemble take_seat <word>` row on the asker
    AssemblyRules::SeatTake TakeSeat(Player* asker, Player* person);
    // World thread (`playerbots route crew`, test-tools-4 TV.8): the asker's live request and its standing offers take
    // its new test crew. A crew is not saved, so a request loaded after a restart has none until its asker's crew is
    // posted again (group-restart.js); the offers are published at the next pass
    void SetCrew(uint32 asker, uint32 crew);

    // Any thread: the published inbox (never null) and its number (a reader keeps what it read with the number)
    std::shared_ptr<Inbox const> CurrentInbox() const;
    uint32 Generation() const { return _generation.load(std::memory_order_acquire); }

    // playerbots assembly want <bot> <kind> <slots> <steps> <map> <x> <y> <z> [<seconds> [<target>]] | list
    static bool HandleWantCommand(ChatHandler* handler, char const* args);
    static bool HandleListCommand(ChatHandler* handler, char const* args);

private:
    AssemblyMgr() = default;

    static AssemblyRules::Tuning TuningNow();
    void Process(uint32 asker, uint32 now, AssemblyRules::Tuning const& tuning);
    // The step's candidates, offers and rows; false when the asker is not in the who snapshot yet (a hold)
    bool MakeOffers(AssemblyRules::Request& request, uint32 now, AssemblyRules::Tuning const& tuning);
    // A request the rules ended: its purpose ends with the same reason, which comes back as OnPurposeEnded
    void Close(uint32 asker, AssemblyRules::EndReason reason, AssemblyRules::Step step);
    // A request at Ready whose kind goes on (dungeons WD5c, WS3b): out of the desk without an end, its purpose handed
    // over
    void HandOver(uint32 asker);
    void SaveStep(AssemblyRules::Request const& request) const;
    // The step's offers out of the inbox
    void Withdraw(uint32 asker);
    // The queued answers into their requests: a counted one has its asker looked at in this pass
    void TakeAnswers(uint32 now);
    // The queued wants (PushWant): each asker found online asks (Ask), each Want's refusal its row
    void TakeWants();
    // The step's new members join the asker's group (made with the first of them); a failed join loses the bot
    void Join(uint32 asker, std::vector<uint32> const& taken, uint32 now, AssemblyRules::Tuning const& tuning);
    // The queued members that cannot come or left (PushCannotCome, PushLeft)
    void TakeGone(uint32 now, AssemblyRules::Tuning const& tuning);
    // A member out of the asker's group (its `GroupLeave` row with the cause); a group of two is detached from the
    // purpose first, so the core's disband does not end it
    void TakeOut(uint32 asker, uint32 guid, char const* cause);
    // The request's last seat is taken: its row, and the purpose gathers
    void Filled(AssemblyRules::Request const& request);
    // A raid's gathering time is over (PvE development WPE31): the late members leave the group, and the purpose
    // assembles again when their seats are asked for once more
    void Regroup(AssemblyRules::Request const& request, std::vector<uint32> const& leave);
    // A loaded raid's seats from the catalogue and its members from the group; false when its row is gone
    bool RestoreLoadedRaid(AssemblyRules::Request& request, Player* asker);
    // A member lost: out of the request (Lose), out of the group when it cannot come, then a new round at once; false
    // when the bot is no member (a leave that follows its cannot_come)
    bool LoseMember(uint32 asker, uint32 guid, bool cannotCome, uint32 now, AssemblyRules::Tuning const& tuning);
    // The look's Present: the asker and members within the meeting radius now (alive, on the place's map)
    std::vector<uint32> AtMeetingPlace(AssemblyRules::Request const& request);
    // The look's Ready: every one stood there; the purpose moves to Ready (a meet ends done there)
    void Ready(uint32 asker);
    void PublishInbox();
    void Emit(AssemblyRules::Request const& request, char const* source, uint32 id, int64 amount) const;
    // Every live assembly purpose has its request and every request its purpose (the console's list)
    bool Holds() const;

    // World thread only
    AssemblyRules::Desk _desk;
    AssemblyRules::FailedMemory _memory;
    std::unordered_map<uint32, std::vector<OfferNote>> _inbox;   // bot -> its offers
    std::unordered_map<uint32, std::vector<uint32>> _offeredBy;  // asker -> the bots of its step
    std::unordered_map<uint32, uint8> _cities;                   // Inbox::cities
    std::unordered_set<uint32> _resume;  // loaded requests: their step starts again once the asker is seen
    std::vector<uint32> _unreadable;     // loaded purposes whose request could not be read: ended at the first pass
    std::vector<std::pair<uint32, AssemblyRules::Answer>> _taking;
    bool _inboxChanged = false;
    uint64 _inboxSequence = 0;
    uint32 _pruneElapsed = 0;
    uint64 _passes = 0;
    uint64 _steps = 0;
    uint64 _offers = 0;
    uint64 _answersCounted = 0;
    uint64 _answersIgnored = 0;  // an old step's, an ended request's, a second or a late one
    uint64 _joins = 0;
    uint64 _joinsFailed = 0;
    uint64 _cannotCome = 0;  // members out with cannot_come (WS12d)
    uint64 _left = 0;        // members lost by a leave of their own
    uint64 _readies = 0;
    std::string _gatherYards;  // the last look's party with its yards from the meeting place: the Ready log line's
    uint32 _lastPassMicroseconds = 0;
    uint32 _lastPassDue = 0;

    std::atomic<uint32> _generation{0};
    // The candidates' answers (asker, answer) since the world thread last took them (PushAnswer); guarded by
    // _answersLock, _answered says there are some without the lock
    std::mutex _answersLock;
    std::vector<std::pair<uint32, AssemblyRules::Answer>> _answers;
    std::atomic<bool> _answered{false};
    // The members that cannot come or left (asker, member, cannot come), under _answersLock too
    struct Gone
    {
        uint32 asker = 0;
        uint32 guid = 0;
        bool cannotCome = false;
    };
    std::vector<Gone> _gone;
    std::vector<Gone> _takingGone;
    std::atomic<bool> _goneQueued{false};
    // The bots' own requests and the planners' wants (PushWant), under _answersLock too
    std::vector<QueuedWant> _wants;
    std::vector<QueuedWant> _takingWants;
    std::atomic<bool> _wantsQueued{false};
    uint64 _wantsTaken = 0;    // the queued wants taken
    uint64 _wantsOffline = 0;  // a queued want whose asker logged out before the pass
};

#endif
