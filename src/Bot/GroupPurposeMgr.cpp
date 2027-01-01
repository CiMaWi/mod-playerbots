/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GroupPurposeMgr.h"

#include <algorithm>
#include <array>
#include <bit>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

#include "AssemblyConfig.h"
#include "AssemblyMgr.h"
#include "AssemblyRules.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "CompanyWishes.h"
#include "DBCStores.h"
#include "DisableMgr.h"
#include "DungeonAsk.h"
#include "DungeonCatalog.h"
#include "DungeonCompanyRules.h"
#include "DungeonQuests.h"
#include "DungeonRunMgr.h"
#include "DungeonVisits.h"
#include "DungeonWishRules.h"
#include "EventLog.h"
#include "FriendMgr.h"
#include "GameTime.h"
#include "Group.h"
#include "GroupMembers.h"
#include "GroupMgr.h"
#include "GroupProvisions.h"
#include "GroupScript.h"
#include "InstanceSaveMgr.h"
#include "LFGMgr.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotTextMgr.h"
#include "Playerbots.h"
#include "PlayerbotsDatabase.h"
#include "QuestGroupBoard.h"
#include "QuestGroupConfig.h"
#include "QuestGroupRules.h"
#include "QuestIndex.h"
#include "RandomPlayerbotMgr.h"
#include "SharedDefines.h"
#include "StarterMgr.h"
#include "StringConvert.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldPacket.h"

using namespace GroupPurposeRules;
using PartyRecord::Find;
using PartyRecord::Persons;
using PartyRecord::PersonsOf;

namespace
{
// The published view: swapped whole at every change, readers keep theirs
Planner::SharedSlot<GroupPurposeMgr::View> viewSlot;

constexpr uint32 PASS_MS = 1000;
constexpr char const* CHECK_USAGE =
    "GROUP check: wants <bot> members=N purpose=<kind>|none state=<state> roles=<tanks>/<healers>/<damage> "
    "inside=<map>/<n> leader=<name> loot=free|round|master|group|need master=none finder=<finder state> "
    "role=<finder role>";

uint32 Now() { return static_cast<uint32>(GameTime::GetGameTime().count()); }

char const* LootWord(LootMethod method)
{
    switch (method)
    {
        case FREE_FOR_ALL:
            return "free";
        case ROUND_ROBIN:
            return "round";
        case MASTER_LOOT:
            return "master";
        case NEED_BEFORE_GREED:
            return "need";
        default:
            return "group";
    }
}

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

// A bot told to "wait here", by the bridge or by the chat command
bool WaitsHere(Player* player)
{
    return IsBot(player) && GET_PLAYERBOT_AI(player)->HasStrategy("stay", BOT_STATE_NON_COMBAT);
}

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

// Groups-3 GC19: while a person leads the loot method is the person's
void SetLoot(Group* group, LootMethod method)
{
    CompanyRules::Roster const roster = GroupPurposeMgr::RosterOf(group);
    if (std::any_of(roster.begin(), roster.end(), [](CompanyRules::Member const& member)
                    { return member.leader && member.who == CompanyRules::Who::Person; }))
        return;

    group->SetLootMethod(method);
    group->SendUpdate();
}

// WS.27: a questing group loots free for all, so a member's tagged kill and its loot are open to every member (the
// core stores group loot at a group's creation and after a restart)
void LootFreeForAll(Group* group) { SetLoot(group, FREE_FOR_ALL); }

// Dungeons WD26: a questing group's dungeon loots as a party assembly made does (the core's group loot at a group's
// creation), so its run rolls for its drops as any party's; back to questing it loots free for all again (QuestOn)
void LootAsParty(Group* group) { SetLoot(group, GROUP_LOOT); }

// Dungeons WD26: the `GroupLeave` cause of a recruit that leaves a questing group back from a dungeon above the
// questing rule's four members
constexpr char const* QUESTING_FULL_WORD = "full";

// Groups-2 GR12a: the `GroupJoin` and `GroupLeave` cause of a person's own row; `leader` when a bot-led company passes
// its lead to the person
constexpr char const* PERSON_WORD = "person";
constexpr char const* PERSON_LEAD_WORD = "leader";

// Groups-3 GC9: the `DungeonRun` row of a company's member that stays outside its dungeon and what it says, by Answer.
// A line names the place's kind, never what is inside (GC.11)
struct StayWords
{
    char const* row;
    char const* text;
    char const* fallback;
};
constexpr std::array<StayWords, 4> STAY_WORDS = {{
    {"", "", ""},
    {"answer level", "dungeon_company_level", "That one is not for my level. I'll wait outside."},
    {"answer no_way", "dungeon_company_no_way", "I don't find a way in there on foot. I'll wait outside."},
    {"answer not_there", "dungeon_company_not_there", "We can't take that place on. I'll wait outside."},
}};

// World thread: the member's row, and its line to the person in the party's chat when it speaks
void SayStays(Player* member, uint32 map, uint32 dungeon, DungeonCompanyRules::Answer answer, bool speaks)
{
    StayWords const& words = STAY_WORDS[static_cast<size_t>(answer)];
    EventLog::DungeonRun(member, map, words.row, dungeon);
    if (speaks)
        GET_PLAYERBOT_AI(member)->SayToParty(
            PlayerbotTextMgr::instance().GetBotTextOrDefault(words.text, words.fallback, {}));
}

DungeonCatalog::Team TeamOf(Player const* member)
{
    return member->GetTeamId() == TEAM_HORDE ? DungeonCatalog::Team::Horde : DungeonCatalog::Team::Alliance;
}

// The member's answer to the dungeon (DungeonCompanyRules::Judge). The way is the catalogue's: straight at the member's
// speed on the entrance's map, 0 from another map; the trip itself may still find none (QueueNoWay)
DungeonCompanyRules::Answer AnswerOf(Player const* member, DungeonCatalog::Entry const& entry)
{
    float walkMinutes = -1.0f;
    if (entry.ReachOf(TeamOf(member)) != DungeonCatalog::Reach::Finder)
        walkMinutes = member->GetMapId() == entry.outsideMapId ? member->GetExactDist2d(entry.x, entry.y) /
                                                                     std::max(member->GetSpeed(MOVE_RUN), 1.0f) / 60.0f
                                                               : 0.0f;
    bool const tierOpen = !sDisableMgr->IsDisabledFor(DISABLE_TYPE_MAP, entry.mapId, nullptr);
    DungeonWish::Dungeon const dungeon = DungeonCatalog::ToWish(entry, TeamOf(member), tierOpen, walkMinutes);
    // A normal five-player dungeon binds nobody beyond its run (DungeonOffer)
    return DungeonCompanyRules::Judge(&dungeon, member->GetLevel(), false, DungeonWish::Tuning());
}

// The dungeon's worth to a member that goes (DungeonWish::JoinerWorth), which picks the asker only: a first visit and
// the dungeon's quests in its log. The planner's snapshot, with its gear and takeable quests, is not on this thread
float WorthOf(Player* member, DungeonCatalog::Entry const& entry)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    std::vector<DungeonWish::DungeonQuest> quests;
    if (index)
        for (uint32 const id : entry.quests)
            if (QuestStatus const status = member->GetQuestStatus(id);
                status == QUEST_STATUS_INCOMPLETE || status == QUEST_STATUS_COMPLETE)
                if (Planner::QuestRecord const* record = index->Find(id))
                    quests.push_back({record, 0, 0.0f});

    DungeonWish::Bot facts;
    facts.level = member->GetLevel();
    facts.firstVisit = !DungeonVisits::Finished(member->GetGUID().GetCounter(), entry.row.id);
    facts.quests = quests;
    DungeonWish::Dungeon const dungeon = DungeonCatalog::ToWish(entry, TeamOf(member), true, 0.0f);
    return DungeonWish::JoinerWorth(dungeon, facts, false, DungeonWish::Tuning());
}

// The dungeon of the map; of several wings the one whose entrance puts a player nearest to the place
DungeonCatalog::Entry const* WingAt(DungeonCatalog::Catalogue const& catalogue, Player const* person)
{
    DungeonCatalog::Entry const* wing = nullptr;
    float nearest = 0.0f;
    for (DungeonCatalog::Entry const& entry : catalogue.entries)
    {
        if (entry.mapId != person->GetMapId())
            continue;
        float const yards = person->GetExactDist(entry.insideX, entry.insideY, entry.insideZ);
        if (!wing || yards < nearest)
        {
            wing = &entry;
            nearest = yards;
        }
    }
    return wing;
}

// World thread: a person of the group stands on the map
bool PersonOnMap(Group const* group, uint32 map)
{
    for (Group::MemberSlot const& slot : group->GetMemberSlots())
        if (Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid);
            member && member->IsInWorld() && !member->IsBeingTeleported() && member->GetMapId() == map &&
            GroupPurposeMgr::WhoIs(member) == CompanyRules::Who::Person)
            return true;
    return false;
}

// Groups-3 GC16: the person's pace as the driver's rest bars judge a bot (DcPartyState: 90 % health and 75 % mana at
// most, the config's caps), where it stands beside the bots, and whether it sits to eat or drink. inside: on the map
template <typename Inside>
void NotePace(Player const* user, DungeonCompanyRules::Party const& members, uint32 first, Inside const& inside,
              DungeonCompanyRules::Look& look)
{
    float const hp = std::min(90.0f, static_cast<float>(sPlayerbotAIConfig.AlmostFullHealth));
    float const mp = std::min(75.0f, static_cast<float>(sPlayerbotAIConfig.HighMana));
    look.userLow = user->GetHealthPct() < hp || (user->getPowerType() == POWER_MANA && user->GetMaxPower(POWER_MANA) &&
                                                 user->GetPowerPct(POWER_MANA) < mp);
    look.userEats = !user->IsStandState();
    bool anyBot = false;
    bool inReach = false;
    for (DungeonCompanyRules::Member const& member : members)
    {
        if (member.who == CompanyRules::Who::Person || member.waits)
            continue;

        Player const* bot = ObjectAccessor::FindConnectedPlayer(PlayerGuid(member.guid));
        if (!inside(bot) || !bot->IsAlive())
            continue;

        anyBot = true;
        float const yards = user->GetExactDist(bot);
        inReach = inReach || yards <= DungeonCompanyRules::NEAR_YARDS;
        if (member.guid == first)
            look.userBeside = !user->isMoving() && yards <= DungeonCompanyRules::BESIDE_YARDS;
    }
    look.userNear = inReach || !anyBot;
}

// The encounters down in the party's instance. By a member's bind: after a wipe the whole party may have released
uint32 KillMask(Group const* group, DungeonCompanyRules::Party const& members, uint32 map)
{
    for (DungeonCompanyRules::Member const& member : members)
        if (InstancePlayerBind const* bind =
                sInstanceSaveMgr->PlayerGetBoundInstance(PlayerGuid(member.guid), map, group->GetDungeonDifficulty());
            bind && bind->save)
            return bind->save->GetCompletedEncounterMask();
    return 0;
}

// Groups-3 GC18: the encounter that ends the dungeon (instance_encounters.lastEncounterDungeon, by the wing's own id in
// the finder, which is the catalogue's) is down
bool LastBossDown(Group const* group, DungeonCatalog::Entry const& entry, uint32 killMask)
{
    DungeonEncounterList const* encounters =
        killMask ? sObjectMgr->GetDungeonEncounterList(entry.mapId, group->GetDungeonDifficulty()) : nullptr;
    return encounters && std::any_of(encounters->begin(), encounters->end(),
                                     [&entry, killMask](DungeonEncounter const* encounter)
                                     {
                                         return encounter->lastEncounterDungeon == entry.row.id &&
                                                (killMask & (1u << encounter->dbcEntry->encounterIndex));
                                     });
}

DungeonCompanyRules::Entry EntryFactsOf(GroupPurposeMgr::ViewEntry const& purpose, Player const* bot)
{
    DungeonCompanyRules::Entry entry;
    entry.withPerson = purpose.withPerson;
    entry.kind = purpose.kind;
    entry.state = purpose.state;
    entry.step = purpose.step;
    entry.dungeonMap = GroupPurposeMgr::DungeonMapOf(purpose);
    entry.botMap = bot->GetMapId();
    entry.personInside = purpose.personInside;
    entry.goes =
        std::find(purpose.stays.begin(), purpose.stays.end(), bot->GetGUID().GetCounter()) == purpose.stays.end();
    entry.ending = purpose.ending;
    entry.byFinder = purpose.byFinder;
    Group const* group = bot->GetGroup();
    entry.leads = !group || group->GetLeaderGUID() == bot->GetGUID();
    entry.leaderIn = purpose.leaderIn;
    return entry;
}

// World thread (groups-3 GC12): the dungeon finder took the group to a dungeon on this map
bool FinderTookIn(Group const* group, uint32 map)
{
    return group->isLFGGroup() && sLFGMgr->GetDungeonMapId(group->GetGUID()) == map;
}

// LfgState's words for `group check`
constexpr std::array<std::string_view, 8> FINDER_STATE_WORDS = {"none", "rolecheck", "queued",   "proposal",
                                                                "boot", "dungeon",   "finished", "raid"};
std::string_view FinderStateWord(lfg::LfgState state)
{
    size_t const at = static_cast<size_t>(state);
    return at < FINDER_STATE_WORDS.size() ? FINDER_STATE_WORDS[at] : "unknown";
}

std::string_view FinderRoleWord(uint8 roles)
{
    switch (roles & ~lfg::PLAYER_ROLE_LEADER)
    {
        case lfg::PLAYER_ROLE_TANK:
            return "tank";
        case lfg::PLAYER_ROLE_HEALER:
            return "healer";
        case lfg::PLAYER_ROLE_DAMAGE:
            return "damage";
        default:
            return "none";
    }
}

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
    // leave that passes no bot code: its row comes from here. Other removals pass the bots' own leave (GroupMembers,
    // LeaveOrDisbandGroup) or the core's own paths (tests, PvP instances, assembly's cannot_come), which write their
    // own row or none
    void OnRemoveMember(Group* group, ObjectGuid guid, RemoveMethod method, ObjectGuid /*kicker*/,
                        char const* /*reason*/) override
    {
        PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr OnRemoveMember");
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
        PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr OnDisband");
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
            purpose.word = fields[13].Get<uint8>();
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
        StartRuns();
        return;
    }

    std::vector<uint32> askers;
    if (_checkGroups)
    {
        // The first pass after the start: a stored purpose whose group did not survive ends, before a reused id
        // could inherit it (groups are loaded by now)
        _checkGroups = false;
        std::vector<uint32> persons;
        for (Purpose const* purpose : _book.All())
        {
            if (!purpose->group)
                continue;
            Group* const party = sGroupMgr->GetGroupByGUID(purpose->group);
            if (!party)
                askers.push_back(purpose->asker);
            else if (purpose->kind == Kind::Questing)
                LootFreeForAll(party);
            else if (purpose->kind == Kind::Dungeon && CompanyRules::FirstPerson(RosterOf(party)))
                persons.push_back(purpose->group);
        }
        for (uint32 const asker : askers)
            EndPurpose(asker, EndReason::Cancelled, 0, false);
        for (uint32 const group : persons)
        {
            // Groups-3 GC19: its run was not saved over the stop. It begins anew at the person's entry and word
            uint32 const asker = _book.ByGroup(group)->asker;
            bool const ran = _book.RunStopped(asker, Now() + sPlayerbotAIConfig.Assembly.DungeonRunSeconds);
            Purpose const& purpose = *_book.ByAsker(asker);
            if (ran)
            {
                _book.SetWord(asker,
                              DungeonCompanyRules::Packed(DungeonCompanyRules::After(
                                  DungeonCompanyRules::Unpacked(purpose.word), DungeonCompanyRules::Heard::Stop)));
                LOG_INFO("playerbots", "Group purpose: the dungeon run of {} (group {}) waits for its person anew",
                         NameOf(asker), group);
            }
            Save(purpose);
            Publish();
            ApplyDungeon(group);
        }
    }

    WatchPersons(Now());
    EndHeldRuns(Now());
    SetOutParties(Now());
    JoinFinderParties();
    NoteEntries(Now());
    EndRaids(Now());
    std::vector<uint32> const raids = _book.ReadyRaids();
    for (uint32 const asker : _book.Due(Now()))
    {
        // EndRaids judges a raid
        if (std::binary_search(raids.begin(), raids.end(), asker))
            continue;
        Persons const* party = PersonsOf(_parties, _book.ByAsker(asker));
        bool const personWaits = party && DungeonCompanyRules::DeadlineWaits(party->watch);
        if (GroupPurposeRules::EndsAtDeadline(DungeonRunMgr::Instance().AwaitsRestore(asker), personWaits))
            EndPurpose(asker, EndReason::Deadline, 0, true);
    }
    StartRuns();
}

// World thread, once a second: the driver's run control for every Ready dungeon or raid party, and the start of one
// that is all in, tried again at the next pass while refused (NoteStartRefused ends a party of bots whose refusal
// lasts). A person hears of an unbroken refusal once. Without a driver that starts: nothing
void GroupPurposeMgr::StartRuns()
{
    DungeonRunMgr& runs = DungeonRunMgr::Instance();
    DungeonRunMgr::DriverHooks const& driver = runs.Driver();
    if (!driver.sweep || !driver.control || !driver.start)
        return;

    std::shared_ptr<View const> const view = CurrentView();
    driver.sweep(view.get());
    // A server stop is prepared or saved (dungeons WD9d): no run starts
    if (!view || !runs.MayStartRuns())
        return;

    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    std::vector<uint32> started;
    for (auto const& [groupId, party] : view->byGroup)
    {
        bool refused = false;
        if (EntersInstance(party.kind) && party.state == State::Ready && driver.control(groupId, party) &&
            !EndHeld(party.asker))
        {
            Player* member = nullptr;
            if (Group* const group = sGroupMgr->GetGroupByGUID(groupId))
                for (GroupReference* ref = group->GetFirstMember(); ref && !member; ref = ref->next())
                    if (Player* const candidate = ref->GetSource(); candidate && candidate->IsInWorld())
                        member = candidate;
            DungeonCatalog::Entry const* const entry =
                catalogue && party.target ? catalogue->FindAny(party.target) : nullptr;
            DungeonRunMgr::StartAnswer const answer =
                member ? driver.start(member, entry ? entry->row.wing : std::string())
                       : DungeonRunMgr::StartAnswer{false, GroupPurposeRules::StartWord::NotInWorld,
                                                    "refused: no member in world"};
            if (answer.started)
            {
                started.push_back(party.asker);
                LOG_INFO("playerbots", "Group purpose: the {} party of {} (group {}) is all in, {}",
                         KindWord(party.kind), NameOf(party.asker), groupId, answer.text);
            }
            else
            {
                refused = true;
                if (NoteStartRefused(party.asker, answer.word))
                    LOG_WARN("playerbots",
                             "Group purpose: the {} party of {} (group {}) is all in, the start {} (tried again every "
                             "second)",
                             KindWord(party.kind), NameOf(party.asker), groupId, answer.text);
            }
        }

        PartyRecord::Record* const record = Find(_parties, party.asker);
        if (!record)
            continue;
        if (refused && !record->refusalTold && party.withPerson)
            SayNeedsYou(groupId);
        record->refusalTold = refused;
    }
    // After the walk: a start publishes a new view
    for (uint32 const asker : started)
        NoteRunStarted(asker);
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

CompanyRules::AimReply GroupPurposeMgr::DungeonReply(Group const* group, uint32 dungeon, uint32 bot)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::DungeonReply");
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    DungeonCatalog::Entry const* const entry = catalogue ? catalogue->Find(dungeon) : nullptr;
    if (!entry)
        return CompanyRules::AimReply::NotThere;

    std::vector<std::pair<uint32, DungeonCompanyRules::Answer>> answers;
    for (Group::MemberSlot const& slot : group->GetMemberSlots())
        if (Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid);
            member && WhoIs(member) == CompanyRules::Who::RandomBot)
            answers.emplace_back(slot.guid.GetCounter(), AnswerOf(member, *entry));
    return DungeonCompanyRules::CompanyReply(answers, bot);
}

bool GroupPurposeMgr::NamesAgain(Purpose const& purpose) const
{
    Persons const* party = PersonsOf(_parties, &purpose);
    return party && DungeonCompanyRules::NamesAgain(purpose, party->inside, EndHeld(purpose.asker));
}

bool GroupPurposeMgr::NameDungeon(uint32 groupId, uint32 dungeon)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::NameDungeon");
    Drain();
    Group* group = sGroupMgr->GetGroupByGUID(groupId);
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    DungeonCatalog::Entry const* const entry = catalogue ? catalogue->Find(dungeon) : nullptr;
    if (!group || !entry || group->isRaidGroup() || group->GetMembersCount() > MAXGROUPSIZE)
        return false;

    Purpose const* held = _book.ByGroup(groupId);
    if (held && NamesAgain(*held))
    {
        // Its seats are sought already
        if (held->target == dungeon && DungeonCompanyRules::SeeksSeats(*held))
            return true;
        // The group is a company again, which goes to the new one
        EndPurpose(held->asker, EndReason::Cancelled, 0, true);
        held = _book.ByGroup(groupId);
    }
    if (!held || held->kind != Kind::Company)
        return false;

    // The person is inside already: its word is its arrival
    for (Group::MemberSlot const& slot : group->GetMemberSlots())
        if (Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid);
            member && member->IsInWorld() && !member->IsBeingTeleported() && member->GetMapId() == entry->mapId &&
            WhoIs(member) == CompanyRules::Who::Person)
        {
            WalkIn(groupId, slot.guid.GetCounter(), entry->mapId);
            Purpose const* walked = _book.ByGroup(groupId);
            return walked && walked->kind == Kind::Dungeon;
        }

    Persons party;
    JudgeMembers(group, entry->mapId, entry, party);
    DungeonCompanyRules::Party const members = PartyOf(group, entry, party);
    DungeonCompanyRules::Outcome const outcome =
        DungeonCompanyRules::Transition(held, DungeonCompanyRules::Event::Asked, members);
    Player* asker = outcome.asker ? ObjectAccessor::FindConnectedPlayer(PlayerGuid(outcome.asker)) : nullptr;
    if (outcome.move != DungeonCompanyRules::Move::Reopen || !IsBot(asker))
        return false;

    DungeonWish::Dungeon const wish = DungeonCatalog::ToWish(*entry, TeamOf(asker), true, 0.0f);
    AssemblyRules::Request seats;
    seats.steps = AssemblyRules::STEP_MASK;
    seats.slots = DungeonCompanyRules::OpenSeats(members, wish.minLevel, wish.maxLevel);
    bool const asks = !seats.slots.empty();
    DungeonCatalog::Meeting const meeting = DungeonAsk::MeetingFor(asker, *entry);
    uint32 const now = Now();
    uint32 const owner = held->asker;
    Purpose request;
    request.asker = outcome.asker;
    request.kind = Kind::Dungeon;
    request.map = meeting.mapId;
    request.x = meeting.x;
    request.y = meeting.y;
    request.z = meeting.z;
    request.target = dungeon;
    // The run's bound from the start: the party waits for its person (assembly's request has its own deadline)
    request.deadline = now + sPlayerbotAIConfig.Assembly.DungeonRunSeconds;
    if (asks)
    {
        request.needs = AssemblyRules::FormatNeeds(seats);
        request.step = static_cast<uint8>(AssemblyRules::FirstStep(seats.steps));
    }
    if (!_book.Reopen(owner, request, now))
    {
        LOG_ERROR("playerbots", "Group purpose: company of group {} could not become the dungeon party of {}", groupId,
                  NameOf(outcome.asker));
        return false;
    }
    // Nobody to seek: Ready as a hand-over leaves it, and each member that goes walks to the meeting place
    if (!asks)
    {
        _book.Move(outcome.asker, State::Gathering);
        _book.Move(outcome.asker, State::Ready);
    }

    _parties[outcome.asker].persons = std::move(party);
    Purpose const purpose = *_book.ByAsker(outcome.asker);
    DeleteRow(owner);
    Save(purpose);
    SeeParty(groupId);
    Publish();
    LootAsParty(group);
    Emit(purpose, "set", SecondsLeft(purpose, now));
    LOG_INFO("playerbots", "Group purpose: company of group {} names dungeon {}, {} asks for {} seats", groupId,
             dungeon, NameOf(outcome.asker), seats.slots.size());
    PassLead(groupId, outcome.leadTo);
    if (asks && !AssemblyMgr::Instance().AskSeats(asker, std::move(seats)))
    {
        LOG_ERROR("playerbots", "Group purpose: {} could not ask for the seats of dungeon {}", NameOf(outcome.asker),
                  dungeon);
        EndPurpose(outcome.asker, EndReason::Cancelled, 0, true);
        return false;
    }
    return true;
}

bool GroupPurposeMgr::KeepDungeon(uint32 asker)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::KeepDungeon");
    Purpose const* held = _book.ByAsker(asker);
    if (!held || !DungeonCompanyRules::SeeksSeats(*held) || !PersonsOf(_parties, held))
        return false;

    uint32 const groupId = held->group;
    if (held->state == State::Assembling)
        Move(asker, State::Gathering);
    Move(asker, State::Ready);
    AssemblyMgr::Instance().HandOverOpen(asker);
    // An asker that left passes the purpose on, which waited for the search's end
    ApplyDungeon(groupId);
    SayOpenSeats(groupId);
    return true;
}

void GroupPurposeMgr::SayOpenSeats(uint32 groupId)
{
    Purpose const* held = _book.ByGroup(groupId);
    Group const* group = held && held->kind == Kind::Dungeon ? sGroupMgr->GetGroupByGUID(groupId) : nullptr;
    Persons const* party = PersonsOf(_parties, held);
    Player* asker = group ? ObjectAccessor::FindConnectedPlayer(PlayerGuid(held->asker)) : nullptr;
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    DungeonCatalog::Entry const* const entry = group && catalogue ? catalogue->Find(held->target) : nullptr;
    if (!entry || !IsBot(asker) || !party || party->inside)
        return;

    DungeonWish::Dungeon const wish = DungeonCatalog::ToWish(*entry, TeamOf(asker), true, 0.0f);
    if (DungeonCompanyRules::OpenSeats(PartyOf(group, entry, *party), wish.minLevel, wish.maxLevel).empty())
        return;
    EventLog::DungeonRun(asker, entry->mapId, "answer seats", entry->row.id);
    GET_PLAYERBOT_AI(asker)->SayToParty(PlayerbotTextMgr::instance().GetBotTextOrDefault(
        "dungeon_company_seats", "I can't find anyone else for it. We can go in as we are, your call.", {}));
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

    // Its person was of the group let go
    if (PartyRecord::Record* record = Find(_parties, asker))
        record->persons.reset();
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

DungeonCompanyRules::Facts GroupPurposeMgr::RunFactsOf(uint32 group) const
{
    std::shared_ptr<View const> const view = CurrentView();
    auto const found = view->byGroup.find(group);
    return found != view->byGroup.end() ? found->second.run : DungeonCompanyRules::Facts{};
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
    return DungeonCompanyRules::GoesInWithPerson(EntryFactsOf(purpose, bot));
}

bool GroupPurposeMgr::Meets(ViewEntry const& purpose, Player const* bot)
{
    return DungeonCompanyRules::MeetsWithPerson(EntryFactsOf(purpose, bot));
}

State GroupPurposeMgr::PlannedState(ViewEntry const& purpose, Player const* bot)
{
    return DungeonCompanyRules::PlannedState(EntryFactsOf(purpose, bot));
}

WayIn GroupPurposeMgr::WayInOf(ViewEntry const& purpose, Player const* bot, bool finder)
{
    return DungeonCompanyRules::WayInOf(EntryFactsOf(purpose, bot), finder);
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

void GroupPurposeMgr::NotePersonArrived(Player* player)
{
    Group const* group = player->GetGroup();
    Map const* map = player->FindMap();
    if (!group || !map || !map->IsDungeon())
        return;
    std::optional<ViewEntry> const purpose = PurposeOf(player);
    bool const follows = purpose && (purpose->kind == Kind::Company ||
                                     (purpose->kind == Kind::Dungeon && purpose->withPerson && group->isLFGGroup()));
    if (!follows || WhoIs(player) != CompanyRules::Who::Person)
        return;

    Push({HookKind::PersonArrived, group->GetGUID().GetCounter(), player->GetGUID().GetCounter(), map->GetId()});
}

void GroupPurposeMgr::QueueNoWay(uint32 group, uint32 member) { Push({HookKind::NoWay, group, member}); }

void GroupPurposeMgr::QueueDoorRefused(uint32 group, uint32 member) { Push({HookKind::DoorRefused, group, member}); }

bool GroupPurposeMgr::QueueRoleCheck(Player* bot)
{
    Group const* group = bot->GetGroup();
    std::optional<ViewEntry> const purpose = group && !IsSelfBot(bot) ? PurposeOf(bot) : std::nullopt;
    if (!purpose || !purpose->group || (purpose->kind != Kind::Company && !purpose->withPerson))
        return false;

    Push({HookKind::RoleCheck, purpose->group, bot->GetGUID().GetCounter()});
    return true;
}

void GroupPurposeMgr::NoteRaiseOffered(Player* player)
{
    if (IsPersonPlayer(player))
        _raises.Offered(player->GetGUID().GetRawValue());
}

void GroupPurposeMgr::NoteDied(Player const* player) { _raises.Died(player->GetGUID().GetRawValue()); }

bool GroupPurposeMgr::HadItsRaise(Player const* member) const
{
    Group const* group = member->GetGroup();
    bool const withPerson = group && RunFactsOf(group->GetGUID().GetCounter()).withPerson;
    return _raises.Spent(member->GetGUID().GetRawValue(), withPerson);
}

void GroupPurposeMgr::NoteReadyCheck(Player* person, WorldPacket const& packet)
{
    constexpr size_t GUID_SIZE = sizeof(uint64);
    if (packet.size() < GUID_SIZE)
        return;
    bool const answer = packet.GetOpcode() == MSG_RAID_READY_CHECK_CONFIRM;
    if ((!answer && packet.GetOpcode() != MSG_RAID_READY_CHECK) || (answer && packet.size() < GUID_SIZE + 1))
        return;
    Group const* group = person->GetGroup();
    ObjectGuid const member(packet.read<uint64>(0));
    // Another's check is that member's word
    if (!group || (!answer && member != person->GetGUID()) || !IsPersonPlayer(person))
        return;

    Push({answer ? HookKind::ReadyAnswer : HookKind::ReadyOpened, group->GetGUID().GetCounter(), member.GetCounter(),
          answer && packet.read<uint8>(GUID_SIZE) ? 1u : 0u});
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
                    PartyRecord::Record const* record = Find(_parties, purpose->asker);
                    EndPurpose(purpose->asker,
                               record && record->heldEnd ? record->heldEnd->reason : DisbandReason(purpose->kind), 0,
                               false);
                }
                break;
            case HookKind::RunDone:
            case HookKind::RunFailed:
            case HookKind::RunStuck:
            {
                Purpose const* purpose = _book.ByGroup(event.group);
                if (!purpose || !TakesRunEnd(purpose->kind))
                    break;
                EndReason const reason =
                    event.kind == HookKind::RunStuck ? EndReason::Stuck : RunEndReason(event.kind == HookKind::RunDone);
                // Nobody goes in behind its person any more
                if (NoteRunEnd(*purpose, reason) && PersonsOf(_parties, purpose))
                    Publish();
                break;
            }
            case HookKind::PersonArrived:
                WalkIn(event.group, event.member, event.map);
                break;
            case HookKind::RoleCheck:
                AnswerRoleCheck(event.group);
                break;
            case HookKind::ReadyOpened:
                if (Persons* party = PersonsOf(_parties, _book.ByGroup(event.group)))
                    party->readyCheck = {event.member, {}};
                break;
            case HookKind::ReadyAnswer:
            {
                Persons* party = PersonsOf(_parties, _book.ByGroup(event.group));
                Group const* group = party ? sGroupMgr->GetGroupByGUID(event.group) : nullptr;
                if (group && DungeonCompanyRules::AllReady(party->readyCheck, PartyOf(group, nullptr, *party),
                                                           event.member, event.map != 0))
                    HearPerson(event.group, DungeonCompanyRules::Heard::ReadyCheck);
                break;
            }
            case HookKind::DoorRefused:
            {
                Purpose const* purpose = _book.ByGroup(event.group);
                if (!purpose)
                    break;
                GroupPurposeRules::DoorMove const move = GroupPurposeRules::DoorRefusalMove(
                    purpose->kind, purpose->step, PersonsOf(_parties, purpose) != nullptr);
                if (move == GroupPurposeRules::DoorMove::EndsParty)
                    EndPurpose(purpose->asker, EndReason::NeverIn, 0, true);
                if (move != GroupPurposeRules::DoorMove::StaysOutside)
                    break;
                [[fallthrough]];
            }
            case HookKind::NoWay:
            {
                // Only a company's member may stay outside; a party bots made ends at its entry bound as before
                Purpose const* purpose = _book.ByGroup(event.group);
                Persons* party = PersonsOf(_parties, purpose);
                if (!party)
                    break;
                auto const answer = party->answers.find(event.member);
                if (answer == party->answers.end() || answer->second != DungeonCompanyRules::Answer::Goes)
                    break;
                answer->second = DungeonCompanyRules::Answer::NoWay;
                std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
                DungeonCatalog::Entry const* entry = catalogue ? catalogue->Find(purpose->target) : nullptr;
                if (Player* member = ObjectAccessor::FindConnectedPlayer(PlayerGuid(event.member));
                    entry && IsBot(member))
                    SayStays(member, entry->mapId, entry->row.id, answer->second, true);
                ApplyDungeon(event.group);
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
    stmt->SetData(13, purpose.word);
    PlayerbotsDatabase.Execute(stmt);
}

void GroupPurposeMgr::DeleteRow(uint32 asker)
{
    PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_GROUP_PURPOSE);
    stmt->SetData(0, asker);
    PlayerbotsDatabase.Execute(stmt);
}

void GroupPurposeMgr::Publish()
{
    auto view = std::make_shared<View>();
    for (Purpose const* purpose : _book.All())
    {
        ViewEntry entry{purpose->asker, purpose->group, purpose->kind, purpose->state, purpose->deadline, purpose->map,
                        purpose->x,     purpose->y,     purpose->z,    purpose->step,  purpose->target};
        PartyRecord::Record const* record = Find(_parties, purpose->asker);
        entry.leaderIn = record && record->leaderIn;
        Persons const* party = purpose->kind == Kind::Dungeon ? PersonsOf(_parties, purpose) : nullptr;
        if (party)
        {
            entry.withPerson = true;
            entry.personInside = party->inside;
            entry.ending = record->heldEnd || party->facts.ends;
            entry.byFinder = party->byFinder;
            size_t stays = 0;
            for (auto const& [member, answer] : party->answers)
                if (answer != DungeonCompanyRules::Answer::Goes && stays < entry.stays.size())
                    entry.stays[stays++] = member;
            entry.run = party->facts;
        }
        else if (EntersInstance(purpose->kind))
            entry.run = DungeonCompanyRules::FactsOf(
                0, {false, purpose->state == State::Ready && purpose->step >= ALL_IN_STEP}, {}, {});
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
    // Dungeons-4 WJ2: read before the end, which drops the step, and before the release takes the bots out
    uint32 const neverIn = held && AssemblyRules::NeverGotIn(heldKind, reason, held->step,
                                                             heldKind == Kind::Dungeon && AnyBotInDungeon(heldGroup))
                               ? held->target
                               : 0;
    // Groups-3 GC8 (GC.4): a dungeon's party with a person is not released, it is the person's company again
    bool const withPerson = heldGroup && heldKind == Kind::Dungeon &&
                            CompanyRules::IsCompany(RosterOf(sGroupMgr->GetGroupByGUID(heldGroup)));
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
    DropRecord(asker);

    DeleteRow(asker);
    Publish();
    Emit(*ended, "ended", EndCode(reason, ended->step));
    LOG_INFO("playerbots", "Group purpose: {} of {} (group {}) ended {}", KindWord(ended->kind), NameOf(asker),
             ended->group, EndWord(reason));
    // Every end reaches assembly: the one place that drops a request and remembers a failed one (WS12b)
    AssemblyMgr::Instance().OnPurposeEnded(asker, reason, ended->step, neverIn);
    // Before the release, which removes the members: a purpose finished together counts for every bot pair (WS11a)
    if (reason == EndReason::Done && ended->group)
        FriendMgr::Instance().AddGoal(ended->group);
    // A questing group's board entry goes with its purpose (WS13a), also one an elite request or a dungeon held (WS3b,
    // WD26): a job out publishes to none
    if (QuestingParty(ReturnsAs(*ended)) && ended->group)
        QuestGroupBoard::Instance().Forget(ended->group, static_cast<uint32>(EndCode(reason, ended->step)));
    if (CompanyRules::ReleasesAtEnd(release, ended->kind, withPerson))
        Release(ended->group);
    // Groups-2 GR12a: a group that lives on without its purpose and holds a person and a random bot is a company now
    if (ended->group && CompanyRules::AsksAfterEnd(false, release, ended->kind, reason, withPerson))
        ApplyCompany(ended->group, CompanyRules::Event::PurposeEnded);

    return true;
}

// What goes with a purpose: its party's record, the members' quest takes, its tracked run and the saved row (WD9c)
void GroupPurposeMgr::DropRecord(uint32 asker)
{
    DropPersons(asker);
    _parties.erase(asker);
    DungeonQuests::Forget(asker);
    DungeonRunMgr::Instance().NotePurposeEnded(asker);
}

// World thread, once a second (dungeons WD5c): a held run end ends its purpose once no bot member stands in a dungeon
// and none fights (WD25-i: the party parts where it is safe), or at the bound (EndsHeldRun); the release then takes
// the members out of the group outside. Walks the party records only. A party with a person stays with it after its run
// and ends by its own look (WatchPersons, DungeonCompanyRules::AtEnd)
void GroupPurposeMgr::EndHeldRuns(uint32 now)
{
    struct Due
    {
        uint32 asker;
        EndReason reason;
        uint32 waited;
    };
    std::vector<Due> due;
    uint32 const bound = sPlayerbotAIConfig.Assembly.DungeonLeaveSeconds;
    for (auto const& [asker, record] : _parties)
    {
        if (!record.heldEnd || record.persons)
            continue;
        PartyRecord::HeldEnd const& held = *record.heldEnd;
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
        if (EndHeld(asker) || DungeonRunMgr::Instance().AwaitsRestore(asker))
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
    if (!purpose || !_parties[asker].Hold(reason, Now()))
        return;

    if (_book.CloseWayIn(asker))
    {
        _parties[asker].CloseWayIn();
        Save(*purpose);
        Publish();
    }
    LOG_INFO("playerbots", "Group purpose: {} of {} (group {}) ends {}, held until all are out",
             KindWord(purpose->kind), NameOf(asker), purpose->group, EndWord(reason));
    DungeonRunMgr::Instance().StopRun(asker, reason);
}

// World thread: the run of the purpose's party ended, by its driver or, behind a person that goes first, with the last
// boss (GC18). Held until the members are out; the first end a purpose hears is its outcome, but a person's party goes
// on after a failed one and may still be done. True: the end is news
bool GroupPurposeMgr::NoteRunEnd(Purpose const& purpose, EndReason reason)
{
    if (!_parties[purpose.asker].HoldRunEnd(reason, Now()))
        return false;
    LOG_INFO("playerbots", "Group purpose: {} of {} (group {}) run ended {}, held until all are out",
             KindWord(purpose.kind), NameOf(purpose.asker), purpose.group, EndWord(reason));
    if (!EntersInstance(purpose.kind))
        return true;
    // A run that ends during a stop's preparation is saved leaving, with this end (WD9c)
    DungeonRunMgr::Instance().NoteRunEnded(purpose.asker);
    // A done run is each bot member's finished dungeon (WD5d): a first visit is no reason to come again
    if (reason == EndReason::Done && purpose.kind == Kind::Dungeon)
        NoteVisits(purpose.group, purpose.target);
    return true;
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
        PartyRecord::Record& record = _parties[asker];
        uint32 const since = PartyRecord::Begin(record.waitsSince, now);
        uint32 const waited = now > since ? now - since : 0;
        // A raid takes no quests on its way (the catalogue lists none for it)
        bool const quests = entry && purpose->kind == Kind::Dungeon;
        if (quests)
            DungeonQuests::Share(members, asker, *entry);
        uint32 const pending = quests ? DungeonQuests::Pending(members, asker) : 0;
        // Groups-3 GC10: a person that goes in ends the wait
        bool const followed = record.persons && record.persons->inside;
        if (!followed &&
            !DungeonWish::SetsOut(place, static_cast<uint32>(members.size()), provisioned, waited, wait, pending))
            continue;

        _book.SetOut(asker);
        record.SetOut();
        Save(*purpose);
        Publish();
        uint32 const map = entry ? entry->mapId : 0;
        for (Player* member : members)
            EventLog::DungeonRun(member, map, "setout", provisioned, waited);
        if (quests)
            DungeonQuests::NoteSetOut(members, asker, *entry);
        char const* why = "wait over";
        if (followed)
            why = "its person is inside";
        else if (finder)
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
// member between maps is looked at in a later pass. Walks the set-out parties with a catalogue target only, up to
// their run's start, and moves a party whose members all stand alive inside to ALL_IN_STEP (WD6b), and back once one
// is outside again (dungeons-4 WJ1b). Dungeons-2 WE5: a party whose run has not started
// Playerbots.Assembly.DungeonEntrySeconds after its set-out ends failed, never_in (DungeonCompanyRules::EntryMoveOf)
// Groups-3 GC9: with a person, all in counts the persons and the members that go, and the bound runs from the person's
// own entry (DungeonCompanyRules::AllIn, EntryBoundEnds); a member that comes later still writes its row. At the bound
// such a party goes on without the bots that are not in (GC18), and ends only when none is
// PvE development WPE34: a raid goes the same way; once its leader stands inside, and so is bound to the raid's copy,
// the view lets the others follow. All in writes one `all in` row on the asker: the members inside, the seconds since
// the set-out was seen
void GroupPurposeMgr::NoteEntries(uint32 now)
{
    std::vector<uint32> const out = _book.SetOutDungeons(ALL_IN_STEP);
    if (out.empty() && _parties.empty())
        return;
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    if (!catalogue)
        return;

    for (auto const& [asker, record] : _parties)
        if (Purpose const* purpose = record.persons ? _book.ByAsker(asker) : nullptr;
            purpose && purpose->state == State::Ready && purpose->step > ALL_IN_STEP)
            if (DungeonCatalog::Entry const* entry = purpose->target ? catalogue->Find(purpose->target) : nullptr)
                NoteEntryRows(*purpose, *entry, now);

    uint32 const entryBound = sPlayerbotAIConfig.Assembly.DungeonEntrySeconds;
    bool const mayStart = DungeonRunMgr::Instance().MayStartRuns();
    std::vector<uint32> neverIn;
    for (uint32 const asker : out)
    {
        Purpose const* purpose = _book.ByAsker(asker);
        DungeonCatalog::Entry const* entry = purpose->target ? catalogue->FindAny(purpose->target) : nullptr;
        if (!entry)
            continue;
        PartyRecord::Record& record = _parties[asker];
        uint32& setOutAt = record.setOutAt;
        PartyRecord::Begin(setOutAt, now);
        if (purpose->kind == Kind::Raid && !record.leaderIn && LeaderInside(purpose->group, entry->mapId))
        {
            record.leaderIn = true;
            Publish();
            LOG_INFO("playerbots",
                     "Group purpose: the leader of the raid party of {} (group {}) is in map {}, {} s "
                     "after the set-out, the others follow",
                     NameOf(asker), purpose->group, entry->mapId, now - setOutAt);
        }
        NoteEntryRows(*purpose, *entry, now);
        bool const withPerson = record.persons.has_value();
        // Dungeons WD6b: once every member of the group stands in one instance of the dungeon, the party is all in,
        // the driver's cue (mod-dungeon-clear starts the run and calls NoteRunStarted). Read from the members' current
        // places, not from the record's entries, whose Inside stays after a member left
        std::vector<DungeonCompanyRules::Place> const places = MemberPlaces(purpose->group);
        DungeonCompanyRules::EntryLook look;
        look.withPerson = withPerson;
        look.step = purpose->step;
        look.allIn = DungeonCompanyRules::AllIn(withPerson, purpose->group, entry->mapId, places);
        look.allPlaced = DungeonCompanyRules::AllIn(withPerson, purpose->group, entry->mapId, places, true);
        look.mayStart = mayStart;
        look.ending = record.heldEnd || (withPerson && record.persons->facts.ends);
        look.personInAt = withPerson ? record.persons->personInAt : 0;
        look.now = now;
        look.boundSeconds = entryBound;
        // No start is tried while starts are held, so the hold is noted here (WJ23b)
        if (!mayStart && record.refusal)
            GroupPurposeRules::NoteStart(*record.refusal, GroupPurposeRules::StartWord::StartsHeld, now);
        DungeonCompanyRules::EntryMove const move = DungeonCompanyRules::EntryMoveOf(look, setOutAt);
        if (move == DungeonCompanyRules::EntryMove::AllIn && _book.AllIn(asker))
        {
            Save(*purpose);
            Publish();
            if (Player* online = ObjectAccessor::FindConnectedPlayer(PlayerGuid(asker)))
                EventLog::DungeonRun(online, entry->mapId, "all in", static_cast<uint32>(places.size()),
                                     now - setOutAt);
            LOG_INFO("playerbots", "Group purpose: the {} party of {} (group {}) is all in map {}, {} members",
                     KindWord(purpose->kind), NameOf(asker), purpose->group, entry->mapId, places.size());
        }
        else if (move == DungeonCompanyRules::EntryMove::StepOut && _book.StepOut(asker))
        {
            record.StepOut();
            Save(*purpose);
            Publish();
            LOG_INFO("playerbots",
                     "Group purpose: the {} party of {} (group {}) is no longer all in map {} before its run",
                     KindWord(purpose->kind), NameOf(asker), purpose->group, entry->mapId);
        }
        else if (move == DungeonCompanyRules::EntryMove::Bound)
            neverIn.push_back(asker);
    }
    // After the walk: an end drops the asker's entries
    for (uint32 const asker : neverIn)
    {
        Purpose const* purpose = _book.ByAsker(asker);
        // an end earlier in this loop may have dropped it
        if (!purpose)
            continue;
        DungeonCatalog::Entry const* entry = catalogue->Find(purpose->target);
        if (entry && GoOnWithoutLate(*purpose, *entry))
            continue;
        LOG_INFO("playerbots", "Group purpose: the {} party of {} has started no run {} s after its set-out",
                 KindWord(purpose->kind), NameOf(asker), entryBound);
        if (PartyRecord::Record const* record = Find(_parties, asker); record && record->refusal)
            DungeonRunMgr::Instance().NoteStartRefused(asker, GroupPurposeRules::StartWordName(record->refusal->word),
                                                       now - record->setOutAt);
        // A raid's members inside walk out first (WPE40)
        if (purpose->kind == Kind::Raid)
            EndRaid(asker, EndReason::NeverIn);
        else
            EndPurpose(asker, EndReason::NeverIn, 0, true);
    }
}

// A late bot answers that it found no way in, as one that says so itself (HookKind::NoWay)
bool GroupPurposeMgr::GoOnWithoutLate(Purpose const& purpose, DungeonCatalog::Entry const& entry)
{
    Persons* const held = PersonsOf(_parties, &purpose);
    if (!held)
        return false;

    Persons& party = *held;
    std::vector<Player*> late;
    size_t in = 0;
    for (Player* member : BotMembers(purpose))
    {
        auto const answer = party.answers.find(member->GetGUID().GetCounter());
        if (answer != party.answers.end() && answer->second != DungeonCompanyRules::Answer::Goes)
            continue;
        if (member->IsInWorld() && member->GetMapId() == entry.mapId)
            ++in;
        else if (!WaitsHere(member))
            late.push_back(member);
    }
    if (!DungeonCompanyRules::GoesOnWithout(true, in, late.size()))
        return false;

    for (Player* member : late)
    {
        party.answers[member->GetGUID().GetCounter()] = DungeonCompanyRules::Answer::NoWay;
        if (member->IsInWorld())
            SayStays(member, entry.mapId, entry.row.id, DungeonCompanyRules::Answer::NoWay, true);
    }
    LOG_INFO("playerbots", "Group purpose: the dungeon party of group {} goes on without {} bots that are not in",
             purpose.group, late.size());
    ApplyDungeon(purpose.group);
    return true;
}

void GroupPurposeMgr::NoteEntryRows(Purpose const& purpose, DungeonCatalog::Entry const& entry, uint32 now)
{
    PartyRecord::Record& record = _parties[purpose.asker];
    bool const byFinder = record.persons && record.persons->byFinder;
    for (Player* member : BotMembers(purpose))
    {
        if (!member->IsInWorld() || member->IsBeingTeleported())
            continue;
        EntrySeen& state = record.entries[member->GetGUID().GetCounter()];
        EntryLook const look = LookAtEntry(state, member->GetMapId() == entry.mapId);
        state = look.next;
        if (look.row)
            EventLog::DungeonRun(
                member, entry.mapId,
                byFinder || entry.ReachOf(TeamOf(member)) == DungeonCatalog::Reach::Finder ? "enter finder"
                                                                                           : "enter walk",
                member->GetInstanceId(),
                MinutesSinceReady(purpose.deadline, sPlayerbotAIConfig.Assembly.DungeonRunSeconds, now));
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

// A finder role mask's FinderBit bits, without the leader's
uint8 FinderBitsOf(uint8 roles)
{
    uint8 bits = 0;
    for (FinderRole const role : {FinderRole::Tank, FinderRole::Healer, FinderRole::Damage})
        if (roles & FinderRoleBit(role))
            bits |= FinderBit(role);
    return bits;
}

std::string RoleLetters(std::vector<FinderRole> const& roles)
{
    std::string letters;
    for (FinderRole const role : roles)
        letters += role == FinderRole::Tank ? 't' : role == FinderRole::Healer ? 'h' : 'd';
    return letters;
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

// World thread, from Drain (groups-3 GC12). The members that chose keep their roles; while a person has not, nobody
// answers. Asked once per update and bot: the first answers, the others find the check over
void GroupPurposeMgr::AnswerRoleCheck(uint32 groupId)
{
    ObjectGuid const group = ObjectGuid::Create<HighGuid::Group>(groupId);
    lfg::LfgRolesMap const* check = sLFGMgr->GetRoleCheckRoles(group);
    if (!check)
        return;

    std::vector<uint8> chosen;
    std::vector<ObjectGuid> bots;
    std::vector<FinderRole> own;
    for (auto const& [guid, roles] : *check)
    {
        if (uint8 const bits = FinderBitsOf(roles))
        {
            chosen.push_back(bits);
            continue;
        }
        Player* member = ObjectAccessor::FindConnectedPlayer(guid);
        if (!IsBot(member))
            return;
        bots.push_back(guid);
        own.push_back(OwnFinderRole(member));
    }
    std::vector<FinderRole> const roles = PartyRoles(chosen, own);
    LOG_INFO("playerbots", "Group purpose: the bots of group {} answer the role check, {} chosen before, roles {}",
             groupId, chosen.size(), RoleLetters(roles));
    // The last answer ends the check, and with it `check`
    for (size_t i = 0; i < bots.size(); ++i)
        sLFGMgr->UpdateRoleCheck(group, bots[i], FinderRoleBit(roles[i]));
}

// World thread, once a second (dungeons WD6c, WD.15): a set-out party whose catalogue row says finder for its faction
// joins the dungeon finder as a group for that one dungeon (GroupPurposeRules::FinderMoveOf): the leader's join and
// every other bot member's role at once (LFGMgr::JoinLfg, UpdateRoleCheck: the bots' own answers to the role check come
// after it is over), the roles from their specs (FinderRoles). The members answer the proposal themselves (`lfg
// accept`), the finder's teleport takes them in, NoteEntries writes `enter finder`. A join the finder refuses (its
// state stays none: a lock, a deserter, a role mix it rejects), the finder switched off, a lone asker and spent joins
// end the purpose failed. Walks the set-out parties with a catalogue target only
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
        uint32& joins = _parties[asker].finderJoins;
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
        lfg::LfgDungeonSet dungeons = {entry->row.id};
        sLFGMgr->JoinLfg(members.front(), FinderRoleBit(roles.front()) | lfg::PLAYER_ROLE_LEADER, dungeons, "");
        for (size_t i = 1; i < members.size(); ++i)
            if (IsBot(members[i]))
                sLFGMgr->UpdateRoleCheck(group->GetGUID(), members[i]->GetGUID(), FinderRoleBit(roles[i]));
        lfg::LfgState const state = sLFGMgr->GetState(group->GetGUID());
        LOG_INFO("playerbots",
                 "Group purpose: the dungeon party of {} (group {}) joins the dungeon finder for dungeon {} (map {}), "
                 "join {}, roles {}: finder state {}",
                 NameOf(asker), purpose->group, entry->row.id, entry->mapId, joins, RoleLetters(roles),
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

// World thread, between map updates (dungeons WD6b): every member of the group as AllInside reads it, with a person's
// party what AllIn asks besides (groups-3 GC9); empty without a group
std::vector<DungeonCompanyRules::Place> GroupPurposeMgr::MemberPlaces(uint32 groupId) const
{
    std::vector<DungeonCompanyRules::Place> places;
    Group* group = groupId ? sGroupMgr->GetGroupByGUID(groupId) : nullptr;
    if (!group)
        return places;

    Persons const* party = PersonsOf(_parties, _book.ByGroup(groupId));
    for (Group::MemberSlot const& slot : group->GetMemberSlots())
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid);
        DungeonCompanyRules::Place place;
        place.online = member != nullptr;
        place.at.bot = IsBot(member);
        if (member)
        {
            place.person = WhoIs(member) == CompanyRules::Who::Person;
            place.at.settled = member->IsInWorld() && !member->IsBeingTeleported();
            place.at.map = member->GetMapId();
            place.at.instance = member->GetInstanceId();
            place.at.alive = member->IsAlive();
            place.waits = WaitsHere(member);
        }
        if (party)
        {
            auto const answer = party->answers.find(slot.guid.GetCounter());
            place.goes = answer == party->answers.end() || answer->second == DungeonCompanyRules::Answer::Goes;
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

    if (PartyRecord::Record* record = Find(_parties, asker))
        record->RunStarted();
    Save(*purpose);
    Publish();
    LOG_INFO("playerbots", "Group purpose: the driver started the {} run of {} (group {}), {} s to its deadline",
             KindWord(purpose->kind), NameOf(asker), purpose->group, runSeconds);
    // The run is tracked for a stop (WD9c): its map and instance from a member inside
    DungeonRunMgr::Instance().NoteRunStarted(asker, purpose->group);
    return true;
}

void GroupPurposeMgr::NoteRunPlace(uint32 asker, PartyRecord::RunPlace const& place)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::NoteRunPlace");
    if (_book.ByAsker(asker))
        _parties[asker].run = place;
}

void GroupPurposeMgr::NoteRunResumed(uint32 asker, uint32 elapsedSeconds)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::NoteRunResumed");
    Purpose const* purpose = _book.ByAsker(asker);
    if (!purpose)
        return;

    uint32 const now = Now();
    uint32 const runSeconds =
        GroupPurposeRules::RunSeconds(purpose->kind, sPlayerbotAIConfig.Assembly.DungeonRunSeconds);
    if (!_book.SetDeadline(asker, GroupPurposeRules::ResumedDeadline(now, runSeconds, elapsedSeconds)))
        return;

    Save(*purpose);
    Publish();
    LOG_INFO("playerbots", "Group purpose: the run of {} (group {}) goes on after a stop, {} s to its deadline",
             NameOf(asker), purpose->group, GroupPurposeRules::SecondsLeft(*purpose, now));
}

bool GroupPurposeMgr::NoteStartRefused(uint32 asker, GroupPurposeRules::StartWord word)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::NoteStartRefused");
    Purpose const* purpose = _book.ByAsker(asker);
    if (!purpose || PartyRecord::PhaseOf(purpose->kind, purpose->state, purpose->step, EndHeld(asker)) !=
                        PartyRecord::Phase::AllInside)
        return false;

    uint32 const now = Now();
    PartyRecord::Record& record = _parties[asker];
    if (!record.refusal)
        record.refusal.emplace();
    GroupPurposeRules::StartRefusal& refusal = *record.refusal;
    bool const news = GroupPurposeRules::NoteStart(refusal, word, now);
    if (GroupPurposeRules::StartEnds(refusal, record.persons.has_value(), now))
    {
        std::string_view const name = GroupPurposeRules::StartWordName(word);
        LOG_INFO("playerbots", "Group purpose: the {} party of {} (group {}) cannot start its run ({}), it ends",
                 KindWord(purpose->kind), NameOf(asker), purpose->group, name);
        DungeonRunMgr::Instance().NoteStartRefused(asker, name, now - refusal.since);
        if (purpose->kind == Kind::Raid)
        {
            EndRaid(asker, EndReason::Failed);
            return news;
        }
        DungeonRunMgr::Instance().WalkOut(asker);
        HoldRunEnd(asker, EndReason::Failed);
    }
    return news;
}

// World thread (dungeons WD9c, dungeons-4 WJ23b): the end of a run that cannot go on or cannot start, held as a run end
// is (EndHeldRuns ends the purpose). No NoteVisits: such a run finished nothing in this server run
bool GroupPurposeMgr::HoldRunEnd(uint32 asker, EndReason reason)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::HoldRunEnd");
    Purpose const* purpose = _book.ByAsker(asker);
    if (!purpose || reason == EndReason::None || !_parties[asker].Hold(reason, Now()))
        return false;
    // Dungeons-4 WJ25: a deadline passed over a stop must not end the purpose under the members walking out
    uint32 const now = Now();
    uint32 const deadline =
        GroupPurposeRules::HeldDeadline(now, purpose->deadline, sPlayerbotAIConfig.Assembly.DungeonLeaveSeconds);
    if (deadline != purpose->deadline && _book.SetDeadline(asker, deadline))
    {
        Save(*purpose);
        Publish();
    }
    LOG_INFO("playerbots", "Group purpose: {} of {} (group {}) has no run left, ends {}, held until all are out",
             KindWord(purpose->kind), NameOf(asker), purpose->group, EndWord(reason));
    if (PersonsOf(_parties, purpose))
        Publish();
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

// World thread, between map updates: an online bot member of the group stands on a dungeon map, is between maps (a
// teleport out not finished yet) or is dead with its corpse in a dungeon (dungeons-4 WJ1b: NotOutYet, so its group and
// instance live until its ghost is back). An offline member counts as out
bool GroupPurposeMgr::AnyBotInDungeon(uint32 groupId)
{
    Group* group = groupId ? sGroupMgr->GetGroupByGUID(groupId) : nullptr;
    if (!group)
        return false;

    for (Group::MemberSlot const& slot : group->GetMemberSlots())
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid);
        if (!IsBot(member))
            continue;
        MapEntry const* const corpseMap = sMapStore.LookupEntry(member->GetCorpseLocation().GetMapId());
        if (NotOutYet(InDungeonOrBetween(member), member->IsAlive(), corpseMap && corpseMap->IsDungeon()))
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
    // Read before Return resets the step; no bot stands inside where this goes on
    uint32 const neverIn = AssemblyRules::NeverGotIn(was, reason, held->step, false) ? held->target : 0;
    if ((dungeon && AnyBotInDungeon(held->group)) || !_book.Return(asker))
        return false;

    Purpose const purpose = *_book.ByAsker(asker);
    if (dungeon)
    {
        DropRecord(asker);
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
    AssemblyMgr::Instance().OnPurposeEnded(asker, reason, step, neverIn);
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
    std::vector<ObjectGuid> leaving;
    for (size_t const i : GroupPurposeRules::QuestingLeavers(removable, Planner::QuestGroupRules::MAX_MEMBERS))
        leaving.push_back(guids[i]);
    GroupMembers::LeaveAll(groupId, leaving, QUESTING_FULL_WORD);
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

    DeleteRow(asker);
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
    if (!groupId || ApplyDungeon(groupId))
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
            DeleteRow(from);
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
    if (company && company->kind == Kind::Company)
        PassLead(groupId, lead);
    // Groups-3 GC10: a company that forms while its person stands in an instance follows it as at an arrival. One that
    // a purpose's end leaves inside does not (GC.18): it waits for the person's word
    if (outcome.move == CompanyRules::Move::Set)
        if (Player* person = ObjectAccessor::FindConnectedPlayer(PlayerGuid(outcome.owner)))
            NotePersonArrived(person);
}

bool GroupPurposeMgr::PassLead(uint32 groupId, uint32 person)
{
    Group* group = person ? sGroupMgr->GetGroupByGUID(groupId) : nullptr;
    ObjectGuid const guid = PlayerGuid(person);
    // ChangeLeader refuses an offline member and sends no update itself
    if (!group || !group->IsMember(guid) || group->GetLeaderGUID() == guid ||
        !ObjectAccessor::FindConnectedPlayer(guid))
        return false;

    uint32 const from = group->GetLeaderGUID().GetCounter();
    // Free for all is the way of the bots' own questing party, nothing the person chose
    if (group->GetLootMethod() == FREE_FOR_ALL)
        LootAsParty(group);
    group->ChangeLeader(guid);
    group->SendUpdate();
    EmitPerson(person, EventLog::EventType::GroupJoin, groupId, PERSON_LEAD_WORD);
    LOG_INFO("playerbots", "Group purpose: company of group {} is led by {} (was {})", groupId, NameOf(person),
             NameOf(from));
    return true;
}

void GroupPurposeMgr::JudgeMembers(Group const* group, uint32 map, DungeonCatalog::Entry const* entry, Persons& party)
{
    // Outside the catalogue one bot speaks for all, whose answer is the same
    bool said = false;
    bool const finder = FinderTookIn(group, map);
    for (Group::MemberSlot const& slot : group->GetMemberSlots())
    {
        uint32 const guid = slot.guid.GetCounter();
        Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid);
        if (!IsBot(member) || WhoIs(member) != CompanyRules::Who::RandomBot || party.answers.count(guid))
            continue;
        DungeonCompanyRules::Answer answer = DungeonCompanyRules::Answer::NotThere;
        if (finder)
            answer = DungeonCompanyRules::Answer::Goes;
        else if (entry)
            answer = AnswerOf(member, *entry);
        party.answers.emplace(guid, answer);
        if (answer == DungeonCompanyRules::Answer::Goes)
            continue;
        SayStays(member, map, entry ? entry->row.id : 0, answer, entry || !said);
        said = true;
    }
}

DungeonCompanyRules::Party GroupPurposeMgr::PartyOf(Group const* group, DungeonCatalog::Entry const* entry,
                                                    Persons const& party)
{
    DungeonCompanyRules::Party members;
    for (CompanyRules::Member const& slot : RosterOf(group))
    {
        DungeonCompanyRules::Member member;
        member.guid = slot.guid;
        member.who = slot.who;
        member.leader = slot.leader;
        Player* player = ObjectAccessor::FindConnectedPlayer(PlayerGuid(slot.guid));
        member.online = player != nullptr;
        auto const answer = party.answers.find(slot.guid);
        member.goes = answer == party.answers.end() || answer->second == DungeonCompanyRules::Answer::Goes;
        if (player)
        {
            member.alive = player->IsAlive();
            member.tank = PlayerbotAI::IsTank(player, true);
            member.roles = DungeonAsk::SpecRoles(player);
            member.waits = WaitsHere(player);
            if (entry && member.goes && slot.who == CompanyRules::Who::RandomBot)
                member.worth = WorthOf(player, *entry);
        }
        members.push_back(member);
    }
    return members;
}

// World thread, from Drain (groups-3 GC9): the company's person stands in an instance. The purpose becomes the
// dungeon's under a bot as its asker, set out at once, and the bots that go follow through the entrance; one that does
// not says why, and with none the group stays a company. A raid, and a group above a dungeon's five, go as a company.
// Groups-3 GC12: where the finder took the group, the dungeon is the finder's, every bot goes and nobody says that it
// stays; outside the catalogue the group stays a company and follows. A party that goes to another dungeon gives it up
void GroupPurposeMgr::WalkIn(uint32 groupId, uint32 personGuid, uint32 map)
{
    Group* group = sGroupMgr->GetGroupByGUID(groupId);
    Player* person = ObjectAccessor::FindConnectedPlayer(PlayerGuid(personGuid));
    Purpose const* company = _book.ByGroup(groupId);
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    if (!group || !person || !company || !catalogue || !group->IsMember(person->GetGUID()))
        return;
    // Out again by now, or on its way
    if (!person->IsInWorld() || person->IsBeingTeleported() || person->GetMapId() != map)
        return;
    if (group->isRaidGroup() || group->GetMembersCount() > MAXGROUPSIZE)
        return;

    bool const finder = FinderTookIn(group, map);
    DungeonCatalog::Entry const* entry =
        finder ? catalogue->Find(sLFGMgr->GetDungeon(group->GetGUID())) : WingAt(*catalogue, person);
    // The finder takes the members and their person at once: a bot first seen inside came in with it
    auto const cameByFinder = [this, group](uint32 asker)
    {
        for (Group::MemberSlot const& slot : group->GetMemberSlots())
            _parties[asker].entries.try_emplace(slot.guid.GetCounter(), EntrySeen::Outside);
    };
    if (finder && company->kind == Kind::Dungeon)
    {
        if (entry && company->target == entry->row.id)
        {
            if (Persons* held = PersonsOf(_parties, company))
                held->byFinder = true;
            cameByFinder(company->asker);
            Publish();
            return;
        }
        EndPurpose(company->asker, EndReason::Cancelled, 0, true);
        company = _book.ByGroup(groupId);
    }
    if (!company || company->kind != Kind::Company)
        return;
    if (finder && !entry)
    {
        LOG_INFO("playerbots", "Group purpose: company of group {} stays one in the finder's map {}", groupId, map);
        return;
    }

    Persons party;
    JudgeMembers(group, map, entry, party);
    DungeonCompanyRules::Outcome const outcome =
        DungeonCompanyRules::Transition(company, DungeonCompanyRules::Event::Asked, PartyOf(group, entry, party));
    if (!entry || outcome.move != DungeonCompanyRules::Move::Reopen)
    {
        LOG_INFO("playerbots", "Group purpose: company of group {} stays one in map {} (dungeon {}): no bot goes in",
                 groupId, map, entry ? entry->row.id : 0);
        return;
    }

    uint32 const now = Now();
    uint32 const owner = company->asker;
    Purpose request;
    request.asker = outcome.asker;
    request.kind = Kind::Dungeon;
    request.map = entry->outsideMapId;
    request.x = entry->x;
    request.y = entry->y;
    request.z = entry->z;
    request.target = entry->row.id;
    request.deadline = now + sPlayerbotAIConfig.Assembly.DungeonRunSeconds;
    if (!_book.WalkIn(owner, request, now))
    {
        LOG_ERROR("playerbots", "Group purpose: company of group {} could not become the dungeon party of {}", groupId,
                  NameOf(outcome.asker));
        return;
    }

    party.inside = true;
    party.byFinder = finder;
    party.personInAt = now;
    _parties[outcome.asker].persons = std::move(party);
    Purpose const purpose = *_book.ByAsker(outcome.asker);
    DeleteRow(owner);
    Save(purpose);
    SeeParty(groupId);
    Publish();
    LootAsParty(group);
    Emit(purpose, "set", SecondsLeft(purpose, now));
    LOG_INFO("playerbots", "Group purpose: company of group {} is the dungeon party of {} (dungeon {}, map {}), {} s",
             groupId, NameOf(outcome.asker), entry->row.id, map, SecondsLeft(purpose, now));
    PassLead(groupId, outcome.leadTo);
    if (finder)
        cameByFinder(outcome.asker);
    // Where each member stands now, so that its entry is seen as one (LookAtEntry)
    NoteEntryRows(purpose, *entry, now);
}

// World thread, from ApplyCompany and Drain (groups-3 GC9): the purpose, the asker and the lead follow the group
// (DungeonCompanyRules::Transition). Bots their person left behind go on as a party of bots, without the members that
// stay outside: such a party goes in as a whole
bool GroupPurposeMgr::ApplyDungeon(uint32 groupId)
{
    Purpose const* held = _book.ByGroup(groupId);
    Group const* group = held && held->kind == Kind::Dungeon ? sGroupMgr->GetGroupByGUID(groupId) : nullptr;
    if (!group)
        return false;
    bool const withPerson = CompanyRules::FirstPerson(RosterOf(group)) != 0;
    if (!withPerson && !PersonsOf(_parties, held))
        return false;

    // PassDungeon below keeps the record's address
    PartyRecord::Record& record = _parties[held->asker];
    if (!record.persons)
        record.persons.emplace();
    Persons& party = *record.persons;
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    DungeonCatalog::Entry const* entry = catalogue && held->target ? catalogue->Find(held->target) : nullptr;
    if (entry && withPerson)
        party.inside = PersonOnMap(group, entry->mapId);
    // One that left and comes back is asked again
    std::erase_if(party.answers, [group](auto const& answer) { return !group->IsMember(PlayerGuid(answer.first)); });
    if (entry && withPerson && held->origin == Kind::Company)
        JudgeMembers(group, entry->mapId, entry, party);
    // A party that still gathers is assembly's, which seeks a lost member's successor itself
    DungeonCompanyRules::Outcome outcome;
    if (held->state == State::Ready)
        outcome = DungeonCompanyRules::Transition(
            held, withPerson ? DungeonCompanyRules::Event::Changed : DungeonCompanyRules::Event::PersonLeft,
            PartyOf(group, entry, party));
    // Groups-3 GC11 (GC.4): a person who takes a seat of a party still gathering leads it from the join
    else if (withPerson)
        outcome.leadTo = CompanyRules::LeadTo(RosterOf(group));
    if (outcome.move == DungeonCompanyRules::Move::End)
    {
        EndPurpose(held->asker, outcome.reason, 0, true);
        return true;
    }
    if (outcome.move == DungeonCompanyRules::Move::Reseat)
        PassDungeon(held->asker, outcome.asker);
    // A run with a person is no part of a server stop's preparation (GC19)
    if (Purpose const* const seated = _book.ByGroup(groupId))
        DungeonRunMgr::Instance().NotePerson(seated->asker, withPerson);

    std::vector<uint32> stays;
    if (withPerson)
        SeeParty(groupId);
    else
    {
        for (auto const& [member, answer] : party.answers)
            if (answer != DungeonCompanyRules::Answer::Goes)
                stays.push_back(member);
        uint32 const alone = _book.ByGroup(groupId)->asker;
        DropPersons(alone);
        LOG_INFO("playerbots", "Group purpose: the dungeon party of group {} goes on without its person", groupId);
        // Its run had ended and it only stayed for the person: now it leaves as a party of bots (GC18)
        if (record.heldEnd)
        {
            record.heldEnd->since = Now();
            DungeonRunMgr::Instance().WalkOut(alone);
        }
    }
    Publish();
    PassLead(groupId, outcome.leadTo);
    // A bot that joins is built as a member (ApplyCompany)
    if (withPerson)
        RebuildMembers(groupId);
    if (!stays.empty())
        Release(groupId, &stays);
    return true;
}

void GroupPurposeMgr::WatchPersons(uint32 now)
{
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue =
        _parties.empty() ? nullptr : DungeonCatalog::Current();
    if (!catalogue)
        return;

    bool changed = false;
    std::vector<uint32> judged;
    std::vector<uint32> followed;
    std::vector<std::pair<uint32, EndReason>> ended;
    for (auto& [asker, record] : _parties)
    {
        Purpose const* purpose = record.persons ? _book.ByAsker(asker) : nullptr;
        if (!purpose)
            continue;
        Persons& party = *record.persons;
        uint32 const groupId = purpose->group;
        Group const* group = sGroupMgr->GetGroupByGUID(groupId);
        DungeonCatalog::Entry const* entry = group ? catalogue->Find(purpose->target) : nullptr;
        bool const inside = entry && PersonOnMap(group, entry->mapId);
        bool const byFinder = entry && FinderTookIn(group, entry->mapId);
        changed = changed || inside != party.inside || byFinder != party.byFinder;
        party.inside = inside;
        party.byFinder = byFinder;
        if (!inside)
            party.personInAt = 0;
        else if (!party.personInAt)
            party.personInAt = now;
        // Groups-3 GC10: a person that goes in before its seats are taken goes with those who are there
        if (inside && DungeonCompanyRules::SeeksSeats(*purpose))
            followed.push_back(purpose->asker);
        // A member that was logged out at its question (a restart's too) answers now
        size_t const answers = party.answers.size();
        if (entry && purpose->origin == Kind::Company)
            JudgeMembers(group, entry->mapId, entry, party);
        if (party.answers.size() != answers)
            judged.push_back(groupId);
        changed = SeeParty(groupId) || changed;
        if (party.ending.what == DungeonCompanyRules::Finish::End)
            ended.emplace_back(purpose->asker, party.ending.reason);
    }
    if (changed)
        Publish();
    for (uint32 const asker : followed)
        KeepDungeon(asker);
    for (uint32 const groupId : judged)
        ApplyDungeon(groupId);
    // The bots are out, or the bound of their way passed: the group is the person's company again (EndPurpose)
    for (auto const& [asker, reason] : ended)
        EndPurpose(asker, reason, 0, true);
}

DungeonCompanyRules::Look GroupPurposeMgr::LookOf(Purpose const& purpose, Group const* group,
                                                  DungeonCompanyRules::Party const& members, Persons const& party) const
{
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    DungeonCatalog::Entry const* const entry = catalogue ? catalogue->Find(purpose.target) : nullptr;
    // A blink is a teleport too, but no way out: the end of a done run is not undone
    auto const inside = [entry](Player const* member)
    {
        return entry && member && member->IsInWorld() && !member->IsBeingTeleportedFar() &&
               member->GetMapId() == entry->mapId;
    };
    DungeonCompanyRules::Look look;
    look.now = Now();
    look.ready = purpose.state == State::Ready;
    look.step = purpose.step;
    look.asker = purpose.asker;
    look.word = DungeonCompanyRules::Unpacked(purpose.word);
    if (PartyRecord::Record const* record = Find(_parties, purpose.asker); record && record->heldEnd)
        look.driverEnd = record->heldEnd->reason;
    if (Player const* user = ObjectAccessor::FindConnectedPlayer(PlayerGuid(DungeonCompanyRules::UserOf(members)));
        inside(user))
    {
        look.userInside = true;
        look.userFights = user->IsInCombat();
        // The look that sees it come in measures from there on
        if (party.watch.in)
            look.userYards = user->GetExactDist(party.entryX, party.entryY, party.entryZ);
        NotePace(user, members, party.watch.first, inside, look);
    }
    auto const standsIn = [&inside](uint32 guid)
    { return inside(ObjectAccessor::FindConnectedPlayer(PlayerGuid(guid))); };
    look.botsIn = DungeonCompanyRules::BotsIn(members, standsIn);
    // As a party of bots: it parts where it is safe (EndHeldRuns)
    look.botInside = AnyBotInDungeon(group->GetGUID().GetCounter()) || AnyBotFighting(group->GetGUID().GetCounter());
    look.livesInside = DungeonCompanyRules::LivesInside(members, standsIn);
    uint32 const killMask = entry ? KillMask(group, members, entry->mapId) : 0;
    look.place = static_cast<uint32>(std::popcount(killMask));
    look.lastBossDown = entry && LastBossDown(group, *entry, killMask);
    if (Player const* speaker = ObjectAccessor::FindConnectedPlayer(PlayerGuid(party.watch.speaker)))
        if (std::optional<CompanyWishes::Board::Told> const told =
                CompanyWishes::Board::Instance().TellOf(speaker->GetGUID().GetRawValue());
            told && CompanyRules::Detail::Open(told->wish.state))
            look.open = told->wish.kind;
    look.leaveSeconds = sPlayerbotAIConfig.Assembly.DungeonLeaveSeconds;
    look.entrySeconds = sPlayerbotAIConfig.Assembly.DungeonEntrySeconds;
    look.askLeaveSeconds = sPlayerbotAIConfig.Assembly.DungeonAskLeaveSeconds;
    look.saySeconds = sPlayerbotAIConfig.Assembly.DungeonSaySeconds;
    look.readySeconds = sPlayerbotAIConfig.Assembly.DungeonReadySeconds;
    look.recoverSeconds = sPlayerbotAIConfig.Assembly.DungeonRecoverSeconds;
    return look;
}

// The party's questions arise here and not in the speaker's planner, which lets a dungeon purpose rest: they come from
// the party's facts, which the world thread reads. The wish itself is the company members' (CompanyWishes::Board,
// CompanyRules::Step), so its rows, its starter and the state key are theirs
bool GroupPurposeMgr::SeeParty(uint32 groupId)
{
    Purpose const* purpose = _book.ByGroup(groupId);
    Persons* const held = PersonsOf(_parties, purpose);
    Group const* group = held && purpose->kind == Kind::Dungeon ? sGroupMgr->GetGroupByGUID(groupId) : nullptr;
    if (!group)
        return false;

    Persons& party = *held;
    DungeonCompanyRules::Party const members = PartyOf(group, nullptr, party);
    DungeonCompanyRules::Look const look = LookOf(*purpose, group, members, party);
    bool const cameIn = look.userInside && !party.watch.in;
    DungeonCompanyRules::Seen const seen = DungeonCompanyRules::See(party.watch, members, look);
    if (cameIn)
        if (Player const* user = ObjectAccessor::FindConnectedPlayer(PlayerGuid(DungeonCompanyRules::UserOf(members))))
            user->GetPosition(party.entryX, party.entryY, party.entryZ);

    uint8 const word = DungeonCompanyRules::Packed(seen.word);
    if (word != purpose->word && _book.SetWord(purpose->asker, word))
        Save(*purpose);

    CompanyWishes::Board& board = CompanyWishes::Board::Instance();
    if (seen.forget)
        board.Forget(PlayerGuid(seen.forget).GetRawValue());
    Player* speaker = ObjectAccessor::FindConnectedPlayer(PlayerGuid(party.watch.speaker));
    if (IsBot(speaker) && speaker->IsInWorld())
    {
        uint64 const guid = speaker->GetGUID().GetRawValue();
        // A question, or the one that ends now
        if (seen.asks.kind != CompanyRules::WishKind::None || board.Open(guid))
        {
            board.NotePlan(guid, groupId, seen.asks, {}, false);
            StarterMgr::OnWishStep(speaker, groupId,
                                   board.Tick(guid, groupId, getMSTime(), false, CompanyConfigStorage()));
        }
        if (!seen.line.empty())
            StarterMgr::Instance().OnWish(speaker, StarterRules::Kind::Suggest, seen.line);
    }

    // Behind a person that went first no driver ends the run: the last boss did, for all that hear of a done one
    bool const done = seen.facts.done && NoteRunEnd(*purpose, EndReason::Done);
    bool const changed = seen.facts != party.facts;
    party.facts = seen.facts;
    party.ending = seen.ending;
    return changed || done;
}

void GroupPurposeMgr::SayNeedsYou(uint32 group)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::SayNeedsYou");
    Persons const* party = PersonsOf(_parties, _book.ByGroup(group));
    Player* speaker = party ? ObjectAccessor::FindConnectedPlayer(PlayerGuid(party->watch.speaker)) : nullptr;
    if (IsBot(speaker))
        StarterMgr::Instance().OnWish(speaker, StarterRules::Kind::Suggest, DungeonCompanyRules::NEEDS_YOU);
}

void GroupPurposeMgr::DropPersons(uint32 asker)
{
    PartyRecord::Record* record = Find(_parties, asker);
    if (!record || !record->persons)
        return;

    if (uint32 const speaker = record->persons->watch.speaker)
        CompanyWishes::Board::Instance().Forget(PlayerGuid(speaker).GetRawValue());
    record->persons.reset();
}

bool GroupPurposeMgr::HearsRunWords(uint32 groupId)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::HearsRunWords");
    Drain();
    Purpose const* purpose = _book.ByGroup(groupId);
    return purpose && purpose->kind == Kind::Dungeon && PersonsOf(_parties, purpose);
}

DungeonCompanyRules::Hearing GroupPurposeMgr::HearingOf(uint32 groupId, DungeonCompanyRules::Heard heard,
                                                        CompanyRules::WishKind& open)
{
    open = CompanyRules::WishKind::None;
    Group const* group = HearsRunWords(groupId) ? sGroupMgr->GetGroupByGUID(groupId) : nullptr;
    if (!group)
        return DungeonCompanyRules::Hear({}, heard, {});

    Purpose const& purpose = *_book.ByGroup(groupId);
    Persons const& party = *PersonsOf(_parties, &purpose);
    DungeonCompanyRules::Party const members = PartyOf(group, nullptr, party);
    DungeonCompanyRules::Look const look = LookOf(purpose, group, members, party);
    open = look.open;
    DungeonCompanyRules::Moment moment;
    moment.dungeon = true;
    moment.userInside = look.userInside;
    moment.started = DungeonCompanyRules::Goes(party.watch, look.ready, look.step);
    moment.tankBot = DungeonCompanyRules::HasTankBot(members);
    moment.open = open;
    moment.userLeads = DungeonCompanyRules::UserLeadsRun(members, look.word.lead);
    return DungeonCompanyRules::Hear(look.word, heard, moment);
}

DungeonCompanyRules::Refused GroupPurposeMgr::HearAnswer(uint32 groupId, DungeonCompanyRules::Heard heard)
{
    CompanyRules::WishKind open;
    return HearingOf(groupId, heard, open).why;
}

DungeonCompanyRules::Refused GroupPurposeMgr::HearPerson(uint32 groupId, DungeonCompanyRules::Heard heard)
{
    CompanyRules::WishKind open;
    DungeonCompanyRules::Hearing const hearing = HearingOf(groupId, heard, open);
    if (hearing.why != DungeonCompanyRules::Refused::None)
        return hearing.why;

    Purpose const* purpose = _book.ByGroup(groupId);
    uint32 const speakerGuid = PersonsOf(_parties, purpose)->watch.speaker;
    uint8 const word = DungeonCompanyRules::Packed(hearing.word);
    if (word != purpose->word && _book.SetWord(purpose->asker, word))
        Save(*purpose);
    if (CompanyRules::Word const answer = DungeonCompanyRules::AnswerTo(open, heard, hearing.word);
        answer != CompanyRules::Word::None)
        CompanyWishes::Board::Instance().Answer(PlayerGuid(speakerGuid).GetRawValue(), answer);
    Player* speaker = ObjectAccessor::FindConnectedPlayer(PlayerGuid(speakerGuid ? speakerGuid : purpose->asker));
    if (IsBot(speaker))
        WorldLog::Decision(speaker, WorldLogFormat::DecisionKind::Company, "run_word",
                           DungeonCompanyRules::HeardWord(heard), word, {{CompanyRules::WishKindWord(open), 0.0f}},
                           groupId);
    LOG_INFO("playerbots", "Group purpose: the dungeon party of group {} heard {} (word {})", groupId,
             DungeonCompanyRules::HeardWord(heard), word);
    if (SeeParty(groupId))
        Publish();
    return DungeonCompanyRules::Refused::None;
}

void GroupPurposeMgr::PassDungeon(uint32 from, uint32 to)
{
    if (!_book.Reseat(from, to))
    {
        LOG_ERROR("playerbots", "Group purpose: the dungeon party of {} could not pass to {}", NameOf(from),
                  NameOf(to));
        return;
    }

    PartyRecord::Pass(_parties, from, to);
    DungeonQuests::Forget(from);
    Purpose const& purpose = *_book.ByAsker(to);
    DungeonRunMgr::Instance().NotePurposeEnded(from);
    if (purpose.step == RUN_STEP)
        DungeonRunMgr::Instance().NoteRunStarted(to, purpose.group);
    if (_parties[to].heldEnd)  // passed on during the way out: a server stop saves the run as leaving
        DungeonRunMgr::Instance().NoteRunEnded(to);
    DeleteRow(from);
    Save(purpose);
    LOG_INFO("playerbots", "Group purpose: the dungeon party of group {} passes from {} to {}", purpose.group,
             NameOf(from), NameOf(to));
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

void GroupPurposeMgr::Release(uint32 groupId, std::vector<uint32> const* only)
{
    Group* group = groupId ? sGroupMgr->GetGroupByGUID(groupId) : nullptr;
    if (!group)
        return;

    // Every bot member leaves in this one call; a real player stays
    std::vector<ObjectGuid> leaving;
    for (Group::MemberSlot const& slot : group->GetMemberSlots())
    {
        if (only && std::find(only->begin(), only->end(), slot.guid.GetCounter()) == only->end())
            continue;
        Player* const member = ObjectAccessor::FindConnectedPlayer(slot.guid);
        if (member ? IsBot(member)
                   : sPlayerbotAIConfig.IsInRandomAccountList(sCharacterCache->GetCharacterAccountIdByGuid(slot.guid)))
            leaving.push_back(slot.guid);
    }
    GroupMembers::LeaveAll(groupId, leaving, "purpose_end");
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

// A test's state (dungeons-5 DN7): the dungeon party of the bot's person has wiped n times where it stands (the
// bosses down, as LookOf counts them), so a test starts at a later wipe
bool GroupPurposeMgr::HandlePurposeWipedCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::HandlePurposeWipedCommand");
    auto const [name, rest] = SplitName(args);
    Player* bot = OnlineBot(handler, name, "purpose wiped");
    if (!bot)
        return false;

    std::vector<std::string_view> const words = Words(rest);
    std::optional<uint32> const wipes = words.size() == 1 ? Acore::StringTo<uint32>(words[0]) : std::nullopt;
    if (!wipes)
    {
        handler->SendErrorMessage("GROUP purpose wiped: wants <bot> <n>");
        return false;
    }

    GroupPurposeMgr& mgr = Instance();
    mgr.Drain();
    Group const* group = bot->GetGroup();
    Purpose const* purpose = group ? mgr._book.ByGroup(group->GetGUID().GetCounter()) : nullptr;
    PartyRecord::Record* record = purpose ? Find(mgr._parties, purpose->asker) : nullptr;
    if (!record || !record->persons)
    {
        handler->SendErrorMessage("GROUP purpose wiped {}: refused, no dungeon party with a person", name);
        return false;
    }

    PartyRecord::Persons& party = *record->persons;
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    DungeonCatalog::Entry const* const entry = catalogue ? catalogue->Find(purpose->target) : nullptr;
    party.watch.wipesHere = *wipes;
    party.watch.wipePlace = mgr.LookOf(*purpose, group, PartyOf(group, entry, party), party).place;
    handler->PSendSysMessage("GROUP purpose wiped {}: ok, {} wipes at place {}", name, party.watch.wipesHere,
                             party.watch.wipePlace);
    return true;
}

bool GroupPurposeMgr::HandleCheckCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPurposeMgr::HandleCheckCommand");
    auto const [name, rest] = SplitName(args);
    // Groups-2 GR12a: leader=<name> (the group's leader) and master=none (the bot's master, as the bridge state reads
    // it) are the company's words; the others are the rules' (ParseCheck). Groups-3 GC12: finder=<state> (the group's
    // state in the dungeon finder) and role=<role> (the bot's own role there, `none` before a role check ended). GC19:
    // loot=<method> (the group's loot method)
    std::string leaderWant;
    std::string lootWant;
    std::string finderWant;
    std::string roleWant;
    bool masterNone = false;
    std::string ruleWords;
    for (std::string_view const word : Words(rest))
    {
        if (word.rfind("leader=", 0) == 0)
            leaderWant = std::string(word.substr(7));
        else if (word.rfind("loot=", 0) == 0)
            lootWant = std::string(word.substr(5));
        else if (word.rfind("finder=", 0) == 0)
            finderWant = std::string(word.substr(7));
        else if (word.rfind("role=", 0) == 0)
            roleWant = std::string(word.substr(5));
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
    std::vector<MemberPlace> places;
    for (DungeonCompanyRules::Place const& place : mgr.MemberPlaces(id))
        places.push_back(place.at);
    std::string gaps = CheckGaps(wants, members, purpose, roles, places);
    auto const gap = [&gaps](std::string const& part) { gaps += gaps.empty() ? part : "; " + part; };
    std::string const leader = group ? NameOf(group->GetLeaderGUID().GetCounter()) : std::string("none");
    if (!leaderWant.empty() && leader != leaderWant)
        gap("leader want " + leaderWant + " got " + leader);
    std::string const loot(group ? LootWord(group->GetLootMethod()) : "none");
    if (!lootWant.empty() && loot != lootWant)
        gap("loot want " + lootWant + " got " + loot);
    std::string const finder(FinderStateWord(sLFGMgr->GetState(group ? group->GetGUID() : bot->GetGUID())));
    if (!finderWant.empty() && finder != finderWant)
        gap("finder want " + finderWant + " got " + finder);
    std::string const role(FinderRoleWord(sLFGMgr->GetRoles(bot->GetGUID())));
    if (!roleWant.empty() && role != roleWant)
        gap("role want " + roleWant + " got " + role);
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
