/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GroupPurposeMgr.h"

#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

#include "AssemblyConfig.h"
#include "AssemblyMgr.h"
#include "AssemblyRules.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "DBCStores.h"
#include "DungeonAsk.h"
#include "DungeonCatalog.h"
#include "DungeonQuests.h"
#include "DungeonRunMgr.h"
#include "DungeonVisits.h"
#include "DungeonWishRules.h"
#include "EventLog.h"
#include "FriendMgr.h"
#include "GameTime.h"
#include "Group.h"
#include "GroupMgr.h"
#include "GroupProvisions.h"
#include "GroupScript.h"
#include "LFGMgr.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "PlannerIndexes.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PlayerbotsDatabase.h"
#include "QuestGroupBoard.h"
#include "QuestGroupRules.h"
#include "RandomPlayerbotMgr.h"
#include "SharedDefines.h"
#include "StringConvert.h"
#include "ThreadCheck.h"
#include "Timer.h"

using namespace GroupPurposeRules;

namespace
{
// The published view: swapped whole at every change, readers keep theirs
Planner::SharedSlot<GroupPurposeMgr::View> viewSlot;

constexpr uint32 PASS_MS = 1000;
constexpr char const* CHECK_USAGE =
    "GROUP check: wants <bot> members=N purpose=<kind>|none state=<state> roles=<tanks>/<healers>/<damage> "
    "leader=<name> master=none";

uint32 Now() { return static_cast<uint32>(GameTime::GetGameTime().count()); }

ObjectGuid PlayerGuid(uint32 counter) { return ObjectGuid::Create<HighGuid::Player>(counter); }

std::string NameOf(uint32 guid)
{
    std::string name;
    if (!sCharacterCache->GetCharacterNameByGuid(PlayerGuid(guid), name))
        name = "#" + std::to_string(guid);
    return name;
}

// A bot of any kind but a self bot (a person's own character under its AI)
bool IsBot(Player* player) { return player && GET_PLAYERBOT_AI(player) && !IsSelfBot(player); }

// An online player stands on a dungeon map or is between maps (a teleport out not finished yet)
bool InDungeonOrBetween(Player* player)
{
    if (!player->IsInWorld() || player->IsBeingTeleportedFar())
        return true;
    Map* map = player->FindMap();
    return map && map->IsDungeon();
}

// World thread, at a done run's end (dungeons-3 WF3, WF.7): the group resets its dungeons as a player who leads does.
// The group's own reset does nothing for a group that used the dungeon finder, so this is the leader's player reset. It
// unbinds every member. A person who leads decides alone, and a member still inside keeps the instance: the core
// deletes the saved data even of a map that refuses the reset
void ResetAsLeader(Group const* group)
{
    Player* leader = ObjectAccessor::FindConnectedPlayer(group->GetLeaderGUID());
    if (!IsBot(leader))
        return;
    for (Group::MemberSlot const& slot : group->GetMemberSlots())
        if (Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid); member && InDungeonOrBetween(member))
            return;
    Player::ResetInstances(leader->GetGUID(), INSTANCE_RESET_ALL, false);
}

// World thread, between map updates (dungeons WD25-i, WD.39): an online bot member of the group is in a fight. A
// finished dungeon party stays together outside until it is safe to part: out of the instance and nobody fighting.
bool AnyBotFighting(uint32 groupId)
{
    Group* group = groupId ? sGroupMgr->GetGroupByGUID(groupId) : nullptr;
    if (!group)
        return false;
    for (Group::MemberSlot const& slot : group->GetMemberSlots())
        if (Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid);
            IsBot(member) && member->IsInWorld() && member->IsInCombat())
            return true;
    return false;
}

// World thread, at a done run's end: the dungeon (the purpose's target, a catalogue id) is finished for every online
// bot member of the group. A purpose without a target (the console's want without one) notes nothing
void NoteVisits(uint32 groupId, uint32 dungeon)
{
    Group* group = groupId && dungeon ? sGroupMgr->GetGroupByGUID(groupId) : nullptr;
    if (!group)
        return;

    for (Group::MemberSlot const& slot : group->GetMemberSlots())
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid);
        if (IsBot(member))
            DungeonVisits::Note(member, dungeon);
    }
}

// WS.27: a questing group loots free for all, so a member's tagged kill and its loot are open to every member (the
// core stores group loot at a group's creation and after a restart)
void LootFreeForAll(Group* group)
{
    group->SetLootMethod(FREE_FOR_ALL);
    group->SendUpdate();
}

// Dungeons WD26: a questing group's dungeon loots as a party assembly made does (the core's group loot at a group's
// creation), so its run rolls for its drops as any party's; back to questing it loots free for all again (QuestOn)
void LootAsParty(Group* group)
{
    group->SetLootMethod(GROUP_LOOT);
    group->SendUpdate();
}

// Dungeons WD26: the `GroupLeave` cause of a recruit that leaves a questing group back from a dungeon above the
// questing rule's four members
constexpr char const* QUESTING_FULL_WORD = "full";

// Groups-2 GR12a: the `GroupJoin` and `GroupLeave` cause of a person's own row; `leader` when a bot-led company passes
// its lead to the person
constexpr char const* PERSON_WORD = "person";
constexpr char const* PERSON_LEAD_WORD = "leader";

// A person's own join or leave row (the group's id), the row only: a person has no bot record. A logged-out member is
// a person unless its account is a random bot's
void EmitPerson(uint32 guid, EventLog::EventType type, uint32 group, char const* cause = PERSON_WORD)
{
    WorldLogFormat::Place place;
    if (Player* member = ObjectAccessor::FindConnectedPlayer(PlayerGuid(guid)))
    {
        if (!IsPersonPlayer(member))
            return;
        place.map = member->GetMapId();
        place.x = member->GetPositionX();
        place.y = member->GetPositionY();
    }
    else if (sPlayerbotAIConfig.IsInRandomAccountList(sCharacterCache->GetCharacterAccountIdByGuid(PlayerGuid(guid))))
        return;

    EventLog::EmitAt(guid, place, type, cause, group);
}

// The first word and the rest of a console line
std::pair<std::string, std::string_view> SplitName(char const* args)
{
    std::string_view const text = args ? std::string_view(args) : std::string_view();
    std::vector<std::string_view> const words = Words(text);
    if (words.empty())
        return {"", ""};
    size_t const rest = static_cast<size_t>(words[0].data() + words[0].size() - text.data());
    return {std::string(words[0]), text.substr(rest)};
}

Player* OnlineBot(ChatHandler* handler, std::string const& name, char const* what)
{
    Player* bot = name.empty() ? nullptr : ObjectAccessor::FindPlayerByName(name);
    if (!IsBot(bot))
    {
        handler->SendErrorMessage("GROUP {} {}: refused, not an online bot", what, name);
        return nullptr;
    }
    return bot;
}

std::string Describe(Purpose const& purpose, uint32 now)
{
    std::string text = Acore::StringFormat("purpose {} state {} left {}s asker {} place {} {:.1f} {:.1f} {:.1f}",
                                           KindWord(purpose.kind), StateWord(purpose.state), SecondsLeft(purpose, now),
                                           NameOf(purpose.asker), purpose.map, purpose.x, purpose.y, purpose.z);
    // A company's aim (groups-2 GR12a): the purpose it replaced, meet for none, and an elite quest's id
    if (purpose.kind == Kind::Company)
        text += Acore::StringFormat(" aim {} {}", KindWord(purpose.origin), purpose.target);
    return text;
}

class GroupPurposeGroupScript : public GroupScript
{
public:
    GroupPurposeGroupScript()
        : GroupScript("GroupPurposeGroupScript",
                      {GROUPHOOK_ON_ADD_MEMBER, GROUPHOOK_ON_REMOVE_MEMBER, GROUPHOOK_ON_DISBAND})
    {
    }

    void OnAddMember(Group* group, ObjectGuid guid) override
    {
        if (group)
            GroupPurposeMgr::Instance().QueueJoin(group->GetGUID().GetCounter(), guid.GetCounter(),
                                                  group->GetLeaderGUID() == guid);
    }

    // Every removal is queued: assembly loses a member that left its request's group (WS12d). A player's kick is a
    // leave that passes no bot code: its row comes from here. Other removals pass the bots' own leave
    // (LeaveOrDisbandGroup) or the core's own paths (tests, PvP instances, assembly's cannot_come), which write
    // their own row or none
    void OnRemoveMember(Group* group, ObjectGuid guid, RemoveMethod method, ObjectGuid /*kicker*/,
                        char const* /*reason*/) override
    {
        if (!group)
            return;
        if (method == GROUP_REMOVEMETHOD_KICK)
            GroupPurposeMgr::Instance().QueueKick(group->GetGUID().GetCounter(), guid.GetCounter());
        else
            GroupPurposeMgr::Instance().QueueLeave(group->GetGUID().GetCounter(), guid.GetCounter());
    }

    // A disbanded group's id is handed out again after a restart (GroupMgr): its purpose ends at once (cancelled)
    void OnDisband(Group* group) override
    {
        if (group)
            GroupPurposeMgr::Instance().QueueDisband(group->GetGUID().GetCounter());
    }
};
}  // namespace

void GroupPurposeMgr::Load()
{
    // Runs in OnBeforeWorldInitialized, before the world thread is known to the thread checks
    uint32 const start = getMSTime();
    uint32 refused = 0;
    PlayerbotsDatabasePreparedStatement* stmt =
        PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_GROUP_PURPOSE_ALL);
    if (PreparedQueryResult result = PlayerbotsDatabase.Query(stmt))
    {
        do
        {
            Field* fields = result->Fetch();
            Purpose purpose;
            purpose.asker = fields[0].Get<uint32>();
            purpose.group = fields[1].Get<uint32>();
            purpose.kind = static_cast<Kind>(fields[2].Get<uint8>());
            purpose.target = fields[3].Get<uint32>();
            purpose.map = fields[4].Get<uint16>();
            purpose.x = fields[5].Get<float>();
            purpose.y = fields[6].Get<float>();
            purpose.z = fields[7].Get<float>();
            purpose.state = static_cast<State>(fields[8].Get<uint8>());
            purpose.deadline = fields[9].Get<uint32>();
            purpose.needs = fields[10].Get<std::string>();
            purpose.step = fields[11].Get<uint8>();
            purpose.origin = static_cast<Kind>(fields[12].Get<uint8>());
            Book::Result const admitted = _book.Admit(purpose);
            if (admitted == Book::Result::Ok)
                continue;

            // A row the rules refuse (no deadline, an unknown kind, a second purpose of a group) goes
            ++refused;
            LOG_ERROR("playerbots", "Group purpose of {} (group {}) refused at load ({}), its row deleted",
                      purpose.asker, purpose.group, static_cast<uint32>(admitted));
            PlayerbotsDatabasePreparedStatement* del =
                PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_GROUP_PURPOSE);
            del->SetData(0, purpose.asker);
            PlayerbotsDatabase.Execute(del);
        } while (result->NextRow());
    }

    Publish();
    LOG_INFO("server.loading", ">> Loaded {} group purposes ({} refused) in {} ms", _book.Size(), refused,
             GetMSTimeDiffToNow(start));
}

void GroupPurposeMgr::Update(uint32 diff)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::Update");
    Drain();

    _passElapsed += diff;
    if (_passElapsed < PASS_MS)
        return;
    _passElapsed = 0;
    if (!_book.Size())
    {
        _checkGroups = false;
        return;
    }

    std::vector<uint32> askers;
    if (_checkGroups)
    {
        // The first pass after the start: a stored purpose whose group did not survive ends, before a reused id
        // could inherit it (groups are loaded by now)
        _checkGroups = false;
        for (Purpose const* purpose : _book.All())
        {
            if (!purpose->group)
                continue;
            Group* const party = sGroupMgr->GetGroupByGUID(purpose->group);
            if (!party)
                askers.push_back(purpose->asker);
            else if (purpose->kind == Kind::Questing)
                LootFreeForAll(party);
        }
        for (uint32 const asker : askers)
            EndPurpose(asker, EndReason::Cancelled, 0, false);
    }

    EndHeldRuns(Now());
    SetOutParties(Now());
    JoinFinderParties();
    NoteEntries(Now());
    EndRaids(Now());
    std::vector<uint32> const raids = _book.ReadyRaids();
    for (uint32 const asker : _book.Due(Now()))
        if (!std::binary_search(raids.begin(), raids.end(), asker))
            EndPurpose(asker, EndReason::Deadline, 0, true);
}

std::string GroupPurposeMgr::Set(Player* asker, SetOrder const& order)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::Set");
    Drain();
    if (!IsBot(asker))
        return "not a bot";

    uint32 group = 0;
    if (Group* party = asker->GetGroup())
    {
        if (party->isBGGroup() || party->isBFGroup() || party->isLFGGroup())
            return "a battleground or LFG group";
        Player* leader = ObjectAccessor::FindConnectedPlayer(party->GetLeaderGUID());
        if (!IsBot(leader))
            return "the group is not led by a bot";
        group = party->GetGUID().GetCounter();
    }

    uint32 const now = Now();
    Purpose purpose;
    purpose.asker = asker->GetGUID().GetCounter();
    purpose.group = group;
    purpose.kind = order.kind;
    purpose.map = order.map;
    purpose.x = order.x;
    purpose.y = order.y;
    purpose.z = order.z;
    purpose.state = InitialState(group, order.kind);
    // A kind without a deadline (WS13a: Questing) stores none, whatever the order's seconds
    uint32 const seconds = HasDeadline(order.kind) ? order.seconds : 0;
    purpose.deadline = seconds ? now + seconds : 0;
    purpose.target = order.target;
    purpose.needs = order.needs;
    purpose.step = order.step;
    switch (_book.Set(purpose, now))
    {
        case Book::Result::Ok:
            break;
        case Book::Result::AskerBusy:
            return "the bot has a live purpose";
        case Book::Result::GroupBusy:
            return "the group has a live purpose";
        case Book::Result::NoDeadline:
            return "no deadline";
        case Book::Result::Invalid:
            return "an invalid purpose";
    }

    Save(purpose);
    Publish();
    Emit(purpose, "set", seconds);
    RebuildMembers(group);
    LOG_INFO("playerbots", "Group purpose: {} set {} for group {} ({}), {} s", asker->GetName(), KindWord(order.kind),
             group, StateWord(purpose.state), seconds);
    return "";
}

bool GroupPurposeMgr::Move(uint32 asker, State to)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::Move");
    if (!_book.Move(asker, to))
        return false;

    Purpose const purpose = *_book.ByAsker(asker);
    // The state words are string literals: the row may keep the pointer
    Emit(purpose, StateWord(to).data(), SecondsLeft(purpose, Now()));
    if (to == State::Ready && EndsAtReady(purpose.kind))
        return EndPurpose(asker, EndReason::Done, 0, true);

    Save(purpose);
    Publish();
    return true;
}

bool GroupPurposeMgr::SetNeeds(uint32 asker, std::string const& needs, uint8 step)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::SetNeeds");
    Purpose const* before = _book.ByAsker(asker);
    uint8 const old = before ? before->step : 0;
    if (!_book.SetNeeds(asker, needs, step))
        return false;

    Save(*_book.ByAsker(asker));
    if (old != step)
        Publish();
    return true;
}

bool GroupPurposeMgr::SetAim(uint32 groupId, CompanyRules::Aim const& aim)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::SetAim");
    Purpose const* company = _book.ByGroup(groupId);
    if (!company || company->kind != Kind::Company)
        return false;

    uint32 const asker = company->asker;
    if (!_book.SetAim(asker, aim.kind, aim.target))
        return false;

    Purpose const& changed = *_book.ByAsker(asker);
    Save(changed);
    Publish();
    Emit(changed, "aim", aim.target);
    LOG_INFO("playerbots", "Group purpose: company of group {} aims at {} {}", groupId, KindWord(aim.kind), aim.target);
    return true;
}

bool GroupPurposeMgr::HandOver(uint32 asker, uint32 seconds)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::HandOver");
    uint32 const now = Now();
    if (!_book.HandOver(asker, seconds ? now + seconds : 0, now))
        return false;

    Purpose const& purpose = *_book.ByAsker(asker);
    Save(purpose);
    Publish();
    // WS3b: an elite party goes on as a questing group
    if (purpose.kind == Kind::Questing)
        if (Group* group = sGroupMgr->GetGroupByGUID(purpose.group))
            LootFreeForAll(group);
    LOG_INFO("playerbots", "Group purpose: {} (group {}) goes on past ready as {}, {} s to its deadline", NameOf(asker),
             purpose.group, KindWord(purpose.kind), seconds);
    return true;
}

bool GroupPurposeMgr::Reopen(uint32 asker, SetOrder const& order)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::Reopen");
    Drain();
    uint32 const now = Now();
    Purpose request;
    request.kind = order.kind;
    request.map = order.map;
    request.x = order.x;
    request.y = order.y;
    request.z = order.z;
    request.target = order.target;
    request.deadline = HasDeadline(order.kind) && order.seconds ? now + order.seconds : 0;
    request.needs = order.needs;
    request.step = order.step;
    if (!_book.Reopen(asker, request, now))
        return false;

    Purpose const purpose = *_book.ByAsker(asker);
    if (purpose.kind == Kind::Dungeon)
        if (Group* group = sGroupMgr->GetGroupByGUID(purpose.group))
            LootAsParty(group);
    Save(purpose);
    Publish();
    Emit(purpose, StateWord(State::Assembling).data(), SecondsLeft(purpose, now));
    LOG_INFO("playerbots", "Group purpose: questing of {} (group {}) reopens as {} target {}, {} s", NameOf(asker),
             purpose.group, KindWord(purpose.kind), purpose.target, SecondsLeft(purpose, now));
    return true;
}

bool GroupPurposeMgr::AttachGroup(uint32 asker, uint32 group, std::string const& needs, uint8 step)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::AttachGroup");
    if (!_book.AttachGroup(asker, group))
        return false;

    _book.SetNeeds(asker, needs, step);
    Purpose const purpose = *_book.ByAsker(asker);
    Save(purpose);
    Publish();
    // The first row that names the group: a check that matches purposes by group id finds it from here on
    Emit(purpose, "grouped", SecondsLeft(purpose, Now()));
    LOG_INFO("playerbots", "Group purpose: {} of {} now has group {}", KindWord(purpose.kind), NameOf(asker), group);
    return true;
}

bool GroupPurposeMgr::DetachGroup(uint32 asker)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::DetachGroup");
    Purpose const* held = _book.ByAsker(asker);
    uint32 const group = held ? held->group : 0;
    if (!_book.DetachGroup(asker))
        return false;

    Save(*_book.ByAsker(asker));
    Publish();
    LOG_INFO("playerbots", "Group purpose: {} of {} lets group {} go and goes on alone",
             KindWord(_book.ByAsker(asker)->kind), NameOf(asker), group);
    return true;
}

bool GroupPurposeMgr::End(uint32 asker, EndReason reason, uint8 step)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::End");
    Drain();
    return EndPurpose(asker, reason, step, true);
}

GroupPurposeRules::Purpose const* GroupPurposeMgr::ByGroupNow(uint32 group)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::ByGroupNow");
    Drain();
    return _book.ByGroup(group);
}

void GroupPurposeMgr::ForgetBot(uint32 guid)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::ForgetBot");
    Drain();
    EndPurpose(guid, EndReason::Cancelled, 0, true);
}

std::shared_ptr<GroupPurposeMgr::View const> GroupPurposeMgr::CurrentView() const
{
    static std::shared_ptr<View const> const empty = std::make_shared<View const>();
    std::shared_ptr<View const> view = viewSlot.Current();
    return view ? view : empty;
}

bool GroupPurposeMgr::HasLivePurpose(uint32 group) const { return group && CurrentView()->byGroup.count(group); }

bool GroupPurposeMgr::ServesPurpose(Group const* group) const
{
    if (!group)
        return false;

    std::shared_ptr<View const> const view = CurrentView();
    if (view->byGroup.count(group->GetGUID().GetCounter()))
        return true;

    auto const asker = view->byAsker.find(group->GetLeaderGUID().GetCounter());
    return asker != view->byAsker.end() && !asker->second.group;
}

std::optional<GroupPurposeMgr::ViewEntry> GroupPurposeMgr::PurposeOf(Player const* bot) const
{
    return PurposeIn(*CurrentView(), bot);
}

bool GroupPurposeMgr::HoldsErrands(Player const* bot) const
{
    if (!bot->GetGroup())
        return false;
    std::optional<ViewEntry> const purpose = PurposeOf(bot);
    return !purpose || !GroupPurposeRules::MembersPlayFree(purpose->kind);
}

CompanyRules::Who GroupPurposeMgr::WhoIs(Player* player)
{
    CompanyRules::Facts facts;
    facts.person = IsPersonPlayer(player);
    facts.selfBot = IsSelfBot(player);
    facts.randomBot = sRandomPlayerbotMgr.IsRandomBot(player);
    return CompanyRules::WhoOf(facts);
}

CompanyRules::Roster GroupPurposeMgr::RosterOf(Group const* group)
{
    CompanyRules::Roster roster;
    if (!group)
        return roster;

    ObjectGuid const leader = group->GetLeaderGUID();
    for (Group::MemberSlot const& slot : group->GetMemberSlots())
    {
        CompanyRules::Who who;
        if (Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid))
            who = WhoIs(member);
        else
        {
            CompanyRules::Facts facts;
            facts.online = false;
            facts.randomBot =
                sPlayerbotAIConfig.IsInRandomAccountList(sCharacterCache->GetCharacterAccountIdByGuid(slot.guid));
            who = CompanyRules::WhoOf(facts);
        }
        roster.push_back({slot.guid.GetCounter(), who, slot.guid == leader});
    }
    return roster;
}

uint32 GroupPurposeMgr::BotSeats(Group const* group)
{
    return static_cast<uint32>(CompanyRules::BotSeats(RosterOf(group)));
}

std::optional<GroupPurposeMgr::ViewEntry> GroupPurposeMgr::PurposeIn(View const& view, Player const* bot)
{
    if (Group const* group = bot->GetGroup())
    {
        auto const grouped = view.byGroup.find(group->GetGUID().GetCounter());
        if (grouped != view.byGroup.end())
            return grouped->second;

        auto const leader = view.byAsker.find(group->GetLeaderGUID().GetCounter());
        if (leader != view.byAsker.end() && !leader->second.group)
            return leader->second;
    }

    auto const own = view.byAsker.find(bot->GetGUID().GetCounter());
    if (own != view.byAsker.end() && !own->second.group)
        return own->second;

    return std::nullopt;
}

uint32 GroupPurposeMgr::DungeonMapOf(ViewEntry const& purpose)
{
    if (!EntersInstance(purpose.kind) || !purpose.target)
        return 0;
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    DungeonCatalog::Entry const* entry = catalogue ? catalogue->FindAny(purpose.target) : nullptr;
    return entry ? entry->mapId : 0;
}

bool GroupPurposeMgr::GoesIn(ViewEntry const& purpose, Player const* bot)
{
    return GroupPurposeRules::GoesIn(purpose.kind, purpose.state, purpose.step, DungeonMapOf(purpose), bot->GetMapId());
}

void GroupPurposeMgr::QueueJoin(uint32 group, uint32 member, bool leader)
{
    Push({leader ? HookKind::JoinLeader : HookKind::Join, group, member});
}

void GroupPurposeMgr::QueueKick(uint32 group, uint32 member) { Push({HookKind::Kick, group, member}); }

void GroupPurposeMgr::QueueLeave(uint32 group, uint32 member) { Push({HookKind::Leave, group, member}); }

void GroupPurposeMgr::QueueDisband(uint32 group) { Push({HookKind::Disband, group, 0}); }

void GroupPurposeMgr::QueueRunEnd(uint32 group, bool done)
{
    if (group)
        Push({done ? HookKind::RunDone : HookKind::RunFailed, group, 0});
}

void GroupPurposeMgr::QueueRunStuck(uint32 group)
{
    if (group)
        Push({HookKind::RunStuck, group, 0});
}

void GroupPurposeMgr::Push(HookEvent const& event)
{
    std::lock_guard<std::mutex> lock(_queueMutex);
    _queue.push_back(event);
    _queued.store(true, std::memory_order_relaxed);
}

void GroupPurposeMgr::Drain()
{
    // Never into itself: an entry an event reaches drains nothing until this pass is done
    if (_inDrain || !_queued.load(std::memory_order_relaxed))
        return;
    _inDrain = true;

    {
        std::lock_guard<std::mutex> lock(_queueMutex);
        _draining.swap(_queue);
        _queued.store(false, std::memory_order_relaxed);
    }

    for (HookEvent const& event : _draining)
    {
        switch (event.kind)
        {
            case HookKind::Join:
            case HookKind::JoinLeader:
            {
                // Rows per bot, a person's own (groups-2 GR12a); then the group's company
                Player* member = ObjectAccessor::FindConnectedPlayer(PlayerGuid(event.member));
                if (IsBot(member))
                    EventLog::Emit(member, EventLog::EventType::GroupJoin,
                                   event.kind == HookKind::JoinLeader ? "leader" : "member", event.group);
                else
                    EmitPerson(event.member, EventLog::EventType::GroupJoin, event.group);
                ApplyCompany(event.group, CompanyRules::Event::Join);
                break;
            }
            case HookKind::Kick:
            case HookKind::Leave:
            {
                Player* member = ObjectAccessor::FindConnectedPlayer(PlayerGuid(event.member));
                if (IsBot(member))
                {
                    if (event.kind == HookKind::Kick)
                        EventLog::Emit(member, EventLog::EventType::GroupLeave, "kick", event.group);
                }
                else
                    EmitPerson(event.member, EventLog::EventType::GroupLeave, event.group);
                // Assembly's next pass: a member is lost (its slot sought again), the asker's leave ends the request
                Purpose const* purpose = _book.ByGroup(event.group);
                if (purpose && purpose->kind != Kind::Company)
                {
                    AssemblyMgr::Instance().PushLeft(purpose->asker, event.member);
                    // A questing group has no request to end (WS13c): the asker that left passes the purpose on
                    if (purpose->kind == Kind::Questing && purpose->asker == event.member)
                        Reseat(event.group, event.member);
                }
                ApplyCompany(event.group, CompanyRules::Event::Leave);
                break;
            }
            case HookKind::Disband:
                // The group is gone: no release (its id may already be another group's). A run end held for it
                // gives the reason: the party went apart on its way out. Questing is done there: the core disbands a
                // group when one member would remain (WS13a)
                if (Purpose const* purpose = _book.ByGroup(event.group))
                {
                    auto const held = _heldEnds.find(purpose->asker);
                    EndPurpose(purpose->asker,
                               held != _heldEnds.end() ? held->second.reason : DisbandReason(purpose->kind), 0, false);
                }
                break;
            case HookKind::RunDone:
            case HookKind::RunFailed:
            case HookKind::RunStuck:
            {
                // Held until the members are out (EndHeldRuns); the first run end a purpose hears is its outcome
                Purpose const* purpose = _book.ByGroup(event.group);
                if (!purpose || !TakesRunEnd(purpose->kind))
                    break;
                EndReason const reason =
                    event.kind == HookKind::RunStuck ? EndReason::Stuck : RunEndReason(event.kind == HookKind::RunDone);
                if (!_heldEnds.emplace(purpose->asker, HeldEnd{reason, Now()}).second)
                    break;
                LOG_INFO("playerbots", "Group purpose: {} of {} (group {}) run ended {}, held until all are out",
                         KindWord(purpose->kind), NameOf(purpose->asker), purpose->group, EndWord(reason));
                if (!EntersInstance(purpose->kind))
                    break;
                // A run that ends during a stop's preparation is saved leaving, with this end (WD9c)
                DungeonRunMgr::Instance().NoteRunEnded(purpose->asker, reason);
                // A done run is each bot member's finished dungeon (WD5d): a first visit is no reason to come again
                if (reason == EndReason::Done && purpose->kind == Kind::Dungeon)
                    NoteVisits(purpose->group, purpose->target);
                break;
            }
        }
    }

    _draining.clear();
    _inDrain = false;
}

void GroupPurposeMgr::Save(Purpose const& purpose) const
{
    PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_REP_GROUP_PURPOSE);
    stmt->SetData(0, purpose.asker);
    stmt->SetData(1, purpose.group);
    stmt->SetData(2, static_cast<uint8>(purpose.kind));
    stmt->SetData(3, purpose.target);
    stmt->SetData(4, static_cast<uint16>(purpose.map));
    stmt->SetData(5, purpose.x);
    stmt->SetData(6, purpose.y);
    stmt->SetData(7, purpose.z);
    stmt->SetData(8, static_cast<uint8>(purpose.state));
    stmt->SetData(9, purpose.deadline);
    stmt->SetData(10, purpose.needs);
    stmt->SetData(11, purpose.step);
    stmt->SetData(12, static_cast<uint8>(purpose.origin));
    PlayerbotsDatabase.Execute(stmt);
}

void GroupPurposeMgr::Publish()
{
    auto view = std::make_shared<View>();
    for (Purpose const* purpose : _book.All())
    {
        ViewEntry const entry{purpose->asker,    purpose->group, purpose->kind,   purpose->state,
                              purpose->deadline, purpose->map,   purpose->x,      purpose->y,
                              purpose->z,        purpose->step,  purpose->target, _leaderIn.count(purpose->asker) != 0};
        view->byAsker.emplace(purpose->asker, entry);
        if (purpose->group)
            view->byGroup.emplace(purpose->group, entry);
    }

    viewSlot.Publish(std::move(view));
    _generation.fetch_add(1, std::memory_order_release);
}

void GroupPurposeMgr::Emit(Purpose const& purpose, char const* source, int64 amount) const
{
    // The asker's row: on its map when online, else at the meeting place. A company's asker is a person (groups-2
    // GR12a): the row only, a person has no bot record
    Player* asker = ObjectAccessor::FindConnectedPlayer(PlayerGuid(purpose.asker));
    if (IsBot(asker))
    {
        EventLog::Emit(asker, EventLog::EventType::Purpose, source, purpose.group, amount);
        return;
    }

    WorldLogFormat::Place place;
    place.map = asker ? asker->GetMapId() : purpose.map;
    place.x = asker ? asker->GetPositionX() : purpose.x;
    place.y = asker ? asker->GetPositionY() : purpose.y;
    EventLog::EmitAt(purpose.asker, place, EventLog::EventType::Purpose, source, purpose.group, amount);
}

bool GroupPurposeMgr::EndPurpose(uint32 asker, EndReason reason, uint8 step, bool release)
{
    // WS3b: whoever ends an elite request whose purpose holds a living group (its deadline, assembly's failure or
    // cancel, a console end), the group quests on; only the group's own end (no release: a disband, a group lost over
    // a restart) ends such a purpose. Back to questing where a person and a random bot stay, the group is a company
    // now, its aim questing (groups-2 U1)
    Purpose const* held = _book.ByAsker(asker);
    uint32 const heldGroup = held ? held->group : 0;
    Kind const heldKind = held ? held->kind : Kind::Company;
    if (release && QuestOn(asker, reason, step))
    {
        if (CompanyRules::AsksAfterEnd(true, release, heldKind, reason))
            ApplyCompany(heldGroup, CompanyRules::Event::PurposeEnded);
        return true;
    }

    // Out of the book first: the disband our own release causes finds no purpose, so one end writes one row
    std::optional<Purpose> const ended = _book.End(asker, reason, step);
    if (!ended)
        return false;
    _heldEnds.erase(asker);
    _setOutWaits.erase(asker);
    DungeonQuests::Forget(asker);
    _entries.erase(asker);
    _finderJoins.erase(asker);
    _setOutAt.erase(asker);
    _leaderIn.erase(asker);
    // The purpose's dungeon run goes with it, and its saved row (WD9c)
    DungeonRunMgr::Instance().NotePurposeEnded(asker);

    PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_GROUP_PURPOSE);
    stmt->SetData(0, asker);
    PlayerbotsDatabase.Execute(stmt);
    Publish();
    Emit(*ended, "ended", EndCode(reason, ended->step));
    LOG_INFO("playerbots", "Group purpose: {} of {} (group {}) ended {}", KindWord(ended->kind), NameOf(asker),
             ended->group, EndWord(reason));
    // Every end reaches assembly: the one place that drops a request and remembers a failed one (WS12b)
    AssemblyMgr::Instance().OnPurposeEnded(asker, reason, ended->step);
    // Before the release, which removes the members: a purpose finished together counts for every bot pair (WS11a)
    if (reason == EndReason::Done && ended->group)
        FriendMgr::Instance().AddGoal(ended->group);
    // A questing group's board entry goes with its purpose (WS13a), also one an elite request or a dungeon held (WS3b,
    // WD26): a job out publishes to none
    if (QuestingParty(ReturnsAs(*ended)) && ended->group)
        QuestGroupBoard::Instance().Forget(ended->group, static_cast<uint32>(EndCode(reason, ended->step)));
    if (release)
        Release(ended->group);
    // Groups-2 GR12a: a group that lives on without its purpose and holds a person and a random bot is a company now
    if (ended->group && CompanyRules::AsksAfterEnd(false, release, ended->kind, reason))
        ApplyCompany(ended->group, CompanyRules::Event::PurposeEnded);

    return true;
}

// World thread, once a second (dungeons WD5c): a held run end ends its purpose once no bot member stands in a dungeon
// and none fights (WD25-i: the party parts where it is safe), or at the bound (EndsHeldRun); the release then takes
// the members out of the group outside. Walks the held ends only
void GroupPurposeMgr::EndHeldRuns(uint32 now)
{
    if (_heldEnds.empty())
        return;

    struct Due
    {
        uint32 asker;
        EndReason reason;
        uint32 waited;
    };
    std::vector<Due> due;
    uint32 const bound = sPlayerbotAIConfig.Assembly.DungeonLeaveSeconds;
    for (auto const& [asker, held] : _heldEnds)
    {
        Purpose const* purpose = _book.ByAsker(asker);
        if (purpose &&
            EndsHeldRun(AnyBotInDungeon(purpose->group) || AnyBotFighting(purpose->group), held.since, now, bound))
            due.push_back({asker, held.reason, now - held.since});
    }
    for (Due const& end : due)
    {
        LOG_INFO("playerbots", "Group purpose: the run end of {} ends its purpose after {} s ({})", NameOf(end.asker),
                 end.waited, end.waited >= bound ? "bound" : "members out");
        EndPurpose(end.asker, end.reason, 0, true);
    }
}

// World thread, once a second (PvE development WPE40): from Ready on a raid's evening has a bound, and it goes on only
// with the least number it could gather with (DungeonCatalog::LeastToGo). Walks the raids at Ready; the members are
// looked at only when one is to end
void GroupPurposeMgr::EndRaids(uint32 now)
{
    std::vector<uint32> const raids = _book.ReadyRaids();
    if (raids.empty())
        return;

    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    for (uint32 const asker : raids)
    {
        // WPE43: a raid on its way back from a server stop has its members offline; its restore judges it first
        if (_heldEnds.count(asker) || DungeonRunMgr::Instance().AwaitsRestore(asker))
            continue;
        Purpose const* purpose = _book.ByAsker(asker);
        Group* group = purpose->group ? sGroupMgr->GetGroupByGUID(purpose->group) : nullptr;
        DungeonCatalog::Entry const* entry =
            catalogue && purpose->target ? catalogue->FindAny(purpose->target) : nullptr;
        uint32 const members = group ? group->GetMembersCount() : 0;
        uint32 const least = entry ? DungeonCatalog::LeastToGo(entry->size) : 0;
        if (RaidEnds(members, least, purpose->deadline, now, false) == EndReason::None)
            continue;
        EndReason const reason = RaidEnds(members, least, purpose->deadline, now, AnyBotFighting(purpose->group));
        if (reason != EndReason::None)
            EndRaid(asker, reason);
    }
}

// World thread: the end of a raid that its driver did not end. A second end finds the first one held
void GroupPurposeMgr::EndRaid(uint32 asker, EndReason reason)
{
    Purpose const* purpose = _book.ByAsker(asker);
    if (!purpose || !_heldEnds.emplace(asker, HeldEnd{reason, Now()}).second)
        return;

    if (_book.CloseWayIn(asker))
    {
        _setOutWaits.erase(asker);
        _setOutAt.erase(asker);
        Save(*purpose);
        Publish();
    }
    LOG_INFO("playerbots", "Group purpose: {} of {} (group {}) ends {}, held until all are out",
             KindWord(purpose->kind), NameOf(asker), purpose->group, EndWord(reason));
    DungeonRunMgr::Instance().StopRun(asker, reason);
}

// World thread, once a second (dungeons WD5f, WD.26): a dungeon party that waits at its meeting place sets out once
// every online bot member is provisioned (Provisions::Provisioned, read between map updates), at the latest after the
// provisions wait, at once without a provisions place or at a finder row (DungeonWish::SetsOut; dungeons WD6c: such a
// party meets in a capital): the step SET_OUT_STEP, saved and published, and a `setout` row on every online bot member
// (members provisioned, seconds waited). Dungeons WD27 (WD.33): within the same wait it also waits for the members'
// takes of the dungeon's quests (DungeonQuests::Pending, a member's own list made on its thread), has a member that
// holds a shareable one share it with those that lack it (DungeonQuests::Share), and at the set-out writes each
// member's `quests` and `quests_held` rows. Walks the waiting purposes only; skipped while the catalogue's provisions
// places are not resolved, and for a party with no bot member online (its faction is not known)
void GroupPurposeMgr::SetOutParties(uint32 now)
{
    std::vector<uint32> const waiting = _book.WaitingToSetOut();
    if (waiting.empty())
        return;
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    if (!catalogue || !catalogue->provisionsResolved)
        return;

    uint32 const wait = sPlayerbotAIConfig.Assembly.DungeonProvisionsWaitSeconds;
    for (uint32 const asker : waiting)
    {
        Purpose const* purpose = _book.ByAsker(asker);
        std::vector<Player*> const members = BotMembers(*purpose);
        if (members.empty())
            continue;

        uint32 provisioned = 0;
        for (Player* member : members)
            if (Provisions::Provisioned(member))
                ++provisioned;
        DungeonCatalog::Team const team =
            members.front()->GetTeamId() == TEAM_HORDE ? DungeonCatalog::Team::Horde : DungeonCatalog::Team::Alliance;
        DungeonCatalog::Entry const* entry = purpose->target ? catalogue->FindAny(purpose->target) : nullptr;
        bool const finder = entry && entry->ReachOf(team) == DungeonCatalog::Reach::Finder;
        bool const place = entry && !finder && entry->provisions[static_cast<size_t>(team)].found;
        uint32 const since = _setOutWaits.try_emplace(asker, now).first->second;
        uint32 const waited = now > since ? now - since : 0;
        // A raid takes no quests on its way (the catalogue lists none for it)
        bool const quests = entry && purpose->kind == Kind::Dungeon;
        if (quests)
            DungeonQuests::Share(members, asker, *entry);
        uint32 const pending = quests ? DungeonQuests::Pending(members, asker) : 0;
        if (!DungeonWish::SetsOut(place, static_cast<uint32>(members.size()), provisioned, waited, wait, pending))
            continue;

        _book.SetOut(asker);
        _setOutWaits.erase(asker);
        Save(*purpose);
        Publish();
        uint32 const map = entry ? entry->mapId : 0;
        for (Player* member : members)
            EventLog::DungeonRun(member, map, "setout", provisioned, waited);
        if (quests)
            DungeonQuests::NoteSetOut(members, asker, *entry);
        char const* why = "wait over";
        if (finder)
            why = "finder";
        else if (pending)
            why = "wait over, takes pending";
        else if (!place)
            why = "no provisions place";
        else if (provisioned >= members.size())
            why = "all provisioned";
        LOG_INFO("playerbots",
                 "Group purpose: the {} party of {} (group {}) sets out, {} of {} provisioned, {} takes pending, "
                 "{} s waited ({})",
                 KindWord(purpose->kind), NameOf(asker), purpose->group, provisioned, members.size(), pending, waited,
                 why);
    }
}

// World thread, once a second (dungeons WD6a, WD.21): each online bot member of a set-out dungeon party writes its
// `enter walk` row (`enter finder` at a row its faction reaches by the finder, WD6c) once it stands on the dungeon's
// map after it was seen off it (GroupPurposeRules::LookAtEntry), with the whole minutes since the party's Ready. One
// row per member and purpose, whatever its status did on the way (a reset at the portal's far teleport included); a
// member between maps is looked at in a later pass. Walks the set-out parties with a catalogue target only, and moves
// a party whose members all stand inside to ALL_IN_STEP (WD6b). Dungeons-2 WE5: a party not all inside
// Playerbots.Assembly.DungeonEntrySeconds after its set-out ends failed, never_in (EntryBoundPassed). PvE development
// WPE34: a raid goes the same way; once its leader stands inside, and so is bound to the raid's copy, the view lets the
// others follow. All in writes one `all in` row on the asker: the members inside, the seconds since the set-out was
// seen
void GroupPurposeMgr::NoteEntries(uint32 now)
{
    std::vector<uint32> const out = _book.SetOutDungeons();
    if (out.empty())
        return;
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    if (!catalogue)
        return;

    uint32 const entryBound = sPlayerbotAIConfig.Assembly.DungeonEntrySeconds;
    std::vector<uint32> neverIn;
    for (uint32 const asker : out)
    {
        Purpose const* purpose = _book.ByAsker(asker);
        DungeonCatalog::Entry const* entry = purpose->target ? catalogue->FindAny(purpose->target) : nullptr;
        if (!entry)
            continue;
        uint32 const runSeconds = RunSeconds(purpose->kind, sPlayerbotAIConfig.Assembly.DungeonRunSeconds);
        uint32 const setOutAt = _setOutAt.try_emplace(asker, now).first->second;
        if (purpose->kind == Kind::Raid && !_leaderIn.count(asker) && LeaderInside(purpose->group, entry->mapId))
        {
            _leaderIn.insert(asker);
            Publish();
            LOG_INFO("playerbots",
                     "Group purpose: the leader of the raid party of {} (group {}) is in map {}, {} s "
                     "after the set-out, the others follow",
                     NameOf(asker), purpose->group, entry->mapId, now - setOutAt);
        }
        std::unordered_map<uint32, EntrySeen>& seen = _entries[asker];
        for (Player* member : BotMembers(*purpose))
        {
            if (!member->IsInWorld() || member->IsBeingTeleported())
                continue;
            EntrySeen& state = seen[member->GetGUID().GetCounter()];
            EntryLook const look = LookAtEntry(state, member->GetMapId() == entry->mapId);
            state = look.next;
            if (!look.row)
                continue;
            DungeonCatalog::Team const team =
                member->GetTeamId() == TEAM_HORDE ? DungeonCatalog::Team::Horde : DungeonCatalog::Team::Alliance;
            EventLog::DungeonRun(member, entry->mapId,
                                 entry->ReachOf(team) == DungeonCatalog::Reach::Finder ? "enter finder" : "enter walk",
                                 member->GetInstanceId(), MinutesSinceReady(purpose->deadline, runSeconds, now));
        }
        // Dungeons WD6b: once every member of the group stands in one instance of the dungeon, the party is all in,
        // the driver's cue (mod-dungeon-clear starts the run and calls NoteRunStarted). Read from the members' current
        // places, not from _entries, whose Inside stays after a member left
        std::vector<MemberPlace> const places = MemberPlaces(purpose->group);
        if (AllInside(purpose->group, entry->mapId, places) && _book.AllIn(asker))
        {
            _setOutAt.erase(asker);
            Save(*purpose);
            Publish();
            if (Player* online = ObjectAccessor::FindConnectedPlayer(PlayerGuid(asker)))
                EventLog::DungeonRun(online, entry->mapId, "all in", static_cast<uint32>(places.size()),
                                     now - setOutAt);
            LOG_INFO("playerbots", "Group purpose: the {} party of {} (group {}) is all in map {}, {} members",
                     KindWord(purpose->kind), NameOf(asker), purpose->group, entry->mapId, places.size());
        }
        else if (EntryBoundPassed(purpose->step, setOutAt, now, entryBound))
            neverIn.push_back(asker);
    }
    // After the walk: an end drops the asker's entries
    for (uint32 const asker : neverIn)
    {
        LOG_INFO("playerbots", "Group purpose: the {} party of {} is not all inside {} s after its set-out",
                 KindWord(_book.ByAsker(asker)->kind), NameOf(asker), entryBound);
        // A raid's members inside walk out first (WPE40)
        if (_book.ByAsker(asker)->kind == Kind::Raid)
            EndRaid(asker, EndReason::NeverIn);
        else
            EndPurpose(asker, EndReason::NeverIn, 0, true);
    }
}

namespace
{
uint8 FinderRoleBit(FinderRole role)
{
    switch (role)
    {
        case FinderRole::Tank:
            return lfg::PLAYER_ROLE_TANK;
        case FinderRole::Healer:
            return lfg::PLAYER_ROLE_HEALER;
        case FinderRole::Damage:
            break;
    }
    return lfg::PLAYER_ROLE_DAMAGE;
}

FinderRole OwnFinderRole(Player* member)
{
    uint8 const roles = DungeonAsk::SpecRoles(member);
    if (roles & AssemblyRules::RoleBit(AssemblyRules::Role::Tank))
        return FinderRole::Tank;
    if (roles & AssemblyRules::RoleBit(AssemblyRules::Role::Healer))
        return FinderRole::Healer;
    return FinderRole::Damage;
}

// The first member the finder locks the dungeon for, and the lock's status (LfgLockStatusType), for the refusal's line
std::string LockOf(std::vector<Player*> const& members, uint32 dungeon)
{
    LFGDungeonEntry const* finder = sLFGDungeonStore.LookupEntry(dungeon);
    if (!finder)
        return "no finder dungeon " + std::to_string(dungeon);
    // The finder keys its lock list by the dungeon's entry: its id with the type in the top byte
    uint32 const key = finder->ID + (finder->TypeID << 24);
    for (Player* member : members)
    {
        lfg::LfgLockMap const& locks = sLFGMgr->GetLockedDungeons(member->GetGUID());
        if (auto const lock = locks.find(key); lock != locks.end())
            return member->GetName() + " locked, status " + std::to_string(lock->second);
    }
    return "no member locked";
}
}  // namespace

// World thread, once a second (dungeons WD6c, WD.15): a set-out party whose catalogue row says finder for its faction
// joins the dungeon finder as a group for that one dungeon (GroupPurposeRules::FinderMoveOf): the leader's join and
// every other bot member's role at once (LFGMgr::JoinLfg, UpdateRoleCheck: no bot answers a role check), the roles
// from their specs (FinderRoles). The members answer the proposal themselves (`lfg accept`), the finder's teleport
// takes them in, NoteEntries writes `enter finder`. A join the finder refuses (its state stays none: a lock, a
// deserter, a role mix it rejects), the finder switched off, a lone asker and spent joins end the purpose failed.
// Walks the set-out parties with a catalogue target only
void GroupPurposeMgr::JoinFinderParties()
{
    std::vector<uint32> const out = _book.SetOutDungeons();
    if (out.empty())
        return;
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    if (!catalogue)
        return;

    std::vector<std::pair<uint32, std::string>> failed;
    for (uint32 const asker : out)
    {
        Purpose const* purpose = _book.ByAsker(asker);
        DungeonCatalog::Entry const* entry = purpose->target ? catalogue->Find(purpose->target) : nullptr;
        std::vector<Player*> const bots = entry ? BotMembers(*purpose) : std::vector<Player*>();
        if (bots.empty())
            continue;
        DungeonCatalog::Team const team =
            bots.front()->GetTeamId() == TEAM_HORDE ? DungeonCatalog::Team::Horde : DungeonCatalog::Team::Alliance;
        if (entry->ReachOf(team) != DungeonCatalog::Reach::Finder)
            continue;

        // The members in group order, the leader first; every one online and settled, the leader a bot
        Group* group = purpose->group ? sGroupMgr->GetGroupByGUID(purpose->group) : nullptr;
        std::vector<Player*> members;
        bool ready = false;
        bool inside = false;
        if (group)
        {
            Player* leader = ObjectAccessor::FindConnectedPlayer(group->GetLeaderGUID());
            ready = IsBot(leader);
            if (leader)
                members.push_back(leader);
            for (Group::MemberSlot const& slot : group->GetMemberSlots())
            {
                if (slot.guid == group->GetLeaderGUID())
                    continue;
                if (Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid))
                    members.push_back(member);
                else
                    ready = false;
            }
            for (Player* member : members)
                if (!member->IsInWorld() || member->IsBeingTeleported() || member->GetMapId() == entry->mapId)
                    inside = true;
        }
        bool const queued = group && sLFGMgr->GetState(group->GetGUID()) != lfg::LFG_STATE_NONE;
        uint32& joins = _finderJoins[asker];
        FinderMove const move = FinderMoveOf(group != nullptr, ready, queued, inside, joins);
        if (move == FinderMove::Wait)
            continue;
        if (move == FinderMove::Fail)
        {
            failed.emplace_back(asker, group ? "its " + std::to_string(joins) + " finder joins are spent"
                                             : std::string("a lone asker cannot queue"));
            continue;
        }
        if (!sLFGMgr->isOptionEnabled(lfg::LFG_OPTION_ENABLE_DUNGEON_FINDER))
        {
            failed.emplace_back(asker, "the dungeon finder is off (DungeonFinder.OptionsMask)");
            continue;
        }

        ++joins;
        std::vector<FinderRole> own;
        for (Player* member : members)
            own.push_back(OwnFinderRole(member));
        std::vector<FinderRole> const roles = FinderRoles(own);
        std::string roleText;
        for (FinderRole const role : roles)
            roleText += role == FinderRole::Tank ? 't' : role == FinderRole::Healer ? 'h' : 'd';
        lfg::LfgDungeonSet dungeons = {entry->row.id};
        sLFGMgr->JoinLfg(members.front(), FinderRoleBit(roles.front()) | lfg::PLAYER_ROLE_LEADER, dungeons, "");
        for (size_t i = 1; i < members.size(); ++i)
            if (IsBot(members[i]))
                sLFGMgr->UpdateRoleCheck(group->GetGUID(), members[i]->GetGUID(), FinderRoleBit(roles[i]));
        lfg::LfgState const state = sLFGMgr->GetState(group->GetGUID());
        LOG_INFO("playerbots",
                 "Group purpose: the dungeon party of {} (group {}) joins the dungeon finder for dungeon {} (map {}), "
                 "join {}, roles {}: finder state {}",
                 NameOf(asker), purpose->group, entry->row.id, entry->mapId, joins, roleText,
                 static_cast<uint32>(state));
        if (state == lfg::LFG_STATE_NONE)
            failed.emplace_back(asker, "the finder refused the join (" + LockOf(members, entry->row.id) + ")");
    }
    for (auto const& [asker, why] : failed)
    {
        LOG_INFO("playerbots", "Group purpose: the dungeon party of {} cannot use the dungeon finder: {}",
                 NameOf(asker), why);
        EndPurpose(asker, EndReason::Failed, SET_OUT_STEP, true);
    }
}

bool GroupPurposeMgr::LeaderInside(uint32 groupId, uint32 map)
{
    Group* group = groupId ? sGroupMgr->GetGroupByGUID(groupId) : nullptr;
    Player* leader = group ? ObjectAccessor::FindConnectedPlayer(group->GetLeaderGUID()) : nullptr;
    return leader && leader->IsInWorld() && !leader->IsBeingTeleported() && leader->GetMapId() == map;
}

// World thread, between map updates (dungeons WD6b): every member of the group as AllInside reads it; empty without
// a group
std::vector<MemberPlace> GroupPurposeMgr::MemberPlaces(uint32 groupId)
{
    std::vector<MemberPlace> places;
    Group* group = groupId ? sGroupMgr->GetGroupByGUID(groupId) : nullptr;
    if (!group)
        return places;

    for (Group::MemberSlot const& slot : group->GetMemberSlots())
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid);
        MemberPlace place;
        place.bot = IsBot(member);
        if (place.bot)
        {
            place.settled = member->IsInWorld() && !member->IsBeingTeleported();
            place.map = member->GetMapId();
            place.instance = member->GetInstanceId();
        }
        places.push_back(place);
    }
    return places;
}

// World thread (dungeons WD6b): the driver started the all-in party's run, RUN_STEP, saved and published; false when
// the asker's party is not all in. Dungeons-2 WE5: the purpose's deadline becomes its kind's running time from now
bool GroupPurposeMgr::NoteRunStarted(uint32 asker)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::NoteRunStarted");
    Purpose const* purpose = _book.ByAsker(asker);
    if (!purpose)
        return false;
    uint32 const runSeconds = RunSeconds(purpose->kind, sPlayerbotAIConfig.Assembly.DungeonRunSeconds);
    if (!_book.RunStarted(asker, Now() + runSeconds))
        return false;

    Save(*purpose);
    Publish();
    LOG_INFO("playerbots", "Group purpose: the driver started the {} run of {} (group {}), {} s to its deadline",
             KindWord(purpose->kind), NameOf(asker), purpose->group, runSeconds);
    // The run is tracked for a stop (WD9c): its map and instance from a member inside
    DungeonRunMgr::Instance().NoteRunStarted(asker, purpose->group);
    return true;
}

void GroupPurposeMgr::NoteRunResumed(uint32 asker, uint32 elapsedSeconds)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::NoteRunResumed");
    Purpose const* purpose = _book.ByAsker(asker);
    if (!purpose || purpose->kind != Kind::Raid)
        return;

    uint32 const now = Now();
    _book.SetDeadline(asker, ResumedDeadline(now, RAID_RUN_SECONDS, elapsedSeconds));
    Save(*purpose);
    Publish();
    LOG_INFO("playerbots", "Group purpose: the raid run of {} (group {}) goes on after a stop, {} s to its deadline",
             NameOf(asker), purpose->group, SecondsLeft(*purpose, now));
}

// World thread (dungeons WD9c): the restore's end of a run, held as a run end is (EndHeldRuns ends the purpose). No
// NoteVisits: a restored run that cannot go on finished nothing in this server run
bool GroupPurposeMgr::HoldRunEnd(uint32 asker, EndReason reason)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::HoldRunEnd");
    Purpose const* purpose = _book.ByAsker(asker);
    if (!purpose || reason == EndReason::None || !_heldEnds.emplace(asker, HeldEnd{reason, Now()}).second)
        return false;
    LOG_INFO("playerbots", "Group purpose: {} of {} (group {}) restore ended {}, held until all are out",
             KindWord(purpose->kind), NameOf(asker), purpose->group, EndWord(reason));
    return true;
}

// World thread: the purpose's online bot members, its group's or the lone asker
std::vector<Player*> GroupPurposeMgr::BotMembers(Purpose const& purpose)
{
    std::vector<Player*> members;
    if (Group* group = purpose.group ? sGroupMgr->GetGroupByGUID(purpose.group) : nullptr)
    {
        for (Group::MemberSlot const& slot : group->GetMemberSlots())
            if (Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid); IsBot(member))
                members.push_back(member);
    }
    else if (Player* alone = ObjectAccessor::FindConnectedPlayer(PlayerGuid(purpose.asker)); IsBot(alone))
        members.push_back(alone);
    return members;
}

// World thread, between map updates: an online bot member of the group stands on a dungeon map or is between maps (a
// teleport out not finished yet). An offline member counts as out
bool GroupPurposeMgr::AnyBotInDungeon(uint32 groupId)
{
    Group* group = groupId ? sGroupMgr->GetGroupByGUID(groupId) : nullptr;
    if (!group)
        return false;

    for (Group::MemberSlot const& slot : group->GetMemberSlots())
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid);
        if (IsBot(member) && InDungeonOrBetween(member))
            return true;
    }
    return false;
}

bool GroupPurposeMgr::QuestOn(uint32 asker, EndReason reason, uint8 step)
{
    Purpose const* held = _book.ByAsker(asker);
    Group* group = held && held->group && reason != EndReason::None ? sGroupMgr->GetGroupByGUID(held->group) : nullptr;
    if (!group || group->GetMembersCount() < 2)
        return false;
    // Dungeons WD26: a dungeon's party goes back to questing only once no bot member stands in a dungeon (a run's end
    // is held until then); at the deadline or the hold's bound with one inside it ends as any party's, whose release
    // takes it out
    Kind const was = held->kind;
    bool const dungeon = was == Kind::Dungeon;
    if ((dungeon && AnyBotInDungeon(held->group)) || !_book.Return(asker))
        return false;

    Purpose const purpose = *_book.ByAsker(asker);
    if (dungeon)
    {
        // What the end of a dungeon purpose drops (EndPurpose), its run's saved row too (WD9c)
        _heldEnds.erase(asker);
        _setOutWaits.erase(asker);
        DungeonQuests::Forget(asker);
        _entries.erase(asker);
        _finderJoins.erase(asker);
        _setOutAt.erase(asker);
        DungeonRunMgr::Instance().NotePurposeEnded(asker);
        // A finished dungeon is reset, so the group's next run of it is a fresh one (WF3)
        if (reason == EndReason::Done)
            ResetAsLeader(group);
        // Dungeons-2 WE5: the group leaves the dungeon finder (a queue, or the dungeon it played: no member stands in
        // it now, so the finder drops it), so its next finder party joins afresh
        sLFGMgr->LeaveLfg(group->GetGUID());
    }
    Save(purpose);
    Publish();
    Emit(purpose, StateWord(State::Ready).data(), 0);
    LootFreeForAll(group);
    LOG_INFO("playerbots", "Group purpose: the {} request of {} ended {}, group {} quests on", KindWord(was),
             NameOf(asker), EndWord(reason), purpose.group);
    // The request ends with the reason (a failed one remembered), as at any purpose end
    AssemblyMgr::Instance().OnPurposeEnded(asker, reason, step);
    // A purpose finished together counts for every bot pair (WS11a), before members leave
    if (reason == EndReason::Done)
        FriendMgr::Instance().AddGoal(purpose.group);
    // The recruits leave by the questing rule's size (WD.32)
    if (dungeon)
        TrimToQuesting(purpose.group, asker);
    // An asker that left the group (its leave cancelled the request) passes the purpose on, as a questing one does
    if (!group->IsMember(PlayerGuid(asker)))
        Reseat(purpose.group, asker);
    return true;
}

void GroupPurposeMgr::TrimToQuesting(uint32 groupId, uint32 asker)
{
    Group* group = sGroupMgr->GetGroupByGUID(groupId);
    if (!group)
        return;

    // The group's member order is the order they joined in a server run; after a restart the core's load order
    std::vector<ObjectGuid> guids;
    std::vector<bool> removable;
    for (Group::MemberSlot const& slot : group->GetMemberSlots())
    {
        guids.push_back(slot.guid);
        Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid);
        bool const bot =
            member ? IsBot(member)
                   : sPlayerbotAIConfig.IsInRandomAccountList(sCharacterCache->GetCharacterAccountIdByGuid(slot.guid));
        removable.push_back(bot && slot.guid.GetCounter() != asker);
    }
    for (size_t const i : GroupPurposeRules::QuestingLeavers(removable, Planner::QuestGroupRules::MAX_MEMBERS))
    {
        Group* still = sGroupMgr->GetGroupByGUID(groupId);
        if (!still || !still->IsMember(guids[i]))
            continue;
        if (Player* member = ObjectAccessor::FindConnectedPlayer(guids[i]))
        {
            GET_PLAYERBOT_AI(member)->LeaveOrDisbandGroup(QUESTING_FULL_WORD);
            continue;
        }
        // A logged-out bot has no session to leave by: the core removes it, as at a release
        EventLog::EmitAt(guids[i].GetCounter(), WorldLogFormat::Place{}, EventLog::EventType::GroupLeave,
                         QUESTING_FULL_WORD, groupId);
        still->RemoveMember(guids[i]);
    }
}

void GroupPurposeMgr::Reseat(uint32 groupId, uint32 asker)
{
    // A group of one is disbanded by the core: its Disband event ends the purpose
    Group* group = sGroupMgr->GetGroupByGUID(groupId);
    if (!group || group->GetMembersCount() < 2 || group->IsMember(PlayerGuid(asker)))
        return;

    uint32 to = group->GetLeaderGUID().GetCounter();
    if (!to || to == asker || !group->IsMember(group->GetLeaderGUID()))
    {
        to = 0;
        for (Group::MemberSlot const& slot : group->GetMemberSlots())
            if (slot.guid.GetCounter() != asker)
            {
                to = slot.guid.GetCounter();
                break;
            }
    }
    if (!_book.Reseat(asker, to))
    {
        LOG_INFO("playerbots", "Group purpose: questing of group {} could not pass from {} to {}", groupId,
                 NameOf(asker), NameOf(to));
        return;
    }

    PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_GROUP_PURPOSE);
    stmt->SetData(0, asker);
    PlayerbotsDatabase.Execute(stmt);
    Save(*_book.ByAsker(to));
    Publish();
    LOG_INFO("playerbots", "Group purpose: questing of group {} passes from {} to {}", groupId, NameOf(asker),
             NameOf(to));
}

// World thread, from Drain and EndPurpose (groups-2 GR12a): the member change against the group's purpose. A company's
// person-left end releases its bots (CompanyRules::Releases); its owner passes as the questing owner does
// (Book::Reseat)
void GroupPurposeMgr::ApplyCompany(uint32 groupId, CompanyRules::Event event)
{
    if (!groupId)
        return;

    Group const* group = sGroupMgr->GetGroupByGUID(groupId);
    CompanyRules::Roster const roster = RosterOf(group);
    Purpose const* held = _book.ByGroup(groupId);
    CompanyRules::Outcome const outcome = CompanyRules::Step(held, event, roster);
    switch (outcome.move)
    {
        case CompanyRules::Move::None:
            // A bot that joins a company is built as its member: no master, its own engines and planner
            if (held && held->kind == Kind::Company && event == CompanyRules::Event::Join)
                RebuildMembers(groupId);
            break;
        case CompanyRules::Move::End:
            EndPurpose(held->asker, outcome.reason, 0, CompanyRules::Releases(outcome));
            break;
        case CompanyRules::Move::Reown:
        {
            uint32 const from = held->asker;
            if (!_book.Reseat(from, outcome.owner))
            {
                LOG_INFO("playerbots", "Group purpose: company of group {} could not pass from {} to {}", groupId,
                         NameOf(from), NameOf(outcome.owner));
                break;
            }
            PlayerbotsDatabasePreparedStatement* stmt =
                PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_GROUP_PURPOSE);
            stmt->SetData(0, from);
            PlayerbotsDatabase.Execute(stmt);
            Save(*_book.ByAsker(outcome.owner));
            Publish();
            LOG_INFO("playerbots", "Group purpose: company of group {} passes from {} to {}", groupId, NameOf(from),
                     NameOf(outcome.owner));
            break;
        }
        case CompanyRules::Move::Replace:
            EndPurpose(held->asker, EndReason::Replaced, 0, false);
            SetCompany(groupId, outcome.owner, outcome.aim);
            break;
        case CompanyRules::Move::Set:
            SetCompany(groupId, outcome.owner, outcome.aim);
            break;
    }

    // The person leads (WS.4): a person who joins a bot-led company takes the lead here, between map updates, never in
    // the hook (it runs inside AddMember). The bot that led keeps its own engines and planner
    if (event != CompanyRules::Event::Join)
        return;
    Purpose const* company = _book.ByGroup(groupId);
    uint32 const lead = CompanyRules::LeadTo(roster);
    Group* led = sGroupMgr->GetGroupByGUID(groupId);
    if (!company || company->kind != Kind::Company || !lead || !led)
        return;
    ObjectGuid const person = PlayerGuid(lead);
    // ChangeLeader refuses an offline member and sends no update itself
    if (!led->IsMember(person) || led->GetLeaderGUID() == person || !ObjectAccessor::FindConnectedPlayer(person))
        return;
    uint32 const from = led->GetLeaderGUID().GetCounter();
    led->ChangeLeader(person);
    led->SendUpdate();
    EmitPerson(lead, EventLog::EventType::GroupJoin, groupId, PERSON_LEAD_WORD);
    LOG_INFO("playerbots", "Group purpose: company of group {} is led by {} (was {})", groupId, NameOf(lead),
             NameOf(from));
}

void GroupPurposeMgr::SetCompany(uint32 groupId, uint32 owner, CompanyRules::Aim const& aim)
{
    Purpose company = CompanyRules::MakeCompany(owner, groupId, aim);
    if (Player* person = ObjectAccessor::FindConnectedPlayer(PlayerGuid(owner)))
    {
        company.map = person->GetMapId();
        company.x = person->GetPositionX();
        company.y = person->GetPositionY();
        company.z = person->GetPositionZ();
    }
    Book::Result const result = _book.Set(company, Now());
    if (result != Book::Result::Ok)
    {
        LOG_ERROR("playerbots", "Group purpose: company of {} for group {} refused ({})", NameOf(owner), groupId,
                  static_cast<uint32>(result));
        return;
    }

    Save(company);
    Publish();
    Emit(company, "set", 0);
    RebuildMembers(groupId);
    LOG_INFO("playerbots", "Group purpose: {} set company for group {}, aim {} {}", NameOf(owner), groupId,
             KindWord(aim.kind), aim.target);
}

// World thread, after the purpose is published (WS1a): a party that existed before its purpose may hold members built
// as followers (a master from an invite or a real player, the grouped engines of a login); each random bot is built
// again as the purpose says: no master (groups-2 GR12a: also none from a person), its own engines and planner. Console
// commands and the world tick run between map updates
void GroupPurposeMgr::RebuildMembers(uint32 groupId)
{
    Group* group = groupId ? sGroupMgr->GetGroupByGUID(groupId) : nullptr;
    if (!group)
        return;

    for (Group::MemberSlot const& slot : group->GetMemberSlots())
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid);
        if (!IsBot(member) || !sRandomPlayerbotMgr.IsRandomBot(member))
            continue;

        PlayerbotAI* botAI = GET_PLAYERBOT_AI(member);
        bool rebuild = false;
        if (botAI->GetMaster())
        {
            botAI->SetMaster(nullptr);
            rebuild = true;
        }
        if (sPlayerbotAIConfig.EnableNewRpgStrategy && !botAI->HasStrategy("new rpg", BOT_STATE_NON_COMBAT))
            rebuild = true;
        if (rebuild)
            botAI->ResetStrategies();
    }
}

void GroupPurposeMgr::Release(uint32 groupId)
{
    Group* group = groupId ? sGroupMgr->GetGroupByGUID(groupId) : nullptr;
    if (!group)
        return;

    // Every bot member leaves in this one call, while each still has its group: the core disbands the group when one
    // member would remain, and a leave queued later would find none (and write no row). A real player stays
    std::vector<PlayerbotAI*> online;
    std::vector<ObjectGuid> offline;
    for (Group::MemberSlot const& slot : group->GetMemberSlots())
    {
        if (Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid))
        {
            if (IsBot(member))
                online.push_back(GET_PLAYERBOT_AI(member));
        }
        else if (sPlayerbotAIConfig.IsInRandomAccountList(sCharacterCache->GetCharacterAccountIdByGuid(slot.guid)))
            offline.push_back(slot.guid);
    }

    for (PlayerbotAI* botAI : online)
        botAI->LeaveOrDisbandGroup("purpose_end");

    // A logged-out bot has no session to leave by: the core removes it here (the group may disband on the way)
    for (ObjectGuid const& guid : offline)
    {
        Group* still = sGroupMgr->GetGroupByGUID(groupId);
        if (!still || !still->IsMember(guid))
            continue;
        EventLog::EmitAt(guid.GetCounter(), WorldLogFormat::Place{}, EventLog::EventType::GroupLeave, "purpose_end",
                         groupId);
        still->RemoveMember(guid);
    }
}

bool GroupPurposeMgr::HandleListCommand(ChatHandler* handler, char const* /*args*/)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::HandleListCommand");
    GroupPurposeMgr& mgr = Instance();
    mgr.Drain();
    uint32 const now = Now();
    std::unordered_set<uint32> seen;
    std::unordered_set<uint32> listed;
    for (auto const& pair : ObjectAccessor::GetPlayers())
    {
        Player* player = pair.second;
        Group* group = player ? player->GetGroup() : nullptr;
        if (!group || !seen.insert(group->GetGUID().GetCounter()).second)
            continue;
        if (!IsBot(ObjectAccessor::FindConnectedPlayer(group->GetLeaderGUID())))
            continue;

        uint32 const id = group->GetGUID().GetCounter();
        listed.insert(id);
        std::string members;
        for (Group::MemberSlot const& slot : group->GetMemberSlots())
            members += (members.empty() ? "" : ",") + slot.name;
        Purpose const* purpose = mgr._book.ByGroup(id);
        handler->PSendSysMessage("GROUP {}: leader {} members {} ({}) {}", id,
                                 NameOf(group->GetLeaderGUID().GetCounter()), group->GetMembersCount(), members,
                                 purpose ? Describe(*purpose, now) : std::string("purpose none"));
    }

    // Purposes of no listed group: a lone asker (group 0) or a group whose leader is offline
    uint32 unlisted = 0;
    for (Purpose const* purpose : mgr._book.All())
    {
        if (purpose->group && listed.count(purpose->group))
            continue;
        ++unlisted;
        handler->PSendSysMessage("GROUP {}: {}", purpose->group, Describe(*purpose, now));
    }

    handler->PSendSysMessage("GROUP list: {} bot-led groups, {} purposes ({} of no listed group)", listed.size(),
                             mgr._book.Size(), unlisted);
    return true;
}

bool GroupPurposeMgr::HandlePurposeCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::HandlePurposeCommand");
    auto const [name, rest] = SplitName(args);
    Player* bot = OnlineBot(handler, name, "purpose");
    if (!bot)
        return false;

    SetOrder order;
    std::string const wrong = ParseSet(rest, order);
    if (!wrong.empty())
    {
        handler->SendErrorMessage("GROUP purpose {}: refused, {}", name, wrong);
        return false;
    }
    if (order.target)
    {
        std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
        if (!catalogue || !catalogue->Find(order.target))
        {
            handler->SendErrorMessage("GROUP purpose {}: refused, no catalogue dungeon {}", name, order.target);
            return false;
        }
    }

    GroupPurposeMgr& mgr = Instance();
    std::string const refused = mgr.Set(bot, order);
    if (!refused.empty())
    {
        handler->SendErrorMessage("GROUP purpose {}: refused, {}", bot->GetName(), refused);
        return false;
    }

    uint32 const asker = bot->GetGUID().GetCounter();
    if (order.target)
    {
        // Dungeons WD6a: a dungeon with a target is complete as the party stands (a lone bot: a test's trip). It is
        // Ready at once and handed over as assembly hands one over, so SetOutParties sets it out at its provisions
        bool const gathering = mgr._book.ByAsker(asker)->state == State::Gathering || mgr.Move(asker, State::Gathering);
        if (!gathering || !mgr.Move(asker, State::Ready) ||
            !mgr.HandOver(asker, sPlayerbotAIConfig.Assembly.DungeonRunSeconds))
        {
            handler->SendErrorMessage("GROUP purpose {}: set, but not made ready", bot->GetName());
            return false;
        }
    }

    Purpose const* purpose = mgr._book.ByAsker(asker);
    handler->PSendSysMessage("GROUP purpose {}: set, group {} {}", bot->GetName(), purpose->group,
                             Describe(*purpose, Now()));
    return true;
}

bool GroupPurposeMgr::HandlePurposeEndCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::HandlePurposeEndCommand");
    auto const [name, rest] = SplitName(args);
    // `done` ends it as finished (the friendship's goal points, WS11a); without a word it is cancelled
    std::vector<std::string_view> const words = Words(rest);
    if (words.size() > 1 || (words.size() == 1 && words[0] != "done"))
    {
        handler->SendErrorMessage("GROUP purpose end: wants <bot> [done]");
        return false;
    }
    EndReason const reason = words.empty() ? EndReason::Cancelled : EndReason::Done;
    // The asker may be offline: its name from the character cache
    Player* online = name.empty() ? nullptr : ObjectAccessor::FindPlayerByName(name);
    ObjectGuid const guid = online ? online->GetGUID() : sCharacterCache->GetCharacterGuidByName(name);
    if (guid.IsEmpty())
    {
        handler->SendErrorMessage("GROUP purpose end {}: refused, no such character", name);
        return false;
    }

    GroupPurposeMgr& mgr = Instance();
    mgr.Drain();
    Purpose const* purpose = mgr._book.ByAsker(guid.GetCounter());
    uint32 const group = purpose ? purpose->group : 0;
    if (!purpose || !mgr.End(guid.GetCounter(), reason))
    {
        handler->SendErrorMessage("GROUP purpose end {}: refused, no live purpose", name);
        return false;
    }

    handler->PSendSysMessage("GROUP purpose end {}: ended {}, group {} released", name, EndWord(reason), group);
    return true;
}

// A test's clock (PvE development WPE40): the bot's live purpose has this many seconds left
bool GroupPurposeMgr::HandlePurposeLeftCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::HandlePurposeLeftCommand");
    auto const [name, rest] = SplitName(args);
    Player* bot = OnlineBot(handler, name, "purpose left");
    if (!bot)
        return false;

    std::vector<std::string_view> const words = Words(rest);
    std::optional<uint32> const seconds = words.size() == 1 ? Acore::StringTo<uint32>(words[0]) : std::nullopt;
    if (!seconds || *seconds > MAX_DEADLINE_SECONDS)
    {
        handler->SendErrorMessage("GROUP purpose left: wants <bot> <seconds>");
        return false;
    }

    GroupPurposeMgr& mgr = Instance();
    mgr.Drain();
    uint32 const asker = bot->GetGUID().GetCounter();
    if (!mgr._book.SetDeadline(asker, Now() + *seconds))
    {
        handler->SendErrorMessage("GROUP purpose left {}: refused, no live purpose with a deadline", name);
        return false;
    }

    Purpose const* purpose = mgr._book.ByAsker(asker);
    mgr.Save(*purpose);
    mgr.Publish();
    handler->PSendSysMessage("GROUP purpose left {}: {}", name, Describe(*purpose, Now()));
    return true;
}

bool GroupPurposeMgr::HandleCheckCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::HandleCheckCommand");
    auto const [name, rest] = SplitName(args);
    // Groups-2 GR12a: leader=<name> (the group's leader) and master=none (the bot's master, as the bridge state reads
    // it) are the company's words; the others are the rules' (ParseCheck)
    std::string leaderWant;
    bool masterNone = false;
    std::string ruleWords;
    for (std::string_view const word : Words(rest))
    {
        if (word.rfind("leader=", 0) == 0)
            leaderWant = std::string(word.substr(7));
        else if (word == "master=none")
            masterNone = true;
        else
            ruleWords += (ruleWords.empty() ? "" : " ") + std::string(word);
    }
    CheckWants wants;
    if (!ParseCheck(ruleWords, wants))
    {
        handler->SendErrorMessage(CHECK_USAGE);
        return false;
    }

    Player* bot = OnlineBot(handler, name, "check");
    if (!bot)
        return false;

    GroupPurposeMgr& mgr = Instance();
    mgr.Drain();
    Group* group = bot->GetGroup();
    uint32 const id = group ? group->GetGUID().GetCounter() : 0;
    uint32 const members = group ? group->GetMembersCount() : 0;
    Purpose const* purpose = mgr._book.ByGroup(id);
    if (!purpose)
        purpose = mgr._book.ByAsker(bot->GetGUID().GetCounter());

    // The online members by spec (the bot alone without a group)
    RoleCount roles;
    auto const count = [&roles](Player* member)
    {
        if (PlayerbotAI::IsTank(member, true))
            ++roles.tanks;
        else if (PlayerbotAI::IsHeal(member, true))
            ++roles.healers;
        else
            ++roles.damage;
    };
    if (group)
    {
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            if (Player* member = ref->GetSource())
                count(member);
    }
    else
        count(bot);

    std::string const facts =
        Acore::StringFormat("members {} group {} roles {} {}", members, id, RoleText(roles),
                            purpose ? Describe(*purpose, Now()) : std::string("purpose none state none"));
    std::string gaps = CheckGaps(wants, members, purpose, roles);
    auto const gap = [&gaps](std::string const& part) { gaps += gaps.empty() ? part : "; " + part; };
    std::string const leader = group ? NameOf(group->GetLeaderGUID().GetCounter()) : std::string("none");
    if (!leaderWant.empty() && leader != leaderWant)
        gap("leader want " + leaderWant + " got " + leader);
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    Player* const master = botAI ? botAI->GetMaster() : nullptr;
    if (masterNone && master)
        gap("master want none got " + master->GetName());
    std::string const reply = gaps.empty()
                                  ? Acore::StringFormat("FIXTURE check {}: ok, {}", bot->GetName(), facts)
                                  : Acore::StringFormat("FIXTURE check {}: gap, {}; {}", bot->GetName(), gaps, facts);
    LOG_INFO("playerbots", "{}", reply);
    handler->SendSysMessage(reply);
    return true;
}

void AddSC_group_purpose() { new GroupPurposeGroupScript(); }
