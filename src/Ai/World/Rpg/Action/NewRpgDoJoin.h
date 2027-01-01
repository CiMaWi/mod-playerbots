/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOT_NEWRPGDOJOIN_H
#define PLAYERBOT_NEWRPGDOJOIN_H

#include "GroupPurposeRules.h"
#include "NewRpgBaseAction.h"

// The goal Join (groups and guilds WS12d, plan section 3.6): the way to the meeting place of the bot's own party. An
// answer to an offer starts nothing (planner-7 PX2b): the world thread seats the takers at the step's end and adds them
// to the asker's group, and the purpose that gathers then starts this status, over a trip or an errand's walk too. A
// bot whose purpose gathers, the asker or a member, after a reset, relog or restart too. While the purpose is Gathering
// the bot walks to the meeting place (the shared walker, GoTo) unless it stands within the meeting radius, and waits
// there; while it is Assembling again (a member was lost) it waits. A refused or given up way (or the test constraint
// nomeet) is cannot_come: reported to assembly (AssemblyMgr::PushCannotCome), which takes the bot out of the group and
// seeks its slot again. A dungeon party at Ready waits at its meeting place until it sets out (dungeons WD5f,
// GroupPurposeRules::WaitsToSetOut): a member not provisioned walks on into the vendor's reach, a provisioned one walks
// to the givers of its dungeon's quests it can take near the meeting place and takes them (dungeons WD27,
// DungeonQuests), the others stand within the meeting radius. Once it set out, a member of a party with a catalogue
// dungeon goes in (dungeons WD6a, GroupPurposeRules::GoesIn): the trip to the entrance teleport's arrival point, and
// inside it stands while the purpose lives. The status ends by itself: the purpose ended or Ready (a dungeon's without
// a catalogue dungeon once it set out), the group left, cannot_come, a failed trip in (its typed end), or its deadline
// (PastDeadline: the purpose's deadline, read again each tick, and the grace). WS3b: an asker's own elite request
// starts it too, before its want reached the world thread (DoJoin::asking): it waits until its purpose assembles, else
// ends not_asked. WS20b2 (WS.80): the asker walks to the offer's place, its target's node, first (DoJoin::walk) and
// queues its want on arrival, the place it then stands at the meeting place, so earshot hears the bots that work there;
// a walk refused or given up ends the goal by the walk's typed end (or no_walk), with no request. Guilds WGU3b: a
// member's way to its guild's meeting and its wait there (DoJoin::meet) are the same status without a party
class NewRpgDoJoinAction : public NewRpgBaseAction
{
public:
    NewRpgDoJoinAction(PlayerbotAI* botAI) : NewRpgBaseAction(botAI, "new rpg do join") {}
    bool Execute(Event event) override;

    // The status core's deadline of the wait (NewRpgStatus.cpp)
    static bool PastDeadline(PlayerbotAI* botAI);
    // Dungeons-3 WF13 (GroupPurposeRules::InsideMoveOf): a member standing on its run's map has the status join and no
    // status's trip. Ends the trip and starts join where they are missing and answers what it did. One view read,
    // O(1)
    static GroupPurposeRules::InsideMove HoldInside(PlayerbotAI* botAI);
    // HoldInside at each AI check (PlayerbotAI::Step) of a living member out of combat, so an entry on foot, the
    // finder's teleport, a rise, a login and a restart inside all pass it (a far teleport without a trip resets the
    // status). Not only in the status update: the run's driver acts ahead of that action nearly each tick
    static void CheckInside(PlayerbotAI* botAI);
    // The time the world thread has after the purpose's deadline to end it, and for an own request to begin
    static constexpr uint32 JOIN_GRACE_SECONDS = 30;
    // An asker's want (WS3b) reaches the world thread's next pass; past this its purpose never began (the want was
    // refused, or its request ended at once with no candidate) and the wait ends
    static constexpr uint32 ASK_GRACE_SECONDS = 10;
    // WS20b2: the asker's walk to its elite offer's place ends this close to it, well inside the meeting radius
    static constexpr float ASK_REACH_YARDS = 10.0f;
    // The walk to the meeting place ends this close to it, well inside the meeting radius (AssemblyRules::MEET_YARDS)
    static constexpr float MEET_REACH_YARDS = 5.0f;
    // A held member short of provisions walks this close to the meeting place, a vendor's spawn (dungeons WD5f):
    // inside the reach of an interaction (INTERACTION_DISTANCE, 5.5 yd)
    static constexpr float VENDOR_REACH_YARDS = 3.0f;
    // The trip in ends this close to the entrance teleport's arrival point, where the portal puts the bot (WD6a)
    static constexpr float INSIDE_REACH_YARDS = 5.0f;
    // A finder's teleport that did not take the member in is asked again after this
    static constexpr uint32 TELEPORT_RETRY_SECONDS = 5;
    // Dungeons WD27: a member on its way to a giver looks for it within this distance of its spawn; the walk to the
    // spawn ends this close to it, where a giver not found is taken as gone
    static constexpr float GIVER_SEARCH_YARDS = 30.0f;
    static constexpr float GIVER_PLACE_REACH_YARDS = 5.0f;

private:
    // The bot only waits, which is no find of a look (ClockFinds.h): for an event (the purpose's publish, the walk's
    // end), and for untilSeconds (game time) where that is given
    bool StandBy(uint32 untilSeconds = 0);
    // WS20b2: the asker's walk to the offer's place; on arrival its want goes to the world thread
    // (AssemblyMgr::PushWant) and the wait for its purpose begins (DoJoin::asking)
    bool WalkToAsk(NewRpgInfo::DoJoin& data);
    // The guild's meeting: the way there, then the wait until GuildRules::MEETING_WAIT after its start (wait_over). It
    // ends early when the meeting or the membership does (meeting_over), in a group (grouped), carried into an instance
    // (instance) and without a way (cannot_come)
    bool Meet(NewRpgInfo::DoJoin::GuildMeet& meet);
    // In the party: the way to the meeting place and the wait there, by the purpose's state
    bool Gather(NewRpgInfo::DoJoin const& data, uint32 map, float x, float y, float z);
    // A dungeon party waiting to set out: the walk into the vendor's reach, the takes of the dungeon's quests (the
    // purpose's asker; dungeon: its catalogue id, 0 for none), or the wait within the meeting radius
    bool Hold(uint32 map, float x, float y, float z, uint32 asker, uint32 dungeon);
    // Dungeons WD27: the walk to the next giver of the member's take list and the takes there; false when none is left
    bool TakeQuests(uint32 map, float x, float y, uint32 asker, uint32 dungeon);
    // The takes at a giver within reach: only the listed quests, by the game's accept
    void TakeAt(ObjectGuid guid, uint32 asker, uint32 giver, std::vector<uint32> const& quests, float yards);
    // The wait within the meeting radius, the walk back into it first (Hold's end; a finder row's member, WD6c)
    bool Stand(uint32 map, float x, float y, float z);
    // The walk of a set-out party's member; one of a person's company that no way leads there stays outside and says so
    // (GroupPurposeMgr::QueueNoWay)
    void WalkOrStay(WorldPosition const& place, float reach);
    // A set-out member's trip in to the dungeon's arrival point (dungeons WD6a)
    bool GoIn(uint32 map, float x, float y, float z);
    // Groups-3 GC12: a member the finder's teleport left outside (in a fight, dead or falling then) asks for it as a
    // client's button does, once it can go
    bool TeleportIn(NewRpgInfo::DoJoin& data);
};

#endif
