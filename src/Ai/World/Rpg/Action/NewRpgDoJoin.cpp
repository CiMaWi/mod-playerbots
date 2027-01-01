/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NewRpgDoJoin.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "AssemblyConfig.h"
#include "AssemblyMgr.h"
#include "AssemblyRules.h"
#include "BotStepRows.h"
#include "BotTravel.h"
#include "DungeonCatalog.h"
#include "DungeonQuests.h"
#include "FollowRules.h"
#include "GameTime.h"
#include "GossipDef.h"
#include "Group.h"
#include "GroupProvisions.h"
#include "GroupPurposeMgr.h"
#include "GuildBook.h"
#include "ItemBotFacts.h"
#include "Map.h"
#include "NewRpgInfo.h"
#include "NewRpgStatusEnd.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "ObjectiveMemory.h"
#include "ObjectiveTable.h"
#include "Opcodes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "TravelMgr.h"
#include "WorldPacket.h"
#include "WorldSession.h"

namespace
{
uint32 Now() { return static_cast<uint32>(GameTime::GetGameTime().count()); }
}  // namespace

bool NewRpgDoJoinAction::Execute(Event /*event*/)
{
    auto* const data = std::get_if<NewRpgInfo::DoJoin>(&botAI->rpgInfo.data);
    if (!data)
        return false;

    if (data->meet)
        return Meet(*data->meet);

    // The asker's purpose, read by the asker: a groupless asker's too, and a member's whose group the purpose's end
    // is still releasing (EndPurpose publishes before Release's leave packets), so a done purpose is not a leave
    std::shared_ptr<GroupPurposeMgr::View const> const view = GroupPurposeMgr::Instance().CurrentView();
    auto const found = view->byAsker.find(data->asker);
    GroupPurposeMgr::ViewEntry const* const purpose = found != view->byAsker.end() ? &found->second : nullptr;
    // WS20b2: the asker's elite want waits for its walk to the offer's place
    if (data->walk)
        return WalkToAsk(*data);
    // WS3b: the asker's want is on its way while its purpose is not assembling or gathering yet (none, or its questing
    // group's at Ready); the world thread's refusal or an at once end leaves it so until the grace is over
    if (data->asking)
    {
        if (purpose && (purpose->state == GroupPurposeRules::State::Assembling ||
                        purpose->state == GroupPurposeRules::State::Gathering))
            data->asking = 0;
        else if (Now() > data->asking)
        {
            RpgStatus::End(botAI, StatusEnd::Outcome::Interrupted, {.word = "not_asked"});
            return true;
        }
        else
            return StandBy(data->asking + 1);
    }
    if (data->joined && !purpose)
    {
        RpgStatus::End(botAI, StatusEnd::Outcome::Finished, {.word = "purpose_ended"});
        return true;
    }

    Group const* const group = bot->GetGroup();
    bool const asker = data->asker == bot->GetGUID().GetCounter();
    if (asker || (group && group->IsMember(ObjectGuid::Create<HighGuid::Player>(data->asker))))
    {
        // The bot's own request (dungeons WD5e-ii) is asked at the world thread's next pass: no purpose yet is the
        // wait for it; a refused request leaves none, and the deadline's grace ends the wait
        if (asker && !data->joined && !purpose)
            return StandBy();
        if (!purpose || (!asker && purpose->group != group->GetGUID().GetCounter()))
        {
            RpgStatus::End(botAI, StatusEnd::Outcome::Finished, {.word = "purpose_ended"});
            return true;
        }
        // The purpose's deadline, read again: a hand-over (dungeons WD5c) moves it, and the trip in (WD6a) runs to it
        data->joined = true;
        data->deadline = purpose->deadline + JOIN_GRACE_SECONDS;
        // Groups-4 GD.1: told to "wait here", it neither walks nor takes the finder's teleport in, and goes on once
        // freed. A chat command's wait does not pause the plan, so it is asked here
        if (purpose->withPerson && botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT))
            return StandBy();
        // Groups-3 GC9: a person that goes in ends the wait at the meeting place; until then it lasts past the set-out,
        // and a member that stays outside keeps none (GC10)
        bool const meets = GroupPurposeMgr::Meets(*purpose, bot);
        bool const held = purpose->state == GroupPurposeRules::State::Ready && meets;
        if (purpose->state == GroupPurposeRules::State::Ready && !held)
        {
            // Dungeons WD6a: a set-out party with a catalogue dungeon goes in (GroupPurposeRules::GoesIn); inside, the
            // member stands where the portal put it while the purpose lives, for the driver to take the party on. A
            // finder row's member (WD6c) stands at the meeting place: the world thread queues the party, the finder's
            // teleport takes it in. A raid's member stands there until its leader is inside (WPE34)
            std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue =
                GroupPurposeRules::EntersInstance(purpose->kind) && purpose->target ? DungeonCatalog::Current()
                                                                                    : nullptr;
            if (DungeonCatalog::Entry const* entry = catalogue ? catalogue->FindAny(purpose->target) : nullptr)
            {
                DungeonCatalog::Team const team =
                    bot->GetTeamId() == TEAM_HORDE ? DungeonCatalog::Team::Horde : DungeonCatalog::Team::Alliance;
                switch (GroupPurposeMgr::WayInOf(*purpose, bot, entry->ReachOf(team) == DungeonCatalog::Reach::Finder))
                {
                    case GroupPurposeRules::WayIn::Walk:
                        return GoIn(entry->mapId, entry->insideX, entry->insideY, entry->insideZ);
                    case GroupPurposeRules::WayIn::Finder:
                        if (purpose->byFinder)
                            return TeleportIn(*data);
                        return Stand(purpose->map, purpose->x, purpose->y, purpose->z);
                    case GroupPurposeRules::WayIn::Behind:
                        return Stand(purpose->map, purpose->x, purpose->y, purpose->z);
                    case GroupPurposeRules::WayIn::None:
                        break;
                }
                return true;
            }
            // A purpose that goes on at Ready (not a meet), a dungeon without a catalogue dungeon once its party set
            // out (WD5f): the party stands there, the goal is done
            RpgStatus::End(botAI, StatusEnd::Outcome::Finished, {.word = "ready"});
            return true;
        }
        if (held && purpose->step >= GroupPurposeRules::SET_OUT_STEP)
            return Stand(purpose->map, purpose->x, purpose->y, purpose->z);
        if (held)
            return Hold(purpose->map, purpose->x, purpose->y, purpose->z, purpose->asker,
                        purpose->kind == GroupPurposeRules::Kind::Dungeon ? purpose->target : 0);
        if (asker && purpose->state == GroupPurposeRules::State::Assembling &&
            purpose->step == static_cast<uint8>(AssemblyRules::Step::City))
        {
            // The step city (WS12e): the asker walks to the capital. A goal started without one ends, so the planner
            // starts it again with it
            if (!data->city)
            {
                RpgStatus::End(botAI, StatusEnd::Outcome::Interrupted, {.word = "city"});
                return true;
            }
            return Gather(*data, data->city->GetMapId(), data->city->GetPositionX(), data->city->GetPositionY(),
                          data->city->GetPositionZ());
        }
        if (!meets)
            return StandBy();  // Assembling again (a member was lost): the bot waits for the slot's new member
        return Gather(*data, purpose->map, purpose->x, purpose->y, purpose->z);
    }
    RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = "left"});
    return true;
}

bool NewRpgDoJoinAction::Meet(NewRpgInfo::DoJoin::GuildMeet& meet)
{
    auto const end = [this](StatusEnd::Outcome outcome, char const* word)
    {
        RpgStatus::End(botAI, outcome, {.word = word});
        return true;
    };
    uint32 const now = Now();
    std::optional<Guilds::GuildMeeting> const meeting =
        bot->GetGuildId() == meet.guild ? Guilds::StandingMeeting(meet.guild, now) : std::nullopt;
    // One that starts later is the next one
    if (!meeting || meeting->time.start > meet.start)
        return end(StatusEnd::Outcome::Interrupted, "meeting_over");
    if (now >= meeting->time.start + GuildRules::MEETING_WAIT)
        return meet.arrived ? end(StatusEnd::Outcome::Finished, "wait_over")
                            : end(StatusEnd::Outcome::Abandoned, "too_late");
    if (bot->GetGroup())
        return end(StatusEnd::Outcome::Interrupted, "grouped");
    if (bot->GetMap()->Instanceable())
        return end(StatusEnd::Outcome::Interrupted, "instance");

    if (bot->GetMapId() == meeting->map &&
        AssemblyRules::AtMeeting(bot->GetPositionX() - meeting->x, bot->GetPositionY() - meeting->y,
                                 bot->GetPositionZ() - meeting->z))
    {
        if (!meet.arrived)
        {
            Planner::NoteAttendance(botAI, bot, GuildRules::ATTEND_ARRIVED, meet.guild, meet.start, 0.0f);
            GuildBook::Instance().PushArrival(meet.guild, bot->GetGUID().GetCounter());
        }
        bool const waited = std::exchange(meet.arrived, true);
        uint32 const until = meeting->time.start + GuildRules::MEETING_WAIT;
        if (waited)
            return StandBy(until);
        botAI->LookAt(BotEvents::Due::Join, (until - now) * IN_MILLISECONDS);
        return true;
    }

    // A failed walk ended the status already (GoTo's typed end); one it left running ends here
    if (GoTo(WorldPosition(meeting->map, meeting->x, meeting->y, meeting->z), MEET_REACH_YARDS) ==
            ::GoTo::Answer::Failed &&
        std::holds_alternative<NewRpgInfo::DoJoin>(botAI->rpgInfo.data))
        return end(StatusEnd::Outcome::Abandoned, "cannot_come");
    return true;
}

bool NewRpgDoJoinAction::WalkToAsk(NewRpgInfo::DoJoin& data)
{
    // The way there, a trip like any other: refused or given up (death included), the goal ends like a failed stop,
    // by the walk's typed end, and no want is queued
    ::GoTo::Answer const answer = GoTo(*data.walk, ASK_REACH_YARDS);
    if (answer == ::GoTo::Answer::Going)
        return true;
    if (answer == ::GoTo::Answer::Failed || !data.want)
    {
        // GoTo ended the status already (its typed end); a status it left running ends here
        if (std::holds_alternative<NewRpgInfo::DoJoin>(botAI->rpgInfo.data))
            RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = "no_walk"});
        return true;
    }

    // There: the want goes to the world thread with the place the bot stands at as the meeting place, and the wait
    // for its purpose begins (the asking grace, then the family's deadline)
    AssemblyRules::WantOrder order = *data.want;
    order.map = bot->GetMapId();
    order.x = bot->GetPositionX();
    order.y = bot->GetPositionY();
    order.z = bot->GetPositionZ();
    AssemblyMgr::Instance().PushWant(bot->GetGUID().GetCounter(), order);
    if (order.kind == AssemblyRules::Kind::Objective)
        if (Objectives::AreaRow const* const row = Objectives::RowOfZone(order.target))
            botAI->objectiveMemory.Of(row->area).askedMs = std::max<uint32>(getMSTime(), 1);
    data.walk.reset();
    data.want.reset();
    data.asking = Now() + ASK_GRACE_SECONDS;
    data.deadline = data.asking + sPlayerbotAIConfig.Assembly.DeadlineSeconds + JOIN_GRACE_SECONDS;
    return true;
}

bool NewRpgDoJoinAction::StandBy(uint32 untilSeconds)
{
    BotStepRows::tally.onlyWaited = true;
    if (uint32 const now = Now(); untilSeconds > now)
        botAI->LookAt(BotEvents::Due::Join, (untilSeconds - now) * IN_MILLISECONDS);
    return true;
}

bool NewRpgDoJoinAction::Gather(NewRpgInfo::DoJoin const& data, uint32 map, float x, float y, float z)
{
    // Within the meeting radius the bot waits; the world thread sees who stands there (AssemblyMgr's look)
    if (bot->GetMapId() == map &&
        AssemblyRules::AtMeeting(bot->GetPositionX() - x, bot->GetPositionY() - y, bot->GetPositionZ() - z))
        return StandBy();

    // The way there, a trip like any other: refused or given up (death included), the bot cannot come. A test's
    // nomeet refuses it before the walk
    bool const refused = TestConstraints::MeetRefused(botAI->testConstraints) ||
                         GoTo(WorldPosition(map, x, y, z), MEET_REACH_YARDS) == ::GoTo::Answer::Failed;
    if (!refused)
        return true;

    AssemblyMgr::Instance().PushCannotCome(data.asker, bot->GetGUID().GetCounter());
    RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = "cannot_come"});
    return true;
}

bool NewRpgDoJoinAction::Hold(uint32 map, float x, float y, float z, uint32 asker, uint32 dungeon)
{
    // A member short of food or water walks on into the vendor's reach (the meeting radius is wider than the reach of
    // an interaction), where the `provision vendor` trigger buys; a provisioned one stands within the meeting radius.
    // A failed walk ends the status by itself (GoTo's typed end) and is not cannot_come: the request is handed over,
    // the planner's Join starts the way again, and the provisions wait bounds it
    WorldPosition const place(map, x, y, z);
    // Item use WI21d: the set-out wait is where a member places a feast or a ritual for the group (ItemUse::PlaceFor);
    // a ritual's table spares the short ones their walk to the vendor
    ItemUse::NoteGroupHold(botAI);
    if (!Provisions::Provisioned(bot))
    {
        GoTo(place, VENDOR_REACH_YARDS);
        return true;
    }
    if (TakeQuests(map, x, y, asker, dungeon))
        return true;
    return Stand(map, x, y, z);
}

bool NewRpgDoJoinAction::TakeQuests(uint32 map, float x, float y, uint32 asker, uint32 dungeon)
{
    // The list is made once per purpose (DungeonQuests::Next): without a catalogue dungeon or its quests it is empty,
    // so the world thread does not wait for it. A giver not found at its spawn, a failed walk or approach drops the
    // giver's quests for this purpose, so the set-out is never held past the wait
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = dungeon ? DungeonCatalog::Current() : nullptr;
    DungeonCatalog::Entry const* entry = catalogue && catalogue->questsResolved ? catalogue->Find(dungeon) : nullptr;
    std::optional<DungeonQuests::Visit> const visit = DungeonQuests::Next(bot, botAI, asker, entry, map, x, y);
    if (!visit)
        return false;

    WorldObject* giver = nullptr;
    if (bot->GetMapId() == visit->mapId && bot->GetDistance2d(visit->x, visit->y) <= GIVER_SEARCH_YARDS)
    {
        if (visit->isObject)
            giver = bot->FindNearestGameObject(visit->entry, GIVER_SEARCH_YARDS);
        else
            giver = bot->FindNearestCreature(visit->entry, GIVER_SEARCH_YARDS);
    }
    if (!giver)
    {
        ::GoTo::Answer const walked =
            GoTo(WorldPosition(visit->mapId, visit->x, visit->y, visit->z), GIVER_PLACE_REACH_YARDS);
        if (walked != ::GoTo::Answer::Going)
            DungeonQuests::DropGiver(bot, asker, visit->giver,
                                     walked == ::GoTo::Answer::There ? "no_giver" : "unreachable", visit->yards);
        return true;
    }
    ::GoTo::Answer const approached = Approach(giver->GetGUID());
    if (approached == ::GoTo::Answer::Going)
        return true;
    if (approached == ::GoTo::Answer::Failed)
    {
        DungeonQuests::DropGiver(bot, asker, visit->giver, "unreachable", visit->yards);
        return true;
    }
    TakeAt(giver->GetGUID(), asker, visit->giver, visit->quests, visit->yards);
    return true;
}

void NewRpgDoJoinAction::TakeAt(ObjectGuid guid, uint32 asker, uint32 giver, std::vector<uint32> const& quests,
                                float yards)
{
    // As InteractWithNpcOrGameObjectForQuest, limited to the listed quests: the giver's quest menu, the game's take
    // check and its accept
    WorldObject* object = ObjectAccessor::GetWorldObject(*bot, guid);
    if (!object || !bot->CanInteractWithQuestGiver(object))
    {
        DungeonQuests::DropGiver(bot, asker, giver, "unreachable", yards);
        return;
    }
    bot->PrepareQuestMenu(guid);
    QuestMenu const& menu = bot->PlayerTalkClass->GetQuestMenu();
    for (uint32 const id : quests)
    {
        bool offered = false;
        for (uint8 idx = 0; idx < menu.GetMenuItemCount(); ++idx)
            offered = offered || menu.GetItem(idx).QuestId == id;
        Quest const* quest = sObjectMgr->GetQuestTemplate(id);
        bool taken = false;
        if (offered && quest && bot->GetQuestStatus(id) == QUEST_STATUS_NONE && bot->CanTakeQuest(quest, false) &&
            bot->CanAddQuest(quest, false))
        {
            AcceptQuest(quest, guid);
            taken = bot->GetQuestStatus(id) != QUEST_STATUS_NONE;
        }
        if (taken)
        {
            Planner::NoteBusiness(botAI);
            botAI->RecordQuestAccepted(id);
        }
        DungeonQuests::Done(bot, asker, id, taken ? "taken" : (offered ? "refused" : "not_offered"), yards);
    }
}

bool NewRpgDoJoinAction::Stand(uint32 map, float x, float y, float z)
{
    if (bot->GetMapId() == map &&
        AssemblyRules::AtMeeting(bot->GetPositionX() - x, bot->GetPositionY() - y, bot->GetPositionZ() - z))
        return StandBy();
    WalkOrStay(WorldPosition(map, x, y, z), MEET_REACH_YARDS);
    return true;
}

void NewRpgDoJoinAction::WalkOrStay(WorldPosition const& place, float reach)
{
    if (GoTo(place, reach) == ::GoTo::Answer::Failed && FollowFar::NoTripReaches(::GoTo::CauseOf(LostWayWord())) &&
        bot->GetGroup())
        GroupPurposeMgr::Instance().QueueNoWay(bot->GetGroup()->GetGUID().GetCounter(), bot->GetGUID().GetCounter());
}

bool NewRpgDoJoinAction::GoIn(uint32 map, float x, float y, float z)
{
    // The cross-map walk goes by trip: the route's Portal link is its portal leg, which walks into the entrance's
    // trigger (UsePortal), and the far teleport keeps the status that holds the trip. A refused or failed trip ends the
    // status by itself with its typed end (GoTo); the planner's Join (GoesIn) starts it again. Groups-3 GC9: a member
    // of a person's party that no way leads in stays outside instead, and says so
    WalkOrStay(WorldPosition(map, x, y, z), INSIDE_REACH_YARDS);
    return true;
}

bool NewRpgDoJoinAction::TeleportIn(NewRpgInfo::DoJoin& data)
{
    uint32 const now = static_cast<uint32>(GameTime::GetGameTime().count());
    if (now < data.finderAt || !bot->IsAlive() || bot->IsInCombat() || bot->IsBeingTeleported())
        return StandBy(data.finderAt);

    data.finderAt = now + TELEPORT_RETRY_SECONDS;
    WorldPacket* packet = new WorldPacket(CMSG_LFG_TELEPORT, 1);
    *packet << false;  // in, not out
    bot->GetSession()->QueuePacket(packet);
    botAI->LookAt(BotEvents::Due::Join, TELEPORT_RETRY_SECONDS * IN_MILLISECONDS);
    return true;
}

void NewRpgDoJoinAction::CheckInside(PlayerbotAI* botAI)
{
    Player const* const bot = botAI->GetBot();
    if (bot->IsAlive() && !bot->IsInCombat())
        HoldInside(botAI);
}

GroupPurposeRules::InsideMove NewRpgDoJoinAction::HoldInside(PlayerbotAI* botAI)
{
    using GroupPurposeRules::InsideMove;
    Player* const bot = botAI->GetBot();
    // Outside an instance the rule costs one read
    Map const* const map = bot->GetMap();
    if (!map || !map->IsDungeon())
        return InsideMove::Outside;
    std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
    if (!purpose)
        return InsideMove::Outside;

    uint32 const dungeonMap = GroupPurposeMgr::DungeonMapOf(*purpose);
    auto const* const data = std::get_if<NewRpgInfo::DoJoin>(&botAI->rpgInfo.data);
    BotTravel const& travel = botAI->GetTravel();
    bool const statusTrip = travel.Trip() && travel.TripHolder() != RpgStatus::FOLLOW_HOLDER;
    InsideMove const move = GroupPurposeRules::InsideMoveOf(
        GroupPurposeRules::HoldsNoTrip(purpose->kind, purpose->state, purpose->step, dungeonMap, bot->GetMapId()),
        data && data->joined && data->asker == purpose->asker, statusTrip);
    if (move == InsideMove::Outside || move == InsideMove::Keep)
        return move;

    // A walked entry's trip went to the run's own map: it arrived. Another trip (to the meeting place, a quest, an
    // errand) was overtaken by the finder's teleport
    if (statusTrip && travel.Trip()->dest.GetMapId() == dungeonMap)
        RpgStatus::TripEnded(botAI, StatusEnd::Outcome::Arrived);
    else if (statusTrip)
        RpgStatus::TripEnded(botAI, StatusEnd::Outcome::Interrupted,
                             {.word = "abort", .source = "abort:status", .text = "a member inside its run"});
    if (move == InsideMove::Join)
    {
        NewRpgInfo::DoJoin join;
        join.asker = purpose->asker;
        join.deadline = purpose->deadline + JOIN_GRACE_SECONDS;
        join.joined = true;
        RpgStatus::Start(botAI, std::move(join), "inside");
    }
    return move;
}

bool NewRpgDoJoinAction::PastDeadline(PlayerbotAI* botAI)
{
    auto const* const data = std::get_if<NewRpgInfo::DoJoin>(&botAI->rpgInfo.data);
    if (!data)
        return false;
    uint32 const now = Now();
    if (now > data->deadline)
        return true;
    botAI->LookAt(BotEvents::Due::Status, (data->deadline - now + 1) * IN_MILLISECONDS);
    return false;
}
