/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTGROUPBOARD_H
#define _PLAYERBOT_QUESTGROUPBOARD_H

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "Define.h"

class ChatHandler;
class Player;

namespace Planner
{
struct Snapshot;
namespace Goals
{
struct RoutePlan;
struct Situation;
}  // namespace Goals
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
    // A questing group's size: two to four members (WS.28)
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
    };
    // A member's take of the plan its newest job made: the version it holds now and its first stop's node; version 0
    // when the plan was made from no newer share than the one it held. `wait`: the plan is the first of a wait (WS13b:
    // nobody present has work at its first stop, `waitNode`, while away members do), the members waited for; `moved`:
    // the plan that ended a wait by leaving the members waited for out
    struct Took
    {
        uint32 version = 0;
        uint32 node = 0;
        uint32 wait = 0;
        uint32 waitNode = 0;
        bool moved = false;
    };

    // The member's map thread, as its goals job goes out (WS.34): keeps copies of its inputs as its newest; at its own
    // moment they mark the shared plan old when what the plan reads of them changed since they last did (its level,
    // place by a 100 yd cell, quest log and counts, given-up and set-aside quests, node memory, field order,
    // sickness); a job that fetches a new share (ShareWaiting's) marks nothing old. The roster is the group's online
    // members (sorted guids); a change resets the entry, so a job out for the old one publishes nothing. Asks the
    // group's job when every member of the roster has written, the plan is older than the newest inputs and no job is
    // out. Answers the member's share of the published plan.
    // WS13b: `known` and `away` (bit i: roster[i]) are the writer's view of who is away, of the members it can judge
    // on its map (dead or a ghost, on an errand, in an interlude goal; a member on another map judges itself): a change
    // of the board's marks the plan old; an
    // away member's own write keeps the inputs it had (its needs hold the stop it left), and one that never wrote is
    // left out of the job. A job whose present members have no work at the first stop while away members do marks its
    // plan a wait (present members help there); once the wait has lasted WaitSeconds the next job leaves those away
    // members out (the plan moved on) and, until the group's first stop changes again, the stop left counts as shut in
    // every member's memory, so a member coming back follows the group to its current stop
    Share Write(uint32 group, uint64 member, std::vector<uint64> roster, uint8 known, uint8 away,
                Planner::Snapshot const& snapshot, Planner::Goals::Situation const& situation);
    // Any thread, each planner tick of a questing member (one atomic load while no group has a board entry): true once
    // per version when its group published a newer plan than the one its last job read; true too while the member's
    // view of who is away (`known`, `away`, by the board's roster) differs from the board's, and once when the group's
    // wait has lasted WaitSeconds (the bound: every wait ends)
    bool ShareWaiting(uint64 member, uint8 known, uint8 away);
    // The member's map thread, the plan of its newest job taken (the pool answers only the newest job)
    Took Taken(uint64 member, uint32 firstNode);
    // World thread: the group's questing purpose ended; its entry goes, and a job out finds none to publish to
    void Forget(uint32 group);

    // playerbots qgroup form <bot> <bot> [<bot> <bot>] | list | check <bot> [members=N] [version=V] [held=yes|no]
    // [shared=yes|no]
    static bool HandleFormCommand(ChatHandler* handler, char const* args);
    static bool HandleListCommand(ChatHandler* handler, char const* args);
    static bool HandleCheckCommand(ChatHandler* handler, char const* args);

private:
    struct State;
    struct Published;

    QuestGroupBoard();
    ~QuestGroupBoard();

    // The group's job's answer, on the worker (null: the build failed): published when the entry it was asked for
    // (token) still stands with that roster; the entry's job flag is cleared when it is this job's
    void Publish(uint32 group, uint64 job, uint64 token, bool moving, std::shared_ptr<Published> published);

    std::unique_ptr<State> _state;
    std::atomic<uint32> _members{0};  // members with a board entry: ShareWaiting's fast path
};

#endif
