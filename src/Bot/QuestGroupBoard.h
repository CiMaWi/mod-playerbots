/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTGROUPBOARD_H
#define _PLAYERBOT_QUESTGROUPBOARD_H

#include <atomic>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Define.h"
#include "QuestGroupEvents.h"

class ChatHandler;
class Group;
class Player;
class PlayerbotAI;
class Quest;

namespace Planner
{
struct GoalsInputs;
struct Snapshot;
namespace Goals
{
struct RoutePlan;
struct Situation;
}  // namespace Goals
namespace QuestFieldExec
{
struct EmptyNote;
struct PlaceNode;
struct SpotChoice;
}  // namespace QuestFieldExec
namespace QuestGroupRules
{
struct Member;
}  // namespace QuestGroupRules
}  // namespace Planner

// Questing groups (groups and guilds WS13a, plan section 3.9): bots that quest together as one group with the purpose
// Questing (GroupPurposeRules), with no leader that decides (WS.23). World thread: forming a group and the console.
// The board (WS13a-2, WS.26, WS.34): per group each member's newest plan inputs, written with its goals job's snapshot
// on its map thread; one job per group on a planner worker makes the shared plan (GroupRoute::Build) from copies of
// them, asked at a member's moment when the published plan is older than the newest inputs, never two at once; the
// published plan (its version, roster and each member's projection) is read under the board's lock from any thread.
// A member's goals job plans with its projection as its route (Situation::route), which takes the place of its route
// at the end of its running order as any new route does (questing-4 QU34)
class QuestGroupBoard
{
public:
    // A questing group's size: two to four members (WS.28). Groups-2 GR14: the cap counts bot seats (a company's
    // person sits beside them, GroupRoute::Seated; the asks count GroupPurposeMgr::BotSeats)
    static constexpr uint32 MIN_MEMBERS = 2;
    static constexpr uint32 MAX_MEMBERS = 4;

    static QuestGroupBoard& Instance()
    {
        static QuestGroupBoard instance;
        return instance;
    }

    // World thread: makes one group of the bots (the first holds the game's leader flag, which decides nothing), loot
    // free for all (WS.27), and sets its purpose Questing, at Ready at once; every member writes `QuestGroup formed`
    // (id the group, amount the members). Empty on success, else why it was refused; nothing is left behind then
    std::string Form(std::vector<Player*> const& bots);

    // A member's share of its group's published plan: its projection of the shared route (null: none yet, or the
    // plan is another roster's) and the plan's version (0: none)
    struct Share
    {
        std::shared_ptr<Planner::Goals::RoutePlan const> route;
        uint32 version = 0;
        uint64 inputSeq = 0;  // planner-10 PK2: the group's inputs its plan was made from (NewPlan)
        // Logic cost LI19: the share against the one in the plan the member last took (None: no share given), and
        // whether this write was the fetch of a newer plan
        enum class Change : uint8
        {
            None,
            First,
            Same,
            Changed
        };
        Change change = Change::None;
        bool fetch = false;
    };
    // A member's take of the plan its newest job made: the version it holds now and its first stop's node; version 0
    // when the plan was made from no newer share than the one it held. `events`: what the member writes of the group's
    // events since its last take (QuestGroupEvents.h). A wait: nobody present has work at its first stop while away
    // members do (WS13b); moved: the plan that ended a wait by leaving the members waited for out; the stops over: the
    // group's held stops that ended (WS17c, QuestGroupRules::Hold)
    struct Took
    {
        uint32 version = 0;
        uint32 node = 0;
        Planner::QuestGroupRules::EventRows events;
    };

    // The member's map thread, as its goals job goes out (WS.34): keeps copies of its inputs as its newest; at its own
    // moment they mark the shared plan old when what the plan reads of them changed since they last did
    // (QuestGroupKey::InputsKey: its level, map and zone, each quest's state and objectives open or done, given-up and
    // set-aside quests, node memory, sickness; not its place, an open counter or its running order's node); a job that
    // fetches a new share (ShareWaiting's) marks nothing old. The roster is the group's online
    // members (sorted guids); a change resets the entry, so a job out for the old one publishes nothing. Asks the
    // group's job when every member of the roster has written, the plan is older than the newest inputs and no job is
    // out. Answers the member's share of the published plan.
    // WS13b: `known` and `away` (bit i: roster[i]) are the writer's view of who is away, of the members it can judge
    // on its map (dead or a ghost, on an errand, in an interlude goal; a member on another map judges itself): a change
    // of the board's marks the plan old; an
    // away member's own write keeps the inputs it had (its needs hold the stop it left), and one that never wrote is
    // left out of the job. A job whose present members have no work at the first stop while away members do marks its
    // plan a wait (present members help there); once the wait has lasted WaitSeconds the next job leaves those away
    // members out (the plan moved on) and, until the group's next stop is over (WS17c: QuestGroupRules::Hold), the stop
    // left counts as shut in every member's memory, so a member coming back follows the group to its current stop.
    // WS17c: the group holds its stop (the route's first while the members' needs list it) until StopOver says it is
    // over. WS13c: `atBreak`, the member's natural break (the planner's checkpoint: a route order done; the shared
    // route ends with one too) not yet planned: its first write marks the plan old and asks the member's review, which
    // the next job makes (the one rule on its shared and its own figures, QuestGroupRules). WS20f2 (WS.84): `asker`,
    // the group's purpose asker (GroupPurposeMgr, characters.guid; 0: none known), whose map the plan's is at a tie
    // (QuestGroupRules::PlanMap). A member off the plan's map (GroupRoute::MemberShare::offMap) is away by map from
    // that plan's publish; a plan that gives no member on its map an order (GroupRoute::NoPlan) ends the group
    // (Update). Groups-2 GR14 (GR.8): `person`, a company's person (PlannerService's PersonWrite, its own map thread):
    // a member whose needs the plan merges and whose share nobody runs; its place's nearest node pins the plan within
    // PersonReachYards (GroupRoute::Pin), and a new pin node marks the plan old as new needs do. GR16d (plan 3.4(c)):
    // `joinReview`, a company member's first write asks its review as a break does (the one rule compares at a join
    // and at the breaks, WS.34; CompanyReview reads it)
    Share Write(uint32 group, uint64 member, std::vector<uint64> roster, uint8 known, uint8 away, bool atBreak,
                Planner::Snapshot const& snapshot, Planner::Goals::Situation const& situation, uint32 asker = 0,
                bool person = false, bool joinReview = false);
    // Why a member leaves its group (WS.36), or that the one rule kept it at a break; `word` null and `reviewed` false:
    // nothing to say. The figures are the member's rates (worth per minute) on the shared plan and alone and its margin
    struct Leave
    {
        char const* word = nullptr;  // rule, activity, away or apart (GroupLeave's causes); null: it stays
        bool reviewed = false;       // the one rule reviewed it at a break
        float shared = 0.0f;
        float alone = 0.0f;
        float margin = 0.0f;
        uint32 awaySeconds = 0;
    };
    // The member's map thread, each planner tick of a questing member (one atomic load while no group has a board
    // entry): leaves at once for an activity chosen since it became a member (`activity`, its goal's start), after an
    // interlude longer than AwaySeconds (the board's awaySince; WS20f2: or off its plan's map that long, AwayUse), or
    // when its review at a break found it the member
    // that falls shortest of the one rule (QuestGroupRules::Leaver); once per leave. A review it passed is said once.
    // Groups-2 GR26b (GR.19): and at once while its own trip (`ownTrip`, QuestGroupRules::OwnTripMap) ends on another
    // continent than the group's stop
    Leave Leaving(uint64 member, bool activity, uint32 goalStartedMs, std::optional<uint32> ownTrip);
    // Groups-2 GR26b: the member's stone takes it to `map`: its word (`apart`) when it leaves for that, once per leave;
    // null: it stays, or has no board entry. The member's map thread
    char const* LeavesApart(uint64 member, uint32 map);
    // Groups-2 GR16d (plan 3.4(c), WS.36 with the person a member): a company member's stay rule. The board reviews it
    // as a questing member (its share's figure AtPerson; the person is never reviewed, so never the leaver), and its
    // plan's take reads the review here instead of Leaving: `stays` false once a review found it the member that falls
    // shortest, until a later review finds otherwise. `reviewed`: this call read a new review (its figures set). The
    // member's map thread, at its plan's take (one atomic load while no group has a board entry)
    struct Review
    {
        bool reviewed = false;
        bool stays = true;
        float shared = 0.0f;
        float alone = 0.0f;
        float margin = 0.0f;
    };
    Review CompanyReview(uint64 member);
    // Groups-2 GR20 (follow in a company): the company plan of `group` pins its members within `yards` of the person
    // instead of PersonReachYards (GroupRoute::Pin), until the group's board entry goes; a new plan is asked. World
    // thread (the bridge's follow); a group with no board entry yet gets one (its first plan keeps the reach)
    bool FollowReach(uint32 group, float yards);
    // Planner-10 PK2: marks the plan of `group` old, so the next write asks a new one (an entry is made when there is
    // none). Returns the inputs' count: a share of this inputSeq or later answers the call. World thread or a member's
    // map thread
    uint64 NewPlan(uint32 group);
    // Groups-3 GC4: whether a follow reach holds for `group`. World thread
    bool HasFollowReach(uint32 group) const;
    // Groups-2 GR18 (plan 3.6): a member's price (its figures, shared and alone, the join rule's Member) for a
    // person's ask into the group (CompanyRules::PersonJoins); false, `out` untouched: no job has weighed it since the
    // roster last changed. Any thread (one atomic load while no group has a board entry)
    bool MateOf(uint64 member, Planner::QuestGroupRules::Member& out);
    // Groups-3 GC21 (GC.15): a person's ask found a member of `group` unpriced: its next plan, wanted now, weighs the
    // unpriced members that are present. A second ask while one is open changes nothing. Any thread
    void AskPrice(uint32 group);
    // Any thread, each planner tick of a questing member (one atomic load while no group has a board entry): true once
    // per version when its group published a newer plan than the one its last job read; true too while the member's
    // view of who is away (`known`, `away`, by the board's roster) differs from the board's, and once when the group's
    // held stop is over by its clocks (WS17c, QuestGroupRules::Hold::Tick: the wait for away members lasted
    // WaitSeconds, or the stop's bound passed): the plan is old and the next one leads elsewhere;
    // and after a member's death (NoteDeath) until a member wrote
    bool ShareWaiting(uint64 member, uint8 known, uint8 away);
    // Map chunks 2 MD4a, the dying player's map thread (one atomic load while no group has a board entry): it is away
    // from now on. A dead bot's planner does not tick, so it cannot write that itself, and a mate beyond the reach does
    // not see it; the plan is old, and the others ask the next one (ShareWaiting). Its own write once alive, or a
    // mate's that sees it alive, clears it
    void NoteDeath(uint64 member);
    // Map chunks 2 MD4a, any thread: the board has the member away (dead or in an interlude, as last written). What a
    // bot may know of a member beyond its reach
    bool IsAway(uint64 member);
    // WS20f2 (WS.84), the member's map thread (one atomic load while no group has a board entry): the member's plan
    // ranked no option (`goal none:0 no_options`). Once per inputs it wrote (QuestGroupKey), the group's plan is old:
    // true, the member asks its plan, whose write asks the group's job; a plan that gives no member on its map an
    // order ends the group. False: not a member, the group ends already, or these inputs asked once
    bool NoteNoOptions(uint64 member);
    // WS17c, the member's map thread (one atomic load while no group has a board entry): a present member's route order
    // at `node` ended without success (dry, time, danger, a stall); at the group's held stop that ends the stop
    // (`failed`), and the plan is old
    void NoteOrderFailed(uint64 member, uint32 node);
    // Groups-guilds WS18g (WS.65), the member's map thread: its errand trip at the group's service stop (the creature
    // `entry`) failed or did nothing; the group's plans leave that place out of the members' service places until the
    // next held stop is over, and the plan is old
    void NoteServiceFailed(uint64 member, uint32 entry);
    // Groups-guilds WS17f (WS.49): the one spot the group works its held stop around (QuestFieldExec::Spot on the
    // board entry, under its mutex; cleared with the stop and a new roster). `on`: the member is present and its
    // order's node is the group's held stop, so its look asks QuestFieldExec::SpotAnswer; `set`: this read set the
    // spot (the member arrived first) or replaced another stop's; `idle`: no member's busy mark is live (Spot::Idle)
    struct SpotView
    {
        bool on = false;
        bool set = false;
        bool idle = false;
        bool waiting = false;  // WS17f (WS.50): the member's party wait runs (NotePartyWait began it)
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;  // round 10: the spot's own height, its setter's or its mover's
        uint32 at = 0;   // WS19a: the node of the stop's place the spot stands at (Spot::at)
    };
    // The member's map thread, a look of its order at `node`, arrived or on its way (one atomic load while no group
    // has a board entry; O(1) under the mutex). `found`: the look sees a target of the stop; the first such look sets
    // the spot at the member's aim x, y (WS17f round 6: members working a spread stop take on their way and may never
    // arrive), at height z. The look holds no target, so the member's own busy mark lapses (Spot::Release) before Idle
    // is read. A member a party wait marked away counts again once it stands (atX, atY) within helpYards of the spot
    SpotView ReadSpot(uint64 member, uint32 node, float x, float y, float z, float atX, float atY, bool found);
    // The member's map thread: its look took a target with the spot idle (SpotWord::Move); the spot moves to x, y and
    // the member marks it busy. False: the spot is no longer the group's at `node`
    bool MoveSpot(uint64 member, uint32 node, float x, float y, float z);
    // Groups-guilds WS19a (WS.71), the member's map thread: its look at the group's idle spot of the held stop at
    // `node` found nothing, the spot standing at the place's node `at` as its ReadSpot saw it. Two calls, so that the
    // sight lines between them are asked outside the mutex. PublishPlace: the member's place (Planner::StopPlace)
    // stays on the board until the stop ends; the answer is the present members' places without the nodes the group
    // has noted empty, and `at` if it is not noted. MoveSpotOn: the member, at atX, atY, saw the nodes `seen` empty;
    // the spot's answer (QuestFieldExec::EmptyLookAt) moves the spot on (Next) or says Wait, and keeps the notes. No
    // node and Stay: the spot moved meanwhile or is no longer the group's. Both sort the place under the mutex
    std::vector<Planner::QuestFieldExec::PlaceNode> PublishPlace(uint64 member, uint32 node, uint32 at,
                                                                 std::vector<Planner::QuestFieldExec::PlaceNode> place);
    Planner::QuestFieldExec::SpotChoice MoveSpotOn(uint64 member, uint32 node, uint32 at,
                                                   std::span<Planner::QuestFieldExec::EmptyNote const> seen, float atX,
                                                   float atY);
    // The member's map thread: it holds a target at the spot of the held stop at `node` (renewed while it does, at
    // most every few seconds by the caller; a fight or loot keeps the mark SPOT_BUSY_MS after the last renewal)
    void NoteSpotBusy(uint64 member, uint32 node);
    // The member's map thread: its order ended, it left the stop; its busy mark lapses (an away member's lapses on the
    // write that marks it away, a dead one is away)
    void NoteSpotRelease(uint64 member);
    // Logic cost LG17, the member's own update: true once after the spot moved or freed by another member's look (its
    // own order reads the changed spot at its next look, so its scheduler looks at once). One atomic load while no
    // member has such a mark; the board holds guids only, never a bot
    bool TakeWork(uint64 member);
    // planner-5 PY15c (PY.12): the member's map thread, a kill of its group (BotEvents::Kill): Leaving says nothing for
    // QuestGroupRules::KILL_LEAVE_WAIT_MS, so the mates can loot. O(1) under the mutex
    void NoteKill(uint64 member);
    // Groups-guilds WS17f (WS.50): the member's map thread, a look at a party stop whose members at the spot do not
    // hold together (QuestGroupRules::PartyReady false; O(1) under the mutex). The first such look starts the member's
    // wait clock (`begun`); a look after it lasted WaitSeconds (QuestGroupRules::PartyWaitOver) marks the members
    // missing at the spot (`missing`, guids) away on the board (`over`): the plan is old, and the next one is made for
    // those there (GroupRoute::Member::away). A member so marked counts again when its look reaches the spot (ReadSpot)
    // or the stop ends
    struct PartyWait
    {
        bool begun = false;
        bool over = false;
    };
    PartyWait NotePartyWait(uint64 member, uint32 node, std::vector<uint64> const& missing);
    // The member's map thread: the members at the spot hold together; its wait clock stops
    void NotePartyReady(uint64 member);
    // Groups and guilds WS18h (plan 3.12 point 5): the member's map thread, a look at its group's stop `node` that
    // would begin a pull, out of combat; `mateRests`: a present mate within helpYards rests. The member's rest wait
    // (QuestGroupRules::RestStepOf), its clock kept per stop on its board row (a new stop starts clean): `hold`, the
    // member stands; `begun`, the clock started at this look; `over`, it ran out at this look. Not a member: no hold
    struct RestHold
    {
        bool hold = false;
        bool begun = false;
        bool over = false;
    };
    RestHold NoteRestWait(uint64 member, uint32 node, bool mateRests);
    // WS17c, the member's map thread: whether the member's newest job read a share of its group's plan (the plan the
    // pool answers is that job's): its route is then the group's (GoalApply::OrderAtPlan::share). The answer names the
    // stop that plan was made for: the group's id above the stop's number (Published::stopNumber), so no other group's
    // stop has it; 0: no share
    uint64 ReadShare(uint64 member) const;
    // The member's map thread, the plan of its newest job taken (the pool answers only the newest job)
    Took Taken(uint64 member, uint32 firstNode);
    // World thread: the group's questing purpose ended; its entry goes, and a job out finds none to publish to. WS13c:
    // every online member of its roster writes `QuestGroup ended` (id the group, amount the purpose's end code)
    void Forget(uint32 group, uint32 code);

    // Forming (groups and guilds WS13c, plan 3.9 point 6, WS.28, WS.34): free bots form questing groups by themselves.
    // Two triggers ask the evaluation job. The sight trigger (WS18d, WS.58, WS.63, in place of WS16d-2's camp trigger):
    // a lone questing bot looks at the friendly players it sees within AskYards and asks one lone questing bot or
    // questing group with a free seat, within the level gap and free to quest, the best fit then the nearest, whatever
    // either targets; its moments are the bot's planner moments (cause sight) and its executor's passing over a target
    // another tapped (cause tap) or awareness left (cause left). The friend trigger: a friend online in the bot's zone
    // within the level gap, seen at the bot's moments, asked before the sight look (one ask a moment). Every ask taken
    // writes `decision:qgroup ask` with its cause. The job (a planner worker) builds the shared plan with the newcomer
    // and each side's own route and answers by the one rule (QuestGroupRules::Join); a yes joins on the world thread
    // with no invitation, master or summon: a pair makes a group, a group takes a lone bot, two groups never merge. A
    // pair's ask in flight blocks the pair until its answer, a refusal for AskSeconds, and a new `left` judgement of a
    // bot clears its refusals (QuestGroupRules::PairMemory); a bot in an interlude (InInterlude) neither asks nor is
    // asked, and that refusal writes nothing; a test's bot, and every bot while FreeForming is off, only under the
    // constraint qgroups (WS.31, WS.45). Planner-3 PV7 (PV.2), its own owner beside the sight trigger: the spawn
    // trigger, two free bots waiting at one empty node for the respawn of a creature kind both seek
    // (NewRpgInternal::SpawnTrigger)
    enum class Trigger : uint8
    {
        Tap,
        Friend,
        Left,
        Sight,
        Spawn
    };
    // The bot's map thread, O(1): whether the bot may ask or be asked at all (a bot that plays free: persistent or
    // random, no master; a test's bot, and every bot while FreeForming is off, only under qgroups); the triggers' first
    // test
    static bool MayForm(PlayerbotAI* botAI);
    // A map thread, the bot itself or one within its reach (ReachRule::InReach; beyond it IsAway), or the world thread
    // while no map update runs, O(1): the bot is in an interlude, on an
    // errand trip or with an interlude goal (QuestGroupRules::Classify: an errand, a bag, the sick wait, the hearth);
    // the dead and the ghost running back are not free (FreeToQuest). A questing group's member so is away (WS13b)
    static bool InInterlude(Player* bot);
    // The bot's map thread, the sight trigger: a lone questing bot asks the best fit of the friendly players it sees
    // within AskYards (then the nearest; the next when one may not be asked), and at a tap `tapper` too (it may be out
    // of sight). `inputs`: the bot's goals inputs when its goals job is going out (else built at the ask). The look is
    // the AI's own "nearest friendly players", after the cheap gates. True: asked. WS19f (WS.74): `gate`, when given,
    // names why a look that saw another player asked nobody (empty: no player seen past the bot's own gates): the
    // gate the player that came farthest failed: `reach`, `level`, `free`, `full`, `lone` (a lone player not in a
    // quest order), `pair` (the pair may not be asked yet), then Ask's own (`free`, `groups`, `board`, `roster`,
    // `inputs`, `interlude`)
    bool AskBotsSeen(Player* bot, Trigger cause, Planner::GoalsInputs const* inputs, Player* tapper = nullptr,
                     std::string_view* gate = nullptr);
    // The bot's map thread, the spawn trigger (planner-3 PV7): `partner` waits at the bot's empty node for the respawn
    // of a kind both seek; the pair is asked (cause spawn)
    void AskSpawnMate(Player* bot, Player* partner);
    // The bot's map thread, a new `left` judgement of the bot (WS.63): the refusals of the bot, and of its questing
    // group, are forgotten, so those pairs may be asked again at once
    void ClearAsked(Player* bot);
    // The bot's map thread, as its goals job goes out: the friend trigger, the first friend online in its zone within
    // the level gap (Friends::View, Planner::Who) that may be asked; when it asked nobody, the sight trigger. One ask
    // a moment
    void AtMoment(Player* bot, Planner::GoalsInputs const& inputs);
    // World thread, each world tick: the evaluation jobs' answers. A yes that still holds joins and sets the planner's
    // moment `group` for every member; every answer writes `decision:qgroup` on the newcomer. WS13d: the quests the
    // members' plans share (GroupRoute::MemberShare::shares) are given once holder and recipient stand together
    void Update();

    // playerbots qgroup form <bot> <bot> [<bot> <bot>] | list | check <bot> [members=N] [version=V] [held=yes|no]
    // [shared=yes|no] | fail <bot>
    static bool HandleFormCommand(ChatHandler* handler, char const* args);
    static bool HandleListCommand(ChatHandler* handler, char const* args);
    static bool HandleCheckCommand(ChatHandler* handler, char const* args);
    // Planner-7 PX2c: the group's held stop ends `failed`, as by the bot's own failed order there; a test's cheat
    static bool HandleFailCommand(ChatHandler* handler, char const* args);
    // WS18i (WS.67): playerbots group show [bot] [members=N]; read only
    static bool HandleShowCommand(ChatHandler* handler, char const* args);

private:
    struct State;
    struct Published;
    struct FormAnswer;

    // The map thread of both bots (one map): the evaluation job for the newcomer and the side it would join, when both
    // are free, not two groups, and the pair may be asked; the full group and the level gap are answered at once.
    // `askerInputs`: the asker's goals inputs when its goals job is going out (else built here). `again`: the world
    // thread's ask again of a yes that dropped, with the newcomer's inputs of that ask (only about a group). True:
    // asked; else `gate`, when given, names the refusal (AskBotsSeen's words)
    bool Ask(Player* asker, Player* candidate, Trigger trigger, Planner::GoalsInputs const* askerInputs,
             FormAnswer const* again = nullptr, std::string_view* gate = nullptr);
    void Apply(FormAnswer const& answer);
    // Groups-2 GR26b (GR.19): the lone `newcomer`, or the lone `other` it would form a group with (`group` null), is on
    // a trip of its own to another continent than the group's stop, so they do not join. O(1): the board's mutex is
    // taken only for a group and a newcomer on such a trip. The map thread of both bots, or the world thread
    bool JoinsApart(Player* newcomer, Player* other, Group* group) const;

    QuestGroupBoard();
    ~QuestGroupBoard();

    // The group's job's answer, on the worker (null: the build failed): published when the entry it was asked for
    // (token) still stands with that roster; the entry's job flag is cleared when it is this job's
    void Publish(uint32 group, uint64 job, uint64 token, bool moving, std::shared_ptr<Published> published);

    // World thread (WS13d, plan 3.9 point 5, WS.29): the quests a member's plan takes from another member who holds
    // them wait until both stand within SHARE_YARDS on one map; the holder then shares the quest as a player does
    // (the core's push to its party) and every bot it reached accepts by its own check. Each member is offered a quest
    // once per group; a share whose holder no longer holds it, or whose recipient left or took the quest, goes
    void GiveShares(uint32 now);
    // World thread (groups-2 GR3b, GR.5): every PLAN_CHECK_MS, each questing group at ready with a member online whose
    // entry holds no published plan for PlanSeconds ends `no_plan` (QuestGroupRules::PlanBound)
    void CheckPlans(uint32 now);

    std::unique_ptr<State> _state;
    std::atomic<uint32> _members{0};    // members with a board entry: ShareWaiting's fast path
    std::atomic<uint32> _sharesDue{0};  // shares waiting for holder and recipient (WS13d): Update's fast path
    std::atomic<uint32> _endsDue{0};    // WS20f2: groups whose plan was no plan, to end (Update's fast path)
};

// Who joins a mate's fight (groups and guilds WS18e, WS.64): one owner per state of the bot
namespace QuestGroupAssist
{
// The quest executor's look owns it (NewRpgDoQuestAction::TakeAssist, which awareness judges): a questing group's
// member (its members play free) on a quest order, out of combat, in its non-combat engine, outside an instance. There
// the stock pickers of a target (the dps assist and tank assist triggers, grind's attackers) leave it to the look; in
// every other state (in combat, another status, another group, an instance or battleground) they keep it. O(1) reads,
// the bot's map thread
bool LookOwns(PlayerbotAI* botAI);
}  // namespace QuestGroupAssist

#endif
