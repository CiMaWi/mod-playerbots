/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The planner: what others offer the bot and what it answered, for its situation: assembly's inbox and the meeting of
// its guild

#include <algorithm>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "AssemblyMgr.h"
#include "AssemblyRules.h"
#include "CharacterCache.h"
#include "DisableMgr.h"
#include "DungeonCatalog.h"
#include "FriendMgr.h"
#include "FriendsConfig.h"
#include "GameTime.h"
#include "GoalInterface.h"
#include "GroupPurposeRules.h"
#include "GuildBook.h"
#include "GuildRules.h"
#include "ItemWorthRules.h"
#include "ObjectMgr.h"
#include "PlannerBotState.h"
#include "PlannerInternal.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "WorldLog.h"

namespace Planner
{
bool Answered(Planner::BotState const& state, uint32 asker, uint32 serial)
{
    return std::any_of(state.offersAnswered.begin(), state.offersAnswered.end(),
                       [asker, serial](Planner::BotState::OfferAnswered const& answered)
                       { return answered.asker == asker && answered.serial == serial; });
}

// The bot took an offer whose step still runs: the world thread has not seated its takers yet
bool TakeOpen(Planner::BotState const& state)
{
    return std::any_of(state.offersAnswered.begin(), state.offersAnswered.end(),
                       [](Planner::BotState::OfferAnswered const& answered) { return answered.take; });
}

// The bot's offers in the published inbox (a guid lookup); null when it holds none
std::vector<AssemblyMgr::OfferNote> const* OffersIn(AssemblyMgr::Inbox const& inbox, Player* bot)
{
    auto const it = inbox.byBot.find(bot->GetGUID().GetCounter());
    return it == inbox.byBot.end() ? nullptr : &it->second;
}

// The inbox changed the bot's offers (T5: the state key has no room for them): one atomic load while its generation
// stands; when it moved, the bot's offers are looked up, the answered ones no longer offered are forgotten, and a new
// signature plans again; the signature holds only the offers the bot reads (TestConstraints::ReadsOffer)
bool OffersChanged(Planner::BotState& state, Player* bot, TestConstraints::Set constraints, uint32 crew)
{
    uint32 const generation = AssemblyMgr::Instance().Generation();
    if (generation == state.offerGeneration)
        return false;
    state.offerGeneration = generation;
    std::shared_ptr<AssemblyMgr::Inbox const> const inbox = AssemblyMgr::Instance().CurrentInbox();
    std::vector<AssemblyMgr::OfferNote> const* const notes = OffersIn(*inbox, bot);
    constexpr uint64 SIGNATURE_PRIME = 1099511628211ull;  // FNV-1a's
    uint64 signature = 0;
    if (notes)
        for (AssemblyMgr::OfferNote const& note : *notes)
            if (TestConstraints::ReadsOffer(constraints, crew, note.crew))
                signature = (signature ^ ((static_cast<uint64>(note.asker) << 32) | note.serial)) * SIGNATURE_PRIME;
    std::erase_if(state.offersAnswered,
                  [notes](Planner::BotState::OfferAnswered const& answered)
                  {
                      return !notes ||
                             std::none_of(notes->begin(), notes->end(), [&answered](AssemblyMgr::OfferNote const& note)
                                          { return note.asker == answered.asker && note.serial == answered.serial; });
                  });
    if (signature == state.offerSignature)
        return false;
    state.offerSignature = signature;
    return true;
}

namespace
{
constexpr uint32 MEETING_LOOK_MS = 5 * IN_MILLISECONDS;

// The way to the guild's meeting, straight on foot; none from another map
std::optional<float> WalkToMeeting(Player* bot, Guilds::GuildMeeting const& meeting)
{
    if (bot->GetMapId() != meeting.map)
        return std::nullopt;
    return WorldTravel::WalkMinutes(bot->GetExactDist(meeting.x, meeting.y, meeting.z), bot->GetSpeed(MOVE_RUN));
}

uint32 GameNow() { return static_cast<uint32>(GameTime::GetGameTime().count()); }
}  // namespace

// Guilds WGU3b: the meeting of the bot's guild for its situation
Goals::GuildMeeting GuildMeetingOf(PlayerbotAI* botAI, Player* bot)
{
    Goals::GuildMeeting facts;
    uint32 const guild = bot->GetGuildId();
    if (!guild)
        return facts;

    uint32 const now = GameNow();
    std::optional<Guilds::GuildMeeting> const meeting = Guilds::StandingMeeting(guild, now);
    if (!meeting)
        return facts;

    facts.guild = guild;
    facts.start = meeting->time.start;
    facts.end = meeting->time.end;
    facts.now = now;
    facts.place = {meeting->map, meeting->x, meeting->y, meeting->z};
    facts.walkMinutes = WalkToMeeting(bot, *meeting);
    facts.instance = bot->GetMap()->Instanceable();
    if (GoalApply::BotGoals const* goals = botAI->planner.goals.get())
    {
        GoalApply::Active const& current = goals->slot.Query();
        facts.setOut = current.kind == Goals::GoalKind::GuildMeet && current.target == guild;
    }
    return facts;
}

// Guilds WGU3b: it became time to decide on the guild's meeting, which nothing in the state key shows. Looked at every
// few seconds, by a bot in a guild only
bool MeetingDue(Planner::BotState& state, Player* bot, uint32 nowMs)
{
    uint32 const guild = bot->GetGuildId();
    if (!guild || (state.meetingLookMs && getMSTimeDiff(state.meetingLookMs, nowMs) < MEETING_LOOK_MS))
        return false;

    state.meetingLookMs = nowMs;
    uint32 const now = GameNow();
    std::optional<Guilds::GuildMeeting> const meeting = Guilds::StandingMeeting(guild, now);
    bool const due = meeting && GuildRules::IsTimeToCome(meeting->time, now, WalkToMeeting(bot, *meeting), false);
    uint32 const start = due ? meeting->time.start : 0;
    if (start == state.meetingDue)
        return false;

    state.meetingDue = start;
    return due;
}

void NoteAttendance(PlayerbotAI* botAI, Player* bot, std::string_view word, uint32 guild, uint32 start,
                    std::optional<float> walkMinutes)
{
    Planner::BotState& state = botAI->planner;
    if (state.attendStart == start && state.attendWord == word)
        return;

    state.attendStart = start;
    state.attendWord = word;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Guild, "attend", word, walkMinutes.value_or(-1.0f),
                       {{"start_in", static_cast<float>(int64(start) - GameNow())}}, guild);
}

namespace
{
// Dungeons WD5d: whether the asker is a friend of the bot (the friend view's score at the friend threshold) or a mate
// of its guild (the character cache's guild of the asker)
bool FriendOrGuildMate(Player* bot, uint32 asker)
{
    std::shared_ptr<FriendRules::FriendView const> const friends = Friends::View();
    for (std::pair<uint32_t, uint32_t> const& pair : friends->Of(bot->GetGUID().GetCounter()))
        if (pair.first == asker && pair.second >= sPlayerbotAIConfig.Friends.FriendScore)
            return true;
    uint32 const guild = bot->GetGuildId();
    return guild && guild == sCharacterCache->GetCharacterGuildIdByGuid(ObjectGuid::Create<HighGuid::Player>(asker));
}
}  // namespace

// The offers the bot has not answered, for its situation: the meeting place, the wait until the step's end (when the
// takers are seated) and the open slots; the job measures the way (Goals::FillOfferWays). A dungeon offer also reads
// here, on the map thread, what its provider may not read on a worker: the tier's disables and the asker's ties. An
// isolated test bot reads only its crew's offers (TestConstraints::ReadsOffer)
std::vector<Goals::JoinOffer> OffersOf(Planner::BotState const& state, Player* bot, TestConstraints::Set constraints,
                                       uint32 crew)
{
    std::vector<Goals::JoinOffer> offers;
    std::shared_ptr<AssemblyMgr::Inbox const> const inbox = AssemblyMgr::Instance().CurrentInbox();
    std::vector<AssemblyMgr::OfferNote> const* const notes = OffersIn(*inbox, bot);
    if (!notes)
        return offers;
    uint32 const now = static_cast<uint32>(GameTime::GetGameTime().count());
    for (AssemblyMgr::OfferNote const& note : *notes)
    {
        if (!TestConstraints::ReadsOffer(constraints, crew, note.crew) || Answered(state, note.asker, note.serial))
            continue;
        Goals::JoinOffer offer;
        offer.asker = note.asker;
        offer.serial = note.serial;
        offer.kind = static_cast<uint8>(note.kind);
        offer.target = note.target;
        offer.place = {note.map, note.x, note.y, note.z};
        offer.walkMinutes = std::numeric_limits<float>::quiet_NaN();
        offer.waitMinutes = note.ends > now ? static_cast<float>(note.ends - now) / MINUTE : 0.0f;
        for (AssemblyRules::Slot const& slot : note.open)
            offer.slots.push_back({static_cast<uint8>(slot.role), slot.minLevel, slot.maxLevel});
        if (offer.kind == static_cast<uint8>(GroupPurposeRules::Kind::Dungeon))
        {
            std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
            DungeonCatalog::Entry const* const entry = catalogue ? catalogue->Find(note.target) : nullptr;
            offer.tierOpen = entry && !sDisableMgr->IsDisabledFor(DISABLE_TYPE_MAP, entry->mapId, nullptr);
            offer.friendAsker = FriendOrGuildMate(bot, note.asker);
        }
        // WS3b: an elite request's figures and the candidate's own credit, the quest in its log or one it may take
        offer.step = static_cast<uint8>(note.step);
        offer.worth = note.worth;
        offer.workMinutes = note.workMinutes;
        if (note.kind == AssemblyRules::Kind::EliteQuest && note.target)
            if (Quest const* quest = sObjectMgr->GetQuestTemplate(note.target))
            {
                QuestStatus const status = bot->GetQuestStatus(note.target);
                offer.credit = status == QUEST_STATUS_INCOMPLETE ||
                               (status == QUEST_STATUS_NONE && bot->CanTakeQuest(quest, false));
            }
        offers.push_back(std::move(offer));
    }
    return offers;
}
}  // namespace Planner
