/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AssemblyMgr.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AssemblyConfig.h"
#include "BridgeTexts.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "DisableMgr.h"
#include "DungeonAsk.h"
#include "DungeonCatalog.h"
#include "DungeonCompanyRules.h"
#include "DungeonWishRules.h"
#include "EventLog.h"
#include "FriendMgr.h"
#include "FriendsConfig.h"
#include "GameTime.h"
#include "Group.h"
#include "GroupMgr.h"
#include "GroupPurposeMgr.h"
#include "Log.h"
#include "Map.h"
#include "MapMgr.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "PlannerBotState.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "QuestGroupConfig.h"
#include "RandomPlayerbotMgr.h"
#include "StarterMgr.h"
#include "TestConstraints.h"
#include "ThreadCheck.h"
#include "TravelMgr.h"
#include "World.h"
#include "WorldLog.h"

using namespace AssemblyRules;

namespace
{
// The published inbox: swapped whole at every pass that changed an offer, readers keep theirs
Planner::SharedSlot<AssemblyMgr::Inbox> inboxSlot;

// An asker not in the who snapshot yet (a login, a restart) is looked at again so soon; the deadline still ends it
constexpr uint32 HOLD_SECONDS = 2;
constexpr uint32 PRUNE_MS = 60 * 1000;

// The `Assembly refused` row's amount
constexpr int64 REFUSED_INVALID = 1;
constexpr int64 REFUSED_RECENTLY_FAILED = 2;
constexpr int64 REFUSED_NOT_RANDOM = 3;
constexpr int64 REFUSED_GROUPED = 4;
constexpr int64 REFUSED_PURPOSE = 5;
// Code 6 stays unused: it was the refusal at the removed limit on dungeon parties, and old rows carry it

// A refusal's word in the asker's decision:dungeon row (the `Assembly refused` row's code)
char const* RefusalWord(int64 code)
{
    switch (code)
    {
        case REFUSED_INVALID:
            return "invalid";
        case REFUSED_RECENTLY_FAILED:
            return "recently_failed";
        case REFUSED_NOT_RANDOM:
            return "not_random";
        case REFUSED_GROUPED:
            return "grouped";
        case REFUSED_PURPOSE:
            return "purpose";
        default:
            return "other";
    }
}

// Dungeons WD26 (WD.32, WD.3): a questing group's dungeon request seeks the roles its members do not fill
// (DungeonWish::PartyRequestOf), in the asked-from band the asker's needs name (WE7: the target band's lowest level up
// to the finder's highest), with every member online and in that band. On the world thread, which may read every
// member. Empty when the slots are set, else why not
std::string PartySlots(Group const& group, Request& request)
{
    if (request.slots.empty())
        return "the asker's needs name no slot";
    uint8 const minLevel = request.slots.front().minLevel;
    uint8 const maxLevel = request.slots.front().maxLevel;
    std::vector<uint8> roles;
    for (Group::MemberSlot const& slot : group.GetMemberSlots())
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid);
        if (!member)
            return "a member of the group is offline";
        if (member->GetLevel() < minLevel || member->GetLevel() > maxLevel)
            return "a member of the group is outside the dungeon's asked-from band";
        roles.push_back(DungeonAsk::SpecRoles(member));
    }
    std::optional<Request> party = DungeonWish::PartyRequestOf(roles, minLevel, maxLevel);
    if (!party)
        return "the members' roles leave no seat in a party";
    request.slots = std::move(party->slots);
    return "";
}

// PvE development WPE31: why the bot is no member of the raid (None: it may be one), by its own save and the
// entrance's requirements; the tier is open as a dungeon offer's (its map is not disabled)
DungeonCatalog::RaidRefusal RaiderRefusal(Player* bot, DungeonCatalog::Entry const& raid, uint32 leaderCopy)
{
    return DungeonCatalog::CheckRaider(raid, !sDisableMgr->IsDisabledFor(DISABLE_TYPE_MAP, raid.mapId, nullptr),
                                       static_cast<uint8>(bot->GetLevel()), DungeonCatalog::RaidFactsOf(bot, raid),
                                       leaderCopy);
}

// WS17d: the party the slots join, for the fit: the asker first and, when it is in a group, its group
std::vector<Planner::QuestGroupRules::Seat> SeatsWith(Player* asker)
{
    std::vector<Planner::QuestGroupRules::Seat> seats = {DungeonAsk::SeatOf(asker)};
    if (Group* group = asker->GetGroup())
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            if (Player* member = ref->GetSource(); member && member != asker)
                seats.push_back(DungeonAsk::SeatOf(member));
    return seats;
}

uint32 Now() { return static_cast<uint32>(GameTime::GetGameTime().count()); }

ObjectGuid PlayerGuid(uint32 counter) { return ObjectGuid::Create<HighGuid::Player>(counter); }

// The step city's arrival (WS12e): the who entry stands at a bank spot of its side's capitals, one with a bit in
// `worth` (PX2d). Judged on the entry, since the step's candidates are measured from it
bool AtCapital(Planner::WhoEntry const& entry, uint8 worth)
{
    std::vector<WorldLocation> const spots = sTravelMgr.CapitalSpots(static_cast<TeamId>(entry.team));
    for (size_t index = 0; index < spots.size(); ++index)
        if ((worth & (1u << index)) && entry.mapId == spots[index].GetMapId() &&
            AssemblyRules::AtMeeting(entry.x - spots[index].GetPositionX(), entry.y - spots[index].GetPositionY(),
                                     entry.z - spots[index].GetPositionZ()))
            return true;
    return false;
}

// PX2d: the side's capital spots as CitiesWorth reads them, in CapitalSpots' order
std::vector<CitySpot> CitySpotsOf(TeamId team)
{
    std::vector<CitySpot> spots;
    for (WorldLocation const& spot : sTravelMgr.CapitalSpots(team))
    {
        float const x = spot.GetPositionX();
        float const y = spot.GetPositionY();
        float const z = spot.GetPositionZ();
        spots.push_back({spot.GetMapId(), sMapMgr->GetZoneId(PHASEMASK_NORMAL, spot.GetMapId(), x, y, z), x, y, z});
    }
    return spots;
}

std::string NameOf(uint32 guid)
{
    std::string name;
    if (!sCharacterCache->GetCharacterNameByGuid(PlayerGuid(guid), name))
        name = "#" + std::to_string(guid);
    return name;
}

// The first word and the rest of a console line
std::pair<std::string, std::string_view> SplitName(char const* args)
{
    std::string_view const text = args ? std::string_view(args) : std::string_view();
    std::vector<std::string_view> const words = GroupPurposeRules::Words(text);
    if (words.empty())
        return {"", ""};
    size_t const rest = static_cast<size_t>(words[0].data() + words[0].size() - text.data());
    return {std::string(words[0]), text.substr(rest)};
}

std::string SlotsText(Request const& request)
{
    std::string const needs = FormatNeeds(request);
    size_t const space = needs.find(' ');
    return space == std::string::npos ? needs : needs.substr(space + 1);
}

// What a taker's join finds (TakerAnswer). Its planner checked the offer some seconds ago on its own map thread; this
// is the world thread's look at the moment of the join. A member of a questing group that plays passes (WS20a2, WS.77:
// PurposeHolds, as the offer's Candidates): it leaves that group first (LeaveForOffer)
TakerFacts TakerFactsOf(Player const* asker, Player* bot)
{
    TakerFacts facts;
    facts.person = bot && IsPersonPlayer(bot);
    PlayerbotAI const* const botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    facts.known = bot && (facts.person || botAI);
    if (!facts.known)
        return facts;
    facts.inWorld = bot->IsInWorld() && !bot->IsBeingTeleported() &&
                    !(botAI && TestConstraints::JoinHeldUp(botAI->testConstraints));
    if (!facts.inWorld)
        return facts;

    facts.alive = bot->IsAlive();
    std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
    bool const playing = purpose && !PurposeHolds(purpose->kind, purpose->state);
    // Groups-2 GR19b: a person seated by its own yes (take_seat) joins only when it is in no group: it never leaves one
    facts.grouped = bot->GetGroup() && (facts.person || !playing || (asker && bot->GetGroup() == asker->GetGroup()));
    facts.held = purpose && !playing;
    facts.instanced = bot->GetMap()->Instanceable() || bot->InBattlegroundQueue();
    facts.otherSide = asker && bot->GetTeamId() != asker->GetTeamId();
    facts.inTheAir = bot->IsInFlight();
    return facts;
}

// Groups-guilds WS20a2 (WS.77): a taker in a questing group that plays leaves it before it joins, here on the world
// thread (true: it left). The row while it is still a member; the removal at once, so the join can follow in the same
// pass (a queued disband packet would come later). The core disbands a pair, which ends its purpose (the mate's
// QuestGroup ended); a larger group loses one member, and the removal's hooks reseat the purpose and the board as at
// any leave
bool LeaveForOffer(Player* bot)
{
    Group* group = bot->GetGroup();
    EventLog::Emit(bot, EventLog::EventType::GroupLeave, "offer", group->GetGUID().GetCounter());
    group->RemoveMember(bot->GetGUID());
    return !bot->GetGroup();
}

// Whether the asker can take members now (LeadAnswer): it is in its purpose's group (a questing group's purpose that
// reopened may have another leader, WS3b), or is still alone when the purpose has none
LeadFacts LeadFactsOf(Player* asker, GroupPurposeRules::Purpose const* purpose)
{
    LeadFacts facts;
    facts.known = purpose && asker;
    if (!facts.known)
        return facts;
    PlayerbotAI const* const botAI = GET_PLAYERBOT_AI(asker);
    facts.inWorld = asker->IsInWorld() && !asker->IsBeingTeleported() &&
                    !(botAI && TestConstraints::JoinHeldUp(botAI->testConstraints));
    if (!facts.inWorld)
        return facts;

    Group const* group = asker->GetGroup();
    facts.ownGroup = purpose->group ? group && group->GetGUID().GetCounter() == purpose->group : !group;
    facts.instanced = asker->GetMap()->Instanceable();
    facts.inTheAir = asker->IsInFlight();
    return facts;
}

// Groups-3 GC11: what a dungeon's ask names, "<dungeon>, as <role>" (no role for an any seat); empty for another
// kind or an unknown dungeon
std::string AskDetail(Request const& request, Planner::WhoEntry const& person)
{
    if (request.kind != Kind::Dungeon)
        return "";
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    DungeonCatalog::Entry const* const entry = catalogue ? catalogue->Find(request.target) : nullptr;
    if (!entry)
        return "";

    size_t const seat = SeatFor(request, OfferedRoles(person), person.level);
    if (seat == request.slots.size())
        return entry->name;
    namespace L = BridgeTexts::Lookups;
    switch (request.slots[seat].role)
    {
        case Role::Tank:
            return entry->name + ", as " + L::GROUP_ROLE_TANK;
        case Role::Healer:
            return entry->name + ", as " + L::GROUP_ROLE_HEALER;
        case Role::Damage:
            return entry->name + ", as " + L::GROUP_ROLE_DAMAGE;
        case Role::Any:
            break;
    }
    return entry->name;
}

// A bot a purpose holds runs no lfg or bg strategy (AiFactory): one that runs either is built again
void BuildHeld(Player* bot)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (botAI && !botAI->HasGameClientMaster() &&
        (botAI->HasStrategy("lfg", BOT_STATE_NON_COMBAT) || botAI->HasStrategy("bg", BOT_STATE_NON_COMBAT)))
        botAI->ResetStrategies();
}
}  // namespace

Tuning AssemblyMgr::TuningNow()
{
    AssemblyConfig const& config = sPlayerbotAIConfig.Assembly;
    Tuning tuning;
    tuning.stepSeconds = {0,
                          config.FriendsSeconds,
                          config.GuildSeconds,
                          config.EarshotSeconds,
                          config.ZoneSeconds,
                          config.CitySeconds,
                          config.ZoneSeconds};
    tuning.friendScore = sPlayerbotAIConfig.Friends.FriendScore;
    tuning.yellRange = sWorld->getFloatConfig(CONFIG_LISTEN_RANGE_YELL);
    tuning.memorySeconds = config.MemorySeconds;
    QuestGroupConfig const& groups = QuestGroupConfigStorage();
    tuning.fit.FitHealer = groups.FitHealer;
    tuning.fit.FitNewClass = groups.FitNewClass;
    tuning.fit.FitSameSpec = groups.FitSameSpec;
    return tuning;
}

void AssemblyMgr::Load()
{
    // Runs in OnBeforeWorldInitialized after GroupPurposeMgr::Load: no query of its own, the purposes hold the requests
    uint32 unreadable = 0;
    for (GroupPurposeRules::Purpose const* purpose : GroupPurposeMgr::Instance().All())
    {
        if (purpose->needs.empty())
            continue;

        Request request;
        request.asker = purpose->asker;
        request.kind = purpose->kind;
        request.target = purpose->target;
        request.deadline = purpose->deadline;
        request.state = purpose->state;
        if (!ParseNeeds(purpose->needs, request) || purpose->step > LAST_STEP || !Live(request))
        {
            // Its purpose ends cancelled at the first pass (the world thread is not known to the thread checks yet)
            ++unreadable;
            _unreadable.push_back(purpose->asker);
            LOG_ERROR("playerbots", "Assembly: the request of {} is unreadable ({} step {}), its purpose ends",
                      purpose->asker, purpose->needs, purpose->step);
            continue;
        }

        request.step = static_cast<Step>(purpose->step);
        _resume.insert(request.asker);
        _desk.Add(request, 0);
    }

    PublishInbox();
    LOG_INFO("server.loading", ">> Loaded {} assembly requests ({} unreadable)", _desk.Size(), unreadable);
}

void AssemblyMgr::Update(uint32 diff)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::Update");
    _pruneElapsed += diff;
    if (_pruneElapsed >= PRUNE_MS)
    {
        _pruneElapsed = 0;
        _memory.Prune(Now());
    }
    if (!_unreadable.empty())
    {
        std::vector<uint32> const unreadable = std::move(_unreadable);
        _unreadable.clear();
        for (uint32 const asker : unreadable)
            GroupPurposeMgr::Instance().End(asker, EndReason::Cancelled);
    }
    // Before the due heap: a counted answer schedules its asker now, so a step every offer answered ends in this pass
    if (_answered.load(std::memory_order_relaxed))
        TakeAnswers(Now());
    if (_goneQueued.load(std::memory_order_relaxed))
        TakeGone(Now(), TuningNow());
    // The bots' own requests (dungeons WD5e-ii): each asks now and has its first step's offers in this pass
    if (_wantsQueued.load(std::memory_order_relaxed))
        TakeWants();

    std::vector<uint32> const due = _desk.Entries() ? _desk.Due(Now()) : std::vector<uint32>();
    if (due.empty())
    {
        if (_inboxChanged)
            PublishInbox();
        return;
    }

    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_TOTAL, "Assembly pass");
    auto const start = std::chrono::steady_clock::now();
    uint32 const now = Now();
    Tuning const tuning = TuningNow();
    for (uint32 const asker : due)
        Process(asker, now, tuning);
    if (_inboxChanged)
        PublishInbox();

    ++_passes;
    _lastPassDue = static_cast<uint32>(due.size());
    _lastPassMicroseconds = static_cast<uint32>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
    if (pmo)
        pmo->finish();
}

std::string AssemblyMgr::Want(Player* asker, WantOrder const& order, int64* refusal)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::Want");
    uint32 const now = Now();
    Tuning const tuning = TuningNow();
    auto const refuse = [asker, &order, refusal](int64 code, std::string const& why)
    {
        if (refusal)
            *refusal = code;
        EventLog::Emit(asker, EventLog::EventType::Assembly, "refused", RowId(order.kind, 0), code);
        LOG_INFO("playerbots", "Assembly: {} refused, {}", asker->GetName(), why);
        return why;
    };

    if (!sRandomPlayerbotMgr.IsRandomBot(asker))
        return refuse(REFUSED_NOT_RANDOM, "not a random bot");

    Request request;
    request.asker = asker->GetGUID().GetCounter();
    PlayerbotAI const* const askerAI = GET_PLAYERBOT_AI(asker);
    request.crew = askerAI ? askerAI->testCrew.load(std::memory_order_relaxed) : 0;  // a test's crew (test-tools-4)
    request.kind = order.kind;
    request.target = order.target;  // before Begin: the memory of failed requests is by kind and target
    request.worth = order.worth;
    request.workMinutes = order.workMinutes;
    request.only = order.only;
    uint32 const search = sPlayerbotAIConfig.Assembly.DeadlineSeconds;
    bool const raid = InWaves(order.kind);
    request.deadline = now + (order.seconds ? order.seconds : raid ? RaidSeconds(search, tuning) : search);
    if (!ParseNeeds(order.needs, request))
        return refuse(REFUSED_INVALID, "unreadable needs");

    // A lone bot's request starts alone: assembly makes the group at its first take (WS12c). A grouped bot asks only
    // through its questing group's Ready purpose, which reopens as the request and which assembly adds to (WS3b); the
    // request is the purpose's asker's, which must be online, and the party stays within one group of five
    GroupPurposeMgr& purposes = GroupPurposeMgr::Instance();
    bool reopens = false;
    if (Group const* group = asker->GetGroup())
    {
        GroupPurposeRules::Purpose const* questing = purposes.ByGroup(group->GetGUID().GetCounter());
        // A company's dungeon is not asked here: its purpose is the person's (DungeonCompanyRules::Transition)
        if (!questing || questing->kind != Kind::Questing || questing->state != State::Ready ||
            !GroupPurposeRules::ReopensAs(questing->kind, order.kind) ||
            !ObjectAccessor::FindConnectedPlayer(PlayerGuid(questing->asker)))
            return refuse(REFUSED_GROUPED, "the bot is in a group: a request starts alone or from a questing group");
        // Dungeons WD26: the asker's needs are its own lone party's; the group's are the roles its members leave open
        if (order.kind == Kind::Dungeon)
            if (std::string const wrong = PartySlots(*group, request); !wrong.empty())
                return refuse(REFUSED_INVALID, wrong);
        if (group->isRaidGroup() || group->GetMembersCount() + request.slots.size() > MAXGROUPSIZE)
            return refuse(REFUSED_INVALID, "the group has no room for the slots");
        request.asker = questing->asker;
        reopens = true;
    }
    request.party = SeatsWith(asker);
    // WPE31: a raid's slots are its catalogue row's, wave after wave; its asker must be able to go itself. `offered`
    // is the planner's matter, as at a dungeon's want
    if (raid)
    {
        std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
        DungeonCatalog::Entry const* const row = catalogue ? catalogue->FindRaid(request.target) : nullptr;
        if (!row)
            return refuse(REFUSED_INVALID, "no such raid in the catalogue");
        DungeonCatalog::RaidRefusal const wrong =
            RaiderRefusal(asker, *row, DungeonCatalog::RaidFactsOf(asker, *row).copy);
        if (wrong != DungeonCatalog::RaidRefusal::None)
            return refuse(REFUSED_INVALID,
                          "the asker cannot go in: " +
                              std::string(DungeonCatalog::RAID_REFUSAL_WORDS[static_cast<size_t>(wrong)]));
        request.raid.seats = DungeonCatalog::RaidSeatsOf(*row);
    }
    switch (raid ? BeginRaid(request, RoleOfMask(DungeonAsk::SpecRoles(asker)), _memory, now, tuning)
                 : Begin(request, _memory, now, tuning))
    {
        case Start::Ok:
            break;
        case Start::Invalid:
            return refuse(REFUSED_INVALID, Validate(request, now));
        case Start::RecentlyFailed:
            return refuse(REFUSED_RECENTLY_FAILED, "recently failed: the asker's memory holds this kind and target");
    }

    GroupPurposeRules::SetOrder set;
    set.kind = request.kind;
    set.map = order.map;
    set.x = order.x;
    set.y = order.y;
    set.z = order.z;
    set.seconds = request.deadline - now;
    set.target = request.target;
    set.needs = FormatNeeds(request);
    set.step = static_cast<uint8>(request.step);
    std::string busy;
    if (!reopens)
        busy = purposes.Set(asker, set);
    else if (!purposes.Reopen(request.asker, set))
        busy = "the questing purpose did not reopen";
    if (!busy.empty())
        return refuse(REFUSED_PURPOSE, busy);

    _desk.Add(request, now);
    Emit(request, "asked", static_cast<uint32>(request.slots.size()),
         AssemblyRules::AskedAmount(set.seconds, AssemblyRules::OpenRoleMask(request.slots)));
    LOG_INFO("playerbots", "Assembly: {} asked {} target {}, {}, {} s{}", asker->GetName(), KindWord(request.kind),
             request.target, set.needs, set.seconds,
             reopens ? " for its questing group, asker " + NameOf(request.asker) : std::string());
    // The first step's offers now, or a hold until the who snapshot lists the asker
    Process(request.asker, now, tuning);
    return "";
}

bool AssemblyMgr::AskSeats(Player* asker, Request request)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::AskSeats");
    uint32 const guid = asker->GetGUID().GetCounter();
    GroupPurposeRules::Purpose const* purpose = GroupPurposeMgr::Instance().ByAsker(guid);
    if (!purpose)
        return false;

    uint32 const now = Now();
    Tuning const tuning = TuningNow();
    uint32 const seconds = sPlayerbotAIConfig.Assembly.DeadlineSeconds;
    PlayerbotAI const* const askerAI = GET_PLAYERBOT_AI(asker);
    request.asker = guid;
    request.crew = askerAI ? askerAI->testCrew.load(std::memory_order_relaxed) : 0;
    request.kind = purpose->kind;
    request.target = purpose->target;
    // The family's deadline: at it the party goes with those it has (GroupPurposeMgr::KeepDungeon)
    request.deadline = std::min(now + seconds, purpose->deadline);
    request.party = SeatsWith(asker);
    if (Begin(request, FailedMemory(), now, tuning) != Start::Ok || !_desk.Add(request, now))
        return false;

    Emit(request, "asked", static_cast<uint32>(request.slots.size()),
         AssemblyRules::AskedAmount(seconds, AssemblyRules::OpenRoleMask(request.slots)));
    LOG_INFO("playerbots", "Assembly: {} asked for its person's company, target {}, {}, {} s", asker->GetName(),
             request.target, FormatNeeds(request), seconds);
    Process(guid, now, tuning);
    return true;
}

void AssemblyMgr::Process(uint32 asker, uint32 now, Tuning const& tuning)
{
    // A loaded Gathering request goes on (or seeks again when a slot is open)
    Request* request = _desk.Find(asker);
    bool const resumes = request && request->state == State::Gathering && _resume.count(asker);
    if (resumes && InWaves(request->kind) && now < request->deadline)
    {
        // A raid's members come from the group and its asker's role from its spec: it waits for its asker's login
        Player* const player = ObjectAccessor::FindConnectedPlayer(PlayerGuid(asker));
        if (!player)
        {
            _desk.Schedule(asker, now + HOLD_SECONDS);
            return;
        }
        if (!RestoreLoadedRaid(*request, player))
        {
            Close(asker, EndReason::Cancelled, Step::None);
            return;
        }
    }
    if (resumes)
    {
        _resume.erase(asker);
        Resume(*request, now, tuning);
        if (!Live(*request))
        {
            Close(asker, request->reason, request->step);
            return;
        }
        if (request->state == State::Assembling)
        {
            GroupPurposeMgr::Instance().Move(asker, State::Assembling);
            SaveStep(*request);
        }
    }

    // The look's hooks: a local class has the member function's access
    struct Hooks
    {
        AssemblyMgr& mgr;
        uint32 now;
        Tuning const& tuning;

        bool Resuming(uint32 who) const { return mgr._resume.count(who) > 0; }
        bool Offer(Request& offering) { return mgr.MakeOffers(offering, now, tuning); }
        // The step's new members join before its offers are withdrawn and the inbox published (WS12c)
        void Taken(Request const& request, std::vector<uint32> const& taken)
        {
            mgr.Join(request.asker, taken, now, tuning);
        }
        void WaveOver(Request const& request) const
        {
            mgr.Emit(request, "wave", static_cast<uint32>(request.step), static_cast<int64>(RaidCrew(request).size()));
            LOG_INFO("playerbots", "Assembly: a wave of {} is over at step {}, {} of {} seats", NameOf(request.asker),
                     StepWord(request.step), RaidCrew(request).size(), request.raid.seats.size);
        }
        void Filled(Request const& request)
        {
            mgr.SaveStep(request);
            mgr.Filled(request);
        }
        void Regroup(Request const& request, std::vector<uint32> const& leave) { mgr.Regroup(request, leave); }
        void Withdraw(uint32 who) { mgr.Withdraw(who); }
        void StepStarted(Request const& started) { mgr.SaveStep(started); }
        void Close(uint32 who, EndReason reason, Step step) { mgr.Close(who, reason, step); }
        std::vector<uint32> Present(Request const& gathering) { return mgr.AtMeetingPlace(gathering); }
        void Ready(uint32 who) { mgr.Ready(who); }
        void HandOver(uint32 who) { mgr.HandOver(who); }
    } hooks{*this, now, tuning};
    LookAt(_desk, asker, now, tuning, HOLD_SECONDS, hooks);
}

bool AssemblyMgr::MakeOffers(Request& request, uint32 now, Tuning const& tuning)
{
    std::shared_ptr<Planner::WhoSnapshot const> const who = Planner::Who();
    Planner::WhoEntry const* asker = who ? who->Find(request.asker) : nullptr;
    if (!asker)
        return false;

    // A loaded request starts its current step again (offers are not saved)
    if (_resume.count(request.asker))
    {
        if (InWaves(request.kind))
        {
            Player* const player = ObjectAccessor::FindConnectedPlayer(PlayerGuid(request.asker));
            // Without its row there are no seats: it holds until its deadline ends it (the start logs a row left out)
            if (!player || !RestoreLoadedRaid(request, player))
                return false;
        }
        _resume.erase(request.asker);
        Resume(request, now, tuning);
        SaveStep(request);
    }

    std::shared_ptr<GroupPurposeMgr::View const> const purposes = GroupPurposeMgr::Instance().CurrentView();
    // The who entry may be a refresh old, so the bot itself is looked at: its purpose on the view now (the world tick
    // runs between map updates, so its group may be read). A questing group that plays holds nobody (WS20a)
    auto const held = [&purposes](Planner::WhoEntry const& entry)
    {
        Player* bot = ObjectAccessor::FindConnectedPlayer(PlayerGuid(entry.guid));
        if (!bot)
            return HeldAtOffer(std::nullopt);
        std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::PurposeIn(*purposes, bot);
        return HeldAtOffer(purpose && PurposeHolds(purpose->kind, purpose->state));
    };
    // GR19a: a person's acquaintance score with the asker (the world thread's store)
    auto const knows = [&request](uint32 guid) { return FriendMgr::Knows(request.asker, guid); };

    // PX2d: the city step's who list is read before the walk, once per step so the way does not change under the
    // asker. With no capital worth it the step is passed over: no offers from where the asker stands
    if (request.step == Step::City)
    {
        if (!request.cities)
        {
            request.cities =
                CitiesWorth(request, *asker, *who, CitySpotsOf(static_cast<TeamId>(asker->team)), held, knows, tuning);
            _cities[request.asker] = *request.cities;
            // Published before the asker plans again, so its planner reads this step's capitals
            PublishInbox();
            if (Player* player = ObjectAccessor::FindConnectedPlayer(PlayerGuid(request.asker)))
                if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(player))
                    Planner::SituationChanged(botAI, Planner::Asker::Assembly);
        }
        // The city's offers wait for the asker in such a capital: the look holds the request, and the step's time
        // starts then
        if (*request.cities && !AtCapital(*asker, *request.cities))
            return false;
    }

    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_TOTAL, "Assembly offers");
    std::shared_ptr<FriendRules::FriendView const> const friends = Friends::View();
    std::vector<Offer> offers;
    if (request.step != Step::City || *request.cities)
        offers = Candidates(request, *asker, *who, friends->Of(request.asker), held, knows, tuning);

    GroupPurposeRules::Purpose const* purpose = GroupPurposeMgr::Instance().ByAsker(request.asker);
    OfferNote note;
    note.asker = request.asker;
    note.serial = request.serial;
    note.kind = request.kind;
    note.target = request.target;
    note.ends = request.stepEnds;
    note.step = request.step;
    note.worth = request.worth;
    note.workMinutes = request.workMinutes;
    note.crew = request.crew;
    for (AssemblyRules::Slot const& slot : request.slots)
        if (!slot.member)
            note.open.push_back(slot);
    if (purpose)
    {
        note.map = purpose->map;
        note.x = purpose->x;
        note.y = purpose->y;
        note.z = purpose->z;
    }

    // WPE31: a raid's offer goes only to bots its entrance would take with the asker's save
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue =
        InWaves(request.kind) ? DungeonCatalog::Current() : nullptr;
    DungeonCatalog::Entry const* const raid = catalogue ? catalogue->FindRaid(request.target) : nullptr;
    Player* const raidAsker = raid ? ObjectAccessor::FindConnectedPlayer(PlayerGuid(request.asker)) : nullptr;
    uint32 const leaderCopy = raidAsker ? DungeonCatalog::RaidFactsOf(raidAsker, *raid).copy : 0;
    auto const mayRaid = [raid, leaderCopy](uint32 guid)
    {
        Player* const bot = ObjectAccessor::FindConnectedPlayer(PlayerGuid(guid));
        return bot && RaiderRefusal(bot, *raid, leaderCopy) == DungeonCatalog::RaidRefusal::None;
    };

    uint32 made = 0;
    std::vector<uint32> persons;
    std::vector<uint32>& offeredTo = _offeredBy[request.asker];
    for (Offer const& offer : offers)
    {
        if ((raid && !mayRaid(offer.guid)) || !RecordOffer(request, offer))
            continue;
        // A person's offer is the request's record only (Request::persons): no planner reads an inbox for a person
        if (offer.person)
        {
            persons.push_back(offer.guid);
            continue;
        }
        _inbox[offer.guid].push_back(note);
        offeredTo.push_back(offer.guid);
        ++made;
    }
    // Groups-2 GR19b: the asker asks each person (starter `ask`): a whisper, at the earshot step a yell, at the guild
    // step one guild line for all of them; the request waits for a yes at its last step (PersonsAsked)
    if (!persons.empty())
    {
        PersonsAsked(request, now, tuning);
        Player* askerPlayer = ObjectAccessor::FindConnectedPlayer(PlayerGuid(request.asker));
        for (uint32 const guid : persons)
        {
            auto const entry = std::find_if(who->persons.begin(), who->persons.end(),
                                            [guid](Planner::WhoEntry const& person) { return person.guid == guid; });
            std::string const detail = entry != who->persons.end() ? AskDetail(request, *entry) : "";
            LOG_INFO("playerbots", "Assembly: {} asks {} to join ({})", NameOf(request.asker), NameOf(guid),
                     detail.empty() ? std::string("no detail") : detail);
            Player* personPlayer = ObjectAccessor::FindConnectedPlayer(PlayerGuid(guid));
            StarterRules::Scope const where = request.step == Step::Guild     ? StarterRules::Scope::Guild
                                              : request.step == Step::Earshot ? StarterRules::Scope::Yell
                                                                              : StarterRules::Scope::Whisper;
            if (where == StarterRules::Scope::Guild)
            {
                // Queued for one person only: the line is heard by the whole guild
                if (request.guildAsked || !askerPlayer || !personPlayer)
                    continue;
                request.guildAsked = true;
            }
            StarterMgr::Instance().OnAsk(askerPlayer, personPlayer, where, detail);
        }
    }
    OffersMade(request);
    if (made)
        _inboxChanged = true;
    else if (offeredTo.empty())
        _offeredBy.erase(request.asker);
    ++_steps;
    _offers += made;
    if (pmo)
        pmo->finish();

    Emit(request, "step", static_cast<uint32>(request.step), made);
    WorldLogFormat::Alternatives asked;
    if (!persons.empty())
        asked.Add({"persons", static_cast<float>(persons.size())});
    // Dungeons-4 WJ30: at the last call, the bots of the scarcest open role (below Tuning::scarceBots it opened)
    if (request.step == Step::Who)
        asked.Add({"scarce", static_cast<float>(ScarceCount(request, *asker, *who))});
    WorldLog::Decision(request.asker, WorldLogFormat::DecisionKind::Assemble, StepWord(request.step),
                       KindWord(request.kind), static_cast<float>(made), asked, request.serial);
    LOG_DEBUG("playerbots", "Assembly: {} step {} offered to {} bots", NameOf(request.asker), StepWord(request.step),
              made);
    return true;
}

void AssemblyMgr::HandOverOpen(uint32 asker)
{
    if (Request* request = _desk.Find(asker))
        request->state = State::Ready;
    HandOver(asker);
}

void AssemblyMgr::Close(uint32 asker, EndReason reason, Step step)
{
    // Groups-3 GC10: the dungeon a company's person named is kept with the seats nobody took, or a member late for the
    // meeting place
    if (CountsAsFailed(reason) && GroupPurposeMgr::Instance().KeepDungeon(asker))
        return;

    Withdraw(asker);
    _resume.erase(asker);
    // The purpose's end comes back as OnPurposeEnded; without a purpose the request still ends there
    if (!GroupPurposeMgr::Instance().End(asker, reason, static_cast<uint8>(step)))
        OnPurposeEnded(asker, reason, static_cast<uint8>(step));
}

void AssemblyMgr::OnPurposeEnded(uint32 asker, EndReason reason, uint8 step, uint32 neverIn)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::OnPurposeEnded");
    if (!_desk.Find(asker))
    {
        if (neverIn)
        {
            _memory.Remember(asker, Kind::Dungeon, neverIn, Now(), TuningNow());
            _inboxChanged = true;
        }
        return;
    }

    Withdraw(asker);
    _resume.erase(asker);
    _cities.erase(asker);
    std::optional<Request> const ended = _desk.Finish(asker, reason, step, _memory, Now(), TuningNow());
    if (!ended)
        return;
    // A dungeon or elite request's end may be remembered: the published blocks follow (dungeons WD5e-ii, groups and
    // guilds WS20b)
    if (ended->kind == Kind::Dungeon || ended->kind == Kind::EliteQuest)
        _inboxChanged = true;

    Emit(*ended, "end", static_cast<uint32>(ended->step), GroupPurposeRules::EndCode(reason, step));
    LOG_INFO("playerbots", "Assembly: the request of {} ended {} (step {})", NameOf(asker), EndWord(reason),
             StepWord(ended->step));
}

void AssemblyMgr::HandOver(uint32 asker)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::HandOver");
    Withdraw(asker);
    _resume.erase(asker);
    _cities.erase(asker);
    std::optional<Request> const handed = _desk.HandOver(asker);
    if (!handed)
        return;

    // The purpose goes on as its kind's owner's, with the owner's deadline: a dungeon's the run's (dungeons WD5c), an
    // elite party's none as a questing group (WS3b); no needs, so a restart loads no request for it
    bool const dungeon = handed->kind == Kind::Dungeon;
    GroupPurposeMgr& purposes = GroupPurposeMgr::Instance();
    if (!purposes.HandOver(asker,
                           GroupPurposeRules::RunSeconds(handed->kind, sPlayerbotAIConfig.Assembly.DungeonRunSeconds)))
        LOG_ERROR("playerbots", "Assembly: the purpose of {} refused the hand-over", NameOf(asker));

    // WD.11: a dungeon party's tank leads from Ready on (an asker that tanks has no tank slot and leads already). The
    // purpose stays the asker's
    std::string lead = NameOf(asker);
    GroupPurposeRules::Purpose const* purpose = purposes.ByAsker(asker);
    Group* group = purpose && purpose->group ? sGroupMgr->GetGroupByGUID(purpose->group) : nullptr;
    auto const tankSlot = std::find_if(handed->slots.begin(), handed->slots.end(),
                                       [](Slot const& slot) { return slot.role == Role::Tank && slot.member; });
    // Groups-3 GC9 (GC.4): a person in the group leads, never the tank
    bool const personLeads = group && CompanyRules::FirstPerson(GroupPurposeMgr::RosterOf(group));
    if (dungeon && group && !personLeads && tankSlot != handed->slots.end())
    {
        ObjectGuid const tank = PlayerGuid(tankSlot->member);
        // ChangeLeader refuses an offline member and sends no update itself
        if (group->IsMember(tank) && group->GetLeaderGUID() != tank && ObjectAccessor::FindConnectedPlayer(tank))
        {
            group->ChangeLeader(tank);
            group->SendUpdate();
        }
    }
    if (group)
        lead = NameOf(group->GetLeaderGUID().GetCounter());

    Emit(*handed, "end", 0, HANDED_OVER_CODE);
    LOG_INFO("playerbots",
             "Assembly: the request of {} handed its {} purpose over at ready (group {}, now {}, led by {})",
             NameOf(asker), KindWord(handed->kind), purpose ? purpose->group : 0,
             purpose ? KindWord(purpose->kind) : std::string_view("none"), lead);
}

void AssemblyMgr::SaveStep(Request const& request) const
{
    GroupPurposeMgr::Instance().SetNeeds(request.asker, FormatNeeds(request), static_cast<uint8>(request.step));

    // A city step sends the asker to a capital: it plans again now (the planner's state key has no room for the step)
    if (request.state != State::Assembling || request.step != Step::City)
        return;
    if (Player* asker = ObjectAccessor::FindConnectedPlayer(PlayerGuid(request.asker)))
        if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(asker))
            Planner::SituationChanged(botAI, Planner::Asker::Assembly);
}

void AssemblyMgr::Withdraw(uint32 asker)
{
    auto const it = _offeredBy.find(asker);
    if (it == _offeredBy.end())
        return;

    for (uint32 const bot : it->second)
    {
        auto const box = _inbox.find(bot);
        if (box == _inbox.end())
            continue;
        std::vector<OfferNote>& notes = box->second;
        notes.erase(
            std::remove_if(notes.begin(), notes.end(), [asker](OfferNote const& note) { return note.asker == asker; }),
            notes.end());
        if (notes.empty())
            _inbox.erase(box);
    }

    _offeredBy.erase(it);
    _inboxChanged = true;
}

void AssemblyMgr::SetCrew(uint32 asker, uint32 crew)
{
    Request* request = _desk.Find(asker);
    if (!request || request->crew == crew)
        return;
    request->crew = crew;
    auto const it = _offeredBy.find(asker);
    if (it == _offeredBy.end())
        return;
    for (uint32 const bot : it->second)
    {
        auto const box = _inbox.find(bot);
        if (box == _inbox.end())
            continue;
        for (OfferNote& note : box->second)
            if (note.asker == asker)
                note.crew = crew;
    }
    _inboxChanged = true;
}

void AssemblyMgr::PushAnswer(uint32 asker, AssemblyRules::Answer const& answer)
{
    std::lock_guard<std::mutex> const lock(_answersLock);
    _answers.emplace_back(asker, answer);
    _answered.store(true, std::memory_order_relaxed);
}

void AssemblyMgr::PushWant(QueuedWant want)
{
    std::lock_guard<std::mutex> const lock(_answersLock);
    _wants.push_back(std::move(want));
    _wantsQueued.store(true, std::memory_order_relaxed);
}

void AssemblyMgr::TakeWants()
{
    {
        std::lock_guard<std::mutex> const lock(_answersLock);
        _takingWants.swap(_wants);
        _wantsQueued.store(false, std::memory_order_relaxed);
    }

    for (QueuedWant const& want : _takingWants)
    {
        // A bot that logged out since it asked (or is no bot now) writes no row: its status ends with its session
        ++_wantsTaken;
        Player* asker = ObjectAccessor::FindConnectedPlayer(PlayerGuid(want.asker));
        if (!asker || !asker->IsInWorld() || !GET_PLAYERBOT_AI(asker))
        {
            ++_wantsOffline;
            continue;
        }
        Ask(asker, want);
    }
    _takingWants.clear();
}

std::string AssemblyMgr::Ask(Player* asker, QueuedWant const& want)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::Ask");
    int64 code = 0;
    bool const dungeon = want.order.kind == Kind::Dungeon;
    std::string const refused = Want(asker, want.order, &code);

    if (!dungeon)
        return refused;

    bool const asked = refused.empty();
    std::string_view const reason = asked ? std::string_view(want.reason) : std::string_view(RefusalWord(code));
    WorldLogFormat::Alternatives const alternatives = {
        {"dungeon", static_cast<float>(want.order.target)}, {"quests", want.quests}, {"minutes", want.minutes}};
    WorldLog::Decision(asker, WorldLogFormat::DecisionKind::Dungeon, asked ? "want" : "refused", reason, want.worth,
                       alternatives, want.order.target);
    return refused;
}

void AssemblyMgr::TakeAnswers(uint32 now)
{
    {
        std::lock_guard<std::mutex> const lock(_answersLock);
        _taking.swap(_answers);
        _answered.store(false, std::memory_order_relaxed);
    }

    for (auto const& [asker, answer] : _taking)
    {
        // An answer to a step that is over, of a request that ended, a second or a late one changes nothing
        Request* request = _desk.Find(asker);
        if (!request || Receive(*request, answer, now) != Heard::Counted)
        {
            ++_answersIgnored;
            continue;
        }

        ++_answersCounted;
        // The step may end early now (every offer answered, or takes fill every slot): looked at in this pass
        _desk.Schedule(asker, now);
    }
    _taking.clear();
}

void AssemblyMgr::Join(uint32 askerGuid, std::vector<uint32> const& taken, uint32 now, Tuning const& tuning)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::Join");
    Request* request = _desk.Find(askerGuid);
    if (!request)
        return;

    GroupPurposeMgr& purposes = GroupPurposeMgr::Instance();
    Player* asker = ObjectAccessor::FindConnectedPlayer(PlayerGuid(askerGuid));
    LeadFacts const lead = LeadFactsOf(asker, purposes.ByAsker(askerGuid));
    Group* group = asker ? asker->GetGroup() : nullptr;
    Group* made = nullptr;
    size_t waiting = 0;
    std::vector<Player*> joined;
    bool const raid = InWaves(request->kind);
    for (uint32 const guid : taken)
    {
        Player* bot = ObjectAccessor::FindConnectedPlayer(PlayerGuid(guid));
        auto const seat = std::find_if(request->slots.begin(), request->slots.end(),
                                       [guid](Slot const& slot) { return slot.member == guid; });
        if (seat == request->slots.end())
            continue;
        TakerFacts const taker = TakerFactsOf(asker, bot);
        bool const first = !seat->joinUntil;
        JoinLook const look = LookAtJoin(*seat, lead, taker, now);
        if (look.step == JoinStep::Wait)
        {
            ++waiting;
            if (first)
            {
                std::string_view const whose = LeadAnswer(lead, false).why.empty() ? "taker" : "asker";
                WorldLog::Decision(askerGuid, WorldLogFormat::DecisionKind::Assemble, "join_waits", whose, 0.0f, {},
                                   guid);
                LOG_INFO("playerbots", "Assembly: {} waits to join the group of {}, {}", NameOf(guid),
                         NameOf(askerGuid), look.why);
            }
            continue;
        }

        std::string_view wrong = look.why;
        // Nobody is in the way now: only here may a bot leave its group for this one. A grouped bot that passed plays
        // in a questing group: it leaves it first (WS20a2)
        if (wrong.empty() && bot->GetGroup() && !LeaveForOffer(bot))
            wrong = "it could not leave its group";
        // The group is made with the first taker that can join: no master, no summon, no invitation
        if (wrong.empty() && !group)
        {
            made = new Group;
            if (made->Create(asker))
            {
                sGroupMgr->AddGroup(made);
                group = made;
            }
            else
            {
                delete made;
                made = nullptr;
                wrong = "the group could not be made";
            }
        }
        if (wrong.empty())
        {
            // Groups-3 GC10: a company its person filled meanwhile takes no sixth into its dungeon
            GroupPurposeRules::Purpose const* const purpose = purposes.ByAsker(askerGuid);
            bool const full = group->GetMembersCount() >= MAXGROUPSIZE;
            if (full && purpose && DungeonCompanyRules::SeeksSeats(*purpose))
                wrong = "the company is full";
            // A raid only from the sixth member
            else if (full && !group->isRaidGroup())
                group->ConvertToRaid();
            // WPE31: a raider's seat is stored as its role in the group, where a restart reads it (RestoreLoadedRaid)
            if (wrong.empty() && !group->AddMember(bot, raid ? RoleBit(seat->role) : 0))
                wrong = "the group refused the member";
        }
        if (wrong.empty())
        {
            joined.push_back(bot);
            ++_joins;
            // WS17d: the fit it was seated with, as an alternative of the row (WS.51)
            WorldLogFormat::Alternatives const fit{{"fit", static_cast<float>(seat->memberFit)}};
            WorldLog::Decision(askerGuid, WorldLogFormat::DecisionKind::Assemble, "seat", KindWord(request->kind),
                               static_cast<float>(seat->memberFit), fit, guid);
            LOG_INFO("playerbots", "Assembly: {} joined the group of {} ({})", bot->GetName(), NameOf(askerGuid),
                     group->GetGUID().GetCounter());
            continue;
        }

        // Its slot is sought again and the bot is not offered this request again; never a member out of the group
        ++_joinsFailed;
        LOG_INFO("playerbots", "Assembly: {} could not join the group of {}, {}", NameOf(guid), NameOf(askerGuid),
                 wrong);
        if (raid)
            LoseRaider(*request, guid, now, tuning);
        else
            Lose(*request, guid, now, tuning);
    }

    // Every one of them waits: nothing to save, the next look comes in a second
    if (waiting && waiting == taken.size())
        return;

    if (made && joined.empty())
    {
        // Only the asker in it: the group goes again (it has no purpose yet, so its disband ends nothing)
        made->Disband(true);
        made = nullptr;
    }
    // The members are saved with the needs: after every join, also the one that fills the party. The group is the
    // purpose's before anything can end it, so the purpose's end releases its members
    bool const attached = made && purposes.AttachGroup(askerGuid, made->GetGUID().GetCounter(), FormatNeeds(*request),
                                                       static_cast<uint8>(request->step));
    if (!Live(*request))
    {
        Close(askerGuid, request->reason, request->step);
        return;
    }
    if (!attached)
        SaveStep(*request);
    if (made)
        BuildHeld(asker);
    for (Player* bot : joined)
        BuildHeld(bot);

    if (request->state == State::Gathering && !AnyJoining(*request))
        Filled(*request);
}

void AssemblyMgr::Filled(Request const& request)
{
    // Every slot has its member; the purpose moves to Gathering with the way to the meeting place (WS12d)
    size_t const members = InWaves(request.kind) ? RaidCrew(request).size() - 1 : request.slots.size();
    Emit(request, "filled", static_cast<uint32>(request.step), static_cast<int64>(members));
    LOG_INFO("playerbots", "Assembly: the request of {} is filled at step {} ({} members)", NameOf(request.asker),
             StepWord(request.step), members);
    // The members' goal is now the way there; the look comes every GATHER_LOOK_SECONDS (LookAt schedules it)
    GroupPurposeMgr::Instance().Move(request.asker, State::Gathering);
}

bool AssemblyMgr::RestoreLoadedRaid(Request& request, Player* asker)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::RestoreLoadedRaid");
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    DungeonCatalog::Entry const* const row = catalogue ? catalogue->FindRaid(request.target) : nullptr;
    if (!row)
        return false;

    std::vector<RaidMember> members = {{request.asker, RoleOfMask(DungeonAsk::SpecRoles(asker))}};
    if (Group const* group = asker->GetGroup())
        for (Group::MemberSlot const& slot : group->GetMemberSlots())
            if (slot.guid != asker->GetGUID())
                members.push_back({slot.guid.GetCounter(), RoleOfMask(slot.roles)});
    RestoreRaid(request, DungeonCatalog::RaidSeatsOf(*row), members);
    LOG_INFO("playerbots", "Assembly: the raid of {} goes on after a restart with {} of {} seats", asker->GetName(),
             RaidCrew(request).size(), request.raid.seats.size);
    return true;
}

SeatTake AssemblyMgr::TakeSeat(Player* askerPlayer, Player* person)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::TakeSeat");
    if (!askerPlayer || !person)
        return SeatTake::NoOffer;

    uint32 const now = Now();
    uint32 const askerGuid = askerPlayer->GetGUID().GetCounter();
    uint32 const guid = person->GetGUID().GetCounter();
    SeatTake result = SeatTake::NoOffer;
    if (Request* request = _desk.Find(askerGuid))
    {
        Answer take;
        take.guid = guid;
        take.serial = request->serial;
        take.take = true;
        take.classId = person->getClass();
        take.level = static_cast<uint8>(person->GetLevel());
        // The roles its talents fill, as its offer read them (0: its class's)
        if (std::shared_ptr<Planner::WhoSnapshot const> const who = Planner::Who())
            for (Planner::WhoEntry const& entry : who->persons)
                if (entry.guid == guid)
                    take.roles = entry.roles;
        result = AssemblyRules::TakeSeat(*request, take, now);
        if (result == SeatTake::Seated)
        {
            // At once, by the person's own yes: no invitation round; a failed join loses it (never offered again)
            Join(askerGuid, {guid}, now, TuningNow());
            Group const* group = person->GetGroup();
            if (!group || !group->IsMember(askerPlayer->GetGUID()))
                result = SeatTake::NoOffer;
            if (_desk.Find(askerGuid))
                _desk.Schedule(askerGuid, now);
        }
    }

    WorldLog::Decision(askerGuid, WorldLogFormat::DecisionKind::Assemble, "take_seat", SeatWord(result), 0.0f, {},
                       guid);
    LOG_INFO("playerbots", "Assembly: {} takes the seat {} offered: {}", person->GetName(), askerPlayer->GetName(),
             SeatWord(result));
    return result;
}

void AssemblyMgr::PushCannotCome(uint32 asker, uint32 guid)
{
    std::lock_guard<std::mutex> const lock(_answersLock);
    _gone.push_back({asker, guid, true});
    _goneQueued.store(true, std::memory_order_relaxed);
}

void AssemblyMgr::PushLeft(uint32 asker, uint32 guid)
{
    std::lock_guard<std::mutex> const lock(_answersLock);
    _gone.push_back({asker, guid, false});
    _goneQueued.store(true, std::memory_order_relaxed);
}

void AssemblyMgr::TakeGone(uint32 now, Tuning const& tuning)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::TakeGone");
    {
        std::lock_guard<std::mutex> const lock(_answersLock);
        _takingGone.swap(_gone);
        _goneQueued.store(false, std::memory_order_relaxed);
    }

    GroupPurposeMgr& purposes = GroupPurposeMgr::Instance();
    for (Gone const& gone : _takingGone)
    {
        if (!_desk.Find(gone.asker))
            continue;
        if (gone.guid != gone.asker)
        {
            LoseMember(gone.asker, gone.guid, gone.cannotCome, now, tuning);
            continue;
        }

        // The asker: its own way there refused, or it left its purpose's group while the group lives (a group that
        // is gone ended the purpose already; a detached one is no longer the purpose's)
        GroupPurposeRules::Purpose const* purpose = purposes.ByAsker(gone.asker);
        Group const* group = purpose && purpose->group ? sGroupMgr->GetGroupByGUID(purpose->group) : nullptr;
        if (gone.cannotCome || (group && !group->IsMember(PlayerGuid(gone.asker))))
        {
            LOG_INFO("playerbots", "Assembly: {} {}: its request ends", NameOf(gone.asker),
                     gone.cannotCome ? "cannot come to its own meeting place" : "left its party");
            // Groups-3 GC10: the dungeon a person named is the company's, not this bot's
            if (!purposes.KeepDungeon(gone.asker))
                Close(gone.asker, EndReason::Cancelled, Step::None);
        }
    }
    _takingGone.clear();
}

void AssemblyMgr::TakeOut(uint32 askerGuid, uint32 guid, char const* cause)
{
    GroupPurposeMgr& purposes = GroupPurposeMgr::Instance();
    GroupPurposeRules::Purpose const* purpose = purposes.ByAsker(askerGuid);
    uint32 const groupId = purpose ? purpose->group : 0;
    ObjectGuid const member = PlayerGuid(guid);
    // The row while the bot still has its group, on its map when online
    if (Player* bot = ObjectAccessor::FindConnectedPlayer(member))
        EventLog::Emit(bot, EventLog::EventType::GroupLeave, cause, groupId);
    else
        EventLog::EmitAt(guid, WorldLogFormat::Place{}, EventLog::EventType::GroupLeave, cause, groupId);
    Group* group = groupId ? sGroupMgr->GetGroupByGUID(groupId) : nullptr;
    if (group && group->IsMember(member))
    {
        // The core disbands a group of two with its member, which would end the purpose: it goes on alone first,
        // and its next take makes a new group. The removal's hooks only queue
        if (group->GetMembersCount() <= 2)
            purposes.DetachGroup(askerGuid);
        group->RemoveMember(member);
    }
}

void AssemblyMgr::Regroup(Request const& request, std::vector<uint32> const& leave)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::Regroup");
    for (uint32 const guid : leave)
        TakeOut(request.asker, guid, "left_out");
    LOG_INFO("playerbots", "Assembly: the raid of {} leaves {} late members out, {} there, now {}",
             NameOf(request.asker), leave.size(), RaidCrew(request).size(), StateWord(request.state));
    if (request.state == State::Assembling)
        GroupPurposeMgr::Instance().Move(request.asker, State::Assembling);
    SaveStep(request);
}

bool AssemblyMgr::LoseMember(uint32 askerGuid, uint32 guid, bool cannotCome, uint32 now, Tuning const& tuning)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::LoseMember");
    Request* request = _desk.Find(askerGuid);
    uint32 const serial = request ? request->serial : 0;
    if (!request ||
        !(InWaves(request->kind) ? LoseRaider(*request, guid, now, tuning) : Lose(*request, guid, now, tuning)))
        return false;

    if (cannotCome)
    {
        ++_cannotCome;
        TakeOut(askerGuid, guid, "cannot_come");
    }
    else
        ++_left;
    LOG_INFO("playerbots", "Assembly: {} {} the party of {}, its slot is sought again", NameOf(guid),
             cannotCome ? "cannot come to" : "left", NameOf(askerGuid));

    request = _desk.Find(askerGuid);
    if (!request)
        return true;
    if (!Live(*request))
    {
        Close(askerGuid, request->reason, request->step);
        return true;
    }
    // A new round from the first step, its offers in this look (an old step's still out go first). A raid's running
    // wave or gathering goes on where the member was of an earlier wave (LoseRaider)
    if (request->serial != serial)
    {
        Withdraw(askerGuid);
        GroupPurposeMgr::Instance().Move(askerGuid, State::Assembling);
    }
    SaveStep(*request);
    Process(askerGuid, now, tuning);
    return true;
}

std::vector<uint32> AssemblyMgr::AtMeetingPlace(Request const& request)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::AtMeetingPlace");
    std::vector<uint32> present;
    GroupPurposeMgr& purposes = GroupPurposeMgr::Instance();
    GroupPurposeRules::Purpose const* purpose = purposes.ByAsker(request.asker);
    if (!purpose)
        return present;
    // The purpose follows the request: a loaded one that filled its slots in its resumed step moves here
    if (purpose->state == State::Assembling)
    {
        purposes.Move(request.asker, State::Gathering);
        purpose = purposes.ByAsker(request.asker);
        if (!purpose)
            return present;
    }

    std::vector<uint32> party = {request.asker};
    if (InWaves(request.kind))
    {
        // A raid's slots hold a part of it only
        for (RaidMember const& member : RaidCrew(request))
            if (member.guid != request.asker)
                party.push_back(member.guid);
    }
    else
        for (AssemblyRules::Slot const& slot : request.slots)
            if (slot.member)
                party.push_back(slot.member);
    _gatherYards.clear();
    for (uint32 const guid : party)
    {
        Player* bot = ObjectAccessor::FindConnectedPlayer(PlayerGuid(guid));
        if (!bot || !bot->IsInWorld())
            continue;
        // Groups-3 GC11: a seated person is not waited for here: it is expected at the entrance
        if (IsPersonPlayer(bot))
        {
            present.push_back(guid);
            continue;
        }
        if (!bot->IsAlive() || bot->GetMapId() != purpose->map)
            continue;

        float const dx = bot->GetPositionX() - purpose->x;
        float const dy = bot->GetPositionY() - purpose->y;
        float const dz = bot->GetPositionZ() - purpose->z;
        if (!AtMeeting(dx, dy, dz))
            continue;
        present.push_back(guid);
        _gatherYards += Acore::StringFormat("{}{} {:.1f} yd", _gatherYards.empty() ? "" : ", ", bot->GetName(),
                                            std::sqrt(dx * dx + dy * dy + dz * dz));
    }
    return present;
}

void AssemblyMgr::Ready(uint32 asker)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::Ready");
    ++_readies;
    // The exit's evidence: every member's yards from the meeting place, all within MEET_YARDS
    LOG_INFO("playerbots", "Assembly: the party of {} is at the meeting place (within {:.0f} yd): {}", NameOf(asker),
             MEET_YARDS, _gatherYards);
    GroupPurposeMgr& purposes = GroupPurposeMgr::Instance();
    // Ready through a step's end (LookAt's Advance) finds the purpose still assembling: it gathers first
    GroupPurposeRules::Purpose const* purpose = purposes.ByAsker(asker);
    if (purpose && purpose->state == State::Assembling)
        purposes.Move(asker, State::Gathering);
    purposes.Move(asker, State::Ready);
}

void AssemblyMgr::PublishInbox()
{
    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_TOTAL, "Assembly inbox");
    auto inbox = std::make_shared<Inbox>();
    inbox->byBot = _inbox;
    inbox->cities = _cities;
    inbox->sequence = ++_inboxSequence;
    _memory.ForEach(Kind::Dungeon, Now(), [&inbox](uint32 asker, uint32 target, uint32 until)
                    { inbox->dungeonBlocks.emplace((static_cast<uint64>(asker) << 32) | target, until); });
    _memory.ForEach(Kind::EliteQuest, Now(), [&inbox](uint32 asker, uint32 quest, uint32 until)
                    { inbox->eliteBlocks[asker].emplace_back(quest, until); });
    inboxSlot.Publish(std::move(inbox));
    _generation.fetch_add(1, std::memory_order_release);
    _inboxChanged = false;
    if (pmo)
        pmo->finish();
}

std::shared_ptr<AssemblyMgr::Inbox const> AssemblyMgr::CurrentInbox() const
{
    static std::shared_ptr<Inbox const> const empty = std::make_shared<Inbox const>();
    std::shared_ptr<Inbox const> inbox = inboxSlot.Current();
    return inbox ? inbox : empty;
}

void AssemblyMgr::Emit(Request const& request, char const* source, uint32 id, int64 amount) const
{
    // The asker's row: on its map when online, else without a place; the request's kind above the id
    uint32 const rowId = RowId(request.kind, id);
    if (Player* asker = ObjectAccessor::FindConnectedPlayer(PlayerGuid(request.asker)))
    {
        EventLog::Emit(asker, EventLog::EventType::Assembly, source, rowId, amount);
        return;
    }

    EventLog::EmitAt(request.asker, WorldLogFormat::Place{}, EventLog::EventType::Assembly, source, rowId, amount);
}

bool AssemblyMgr::Holds() const
{
    if (!_desk.Holds())
        return false;

    GroupPurposeMgr const& purposes = GroupPurposeMgr::Instance();
    for (GroupPurposeRules::Purpose const* purpose : purposes.All())
        if (!purpose->needs.empty() && !_desk.Find(purpose->asker))
            return false;
    for (Request const* request : _desk.All())
    {
        GroupPurposeRules::Purpose const* purpose = purposes.ByAsker(request->asker);
        if (!purpose || purpose->needs.empty())
            return false;
    }

    return true;
}

bool AssemblyMgr::HandleWantCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::HandleWantCommand");
    auto const [name, rest] = SplitName(args);
    Player* bot = name.empty() ? nullptr : ObjectAccessor::FindPlayerByName(name);
    if (!bot || !GET_PLAYERBOT_AI(bot))
    {
        handler->SendErrorMessage("ASSEMBLY want {}: refused, not an online bot", name);
        return false;
    }

    WantOrder order;
    std::string const wrong = ParseWant(rest, order);
    if (!wrong.empty())
    {
        handler->SendErrorMessage("ASSEMBLY want {}: refused, {}", bot->GetName(), wrong);
        return false;
    }

    AssemblyMgr& mgr = Instance();
    std::string const refused = mgr.Want(bot, order);
    if (!refused.empty())
    {
        handler->SendErrorMessage("ASSEMBLY want {}: refused, {}", bot->GetName(), refused);
        return false;
    }

    // Every step empty ends the request at once
    Request const* request = mgr._desk.Find(bot->GetGUID().GetCounter());
    if (!request)
        handler->PSendSysMessage("ASSEMBLY want {}: asked, {}, ended at once (no step had a candidate)", bot->GetName(),
                                 order.needs);
    else
        handler->PSendSysMessage("ASSEMBLY want {}: asked, {}, step {} serial {}, {} offers, deadline in {}s",
                                 bot->GetName(), FormatNeeds(*request), StepWord(request->step), request->serial,
                                 request->offered.size(), request->deadline - Now());
    return true;
}

bool AssemblyMgr::HandleListCommand(ChatHandler* handler, char const* /*args*/)
{
    PLAYERBOT_CHECK_WORLD_THREAD("AssemblyMgr::HandleListCommand");
    AssemblyMgr const& mgr = Instance();
    uint32 const now = Now();
    for (Request const* request : mgr._desk.All())
    {
        bool const hold = mgr._resume.count(request->asker) || !request->offersMade;
        handler->PSendSysMessage(
            "ASSEMBLY {}: {} target {} state {} step {} serial {} offers {} step left {}s deadline left {}s slots "
            "{}{}{}",
            NameOf(request->asker), KindWord(request->kind), request->target, StateWord(request->state),
            StepWord(request->step), request->serial, request->offered.size(),
            request->stepEnds > now ? request->stepEnds - now : 0,
            request->deadline > now ? request->deadline - now : 0, SlotsText(*request),
            InWaves(request->kind)
                ? Acore::StringFormat(" raid {} of {}", RaidCrew(*request).size(), request->raid.seats.size)
                : std::string(),
            hold ? " (waiting for the who snapshot)" : "");
    }

    std::shared_ptr<Inbox const> const inbox = mgr.CurrentInbox();
    handler->PSendSysMessage(
        "ASSEMBLY list: {} requests, {} bots with offers (inbox #{}), memory {}, passes {} (last {} "
        "due, {} us), steps {}, offers {}, answers {} ({} ignored), joins {} ({} failed), cannot_come {}, left {}, "
        "ready {}, planner wants {}, heap {}, wants offline {}, invariant {}",
        mgr._desk.Size(), inbox->byBot.size(), inbox->sequence, mgr._memory.Size(), mgr._passes, mgr._lastPassDue,
        mgr._lastPassMicroseconds, mgr._steps, mgr._offers, mgr._answersCounted, mgr._answersIgnored, mgr._joins,
        mgr._joinsFailed, mgr._cannotCome, mgr._left, mgr._readies, mgr._wantsTaken, mgr._desk.Entries(),
        mgr._wantsOffline, mgr.Holds() ? "ok" : "broken");
    return true;
}
