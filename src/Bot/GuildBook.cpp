/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildBook.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "AssemblyRules.h"
#include "BotProfessionMgr.h"
#include "BotTraitMgr.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "Creature.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "DisableMgr.h"
#include "DungeonAsk.h"
#include "DungeonCatalog.h"
#include "DungeonCatalogRules.h"
#include "DungeonWishRules.h"
#include "EventLog.h"
#include "FriendMgr.h"
#include "FriendsConfig.h"
#include "GameTime.h"
#include "GroupPurposeMgr.h"
#include "GroupPurposeRules.h"
#include "Guild.h"
#include "GuildGiftVisit.h"
#include "GuildMgr.h"
#include "GuildOrderPerson.h"
#include "GuildPackets.h"
#include "GuildPersonRules.h"
#include "GuildPersons.h"
#include "GuildsConfig.h"
#include "InstanceSaveMgr.h"
#include "ItemUsageValue.h"
#include "Log.h"
#include "MapMgr.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PetitionMgr.h"
#include "PetitionPackets.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotTextMgr.h"
#include "Playerbots.h"
#include "PlayerbotsDatabase.h"
#include "QuestGroupConfig.h"
#include "RandomPlayerbotFactory.h"
#include "RandomPlayerbotMgr.h"
#include "SocialMgr.h"
#include "StarterMgr.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "TravelMgr.h"
#include "Util.h"
#include "World.h"
#include "WorldLog.h"
#include "WorldSession.h"

namespace
{
constexpr size_t LIST_LIMIT = 100;
constexpr size_t SWEEP_BOTS = 50;            // per world tick
constexpr uint32 SWEEP_EVERY_SECONDS = 5;    // between two sweeps: one place per faction each
constexpr uint32 FIRST_CENSUS_SECONDS = 60;  // after the start
constexpr uint32 CENSUS_EVERY_SECONDS = GuildRules::HOUR;
constexpr uint32 MAX_FIXTURE_DAYS = 3650;
constexpr std::string_view EVENT_AT = "at=";
constexpr std::string_view EVENT_END = "end";
constexpr std::string_view PARTIES_REFUSED = "refused";  // assembly took no party of the split
constexpr std::string_view RAID_ASKED = "asked";
constexpr std::string_view RAID_NONE = "no_raid";       // none is open and free for enough members any more
constexpr std::string_view RAID_NO_ASKER = "no_asker";  // no leader or officer there that may go to the guild's copy
constexpr std::string_view RAID_REFUSED = "refused";    // assembly refused every asker
constexpr size_t MOTD_LENGTH = 128;                     // characters: the client's limit and the core's column
constexpr std::string_view MOTD_UNSET = "unset";        // a check's word: nobody wrote a message yet
constexpr std::string_view MOTD_OF_NEW_GUILD = "No message set.";  // Guild::Create's
constexpr char const* SHOW_USAGE = "GUILDS show: wants <member or guild name>";
constexpr char const* CHECK_USAGE =
    "GUILDS check: wants <member, bot or guild name>, then any of entry=yes, entry=none, aim=, members=, target=, "
    "founder=, open=yes, open=no, wish=yes, wish=no, charter=none, charter=<stage>, free=yes, free=no, "
    "rank=<leader, officer, veteran, member, initiate or none>, event=yes, event=none, motd=yes, motd=none, motd=unset";
constexpr char const* FOUND_USAGE = "GUILDS found: wants <bot> <guild name>";
constexpr char const* JOIN_USAGE = "GUILDS join: wants <bot> <member>";
constexpr char const* LEAVE_USAGE = "GUILDS leave: wants <bot>";
constexpr char const* AIM_USAGE = "GUILDS aim: wants <member or guild name> <questing, raiding, professions or social>";
constexpr char const* RESERVE_USAGE = "GUILDS reserve: wants <bot>";
constexpr char const* RECRUIT_USAGE = "GUILDS recruit: wants <member or guild name> and maybe expect=<bot or none>";
constexpr char const* TARGET_USAGE = "GUILDS target: wants <member or guild name> <size>";
constexpr char const* AGE_USAGE = "GUILDS age: wants <member> <days> and maybe <played hours>";
constexpr char const* AWAY_USAGE = "GUILDS away: wants <member> <days>";
constexpr char const* REVIEW_USAGE = "GUILDS review: wants <member>";
constexpr char const* EVENT_USAGE = "GUILDS event: wants <member or guild name> and maybe at=<seconds> or end";
constexpr char const* CHARTER_USAGE = "GUILDS charter: wants <bot> <guild name>";

Planner::SharedSlot<Guilds::GuildView> guildViewSlot;
Planner::SharedSlot<Guilds::MasterTasks> masterTaskSlot;
Planner::SharedSlot<std::vector<GuildGiftRules::GiftPerson>> giftPersonsSlot;

uint32 Now() { return static_cast<uint32>(GameTime::GetGameTime().count()); }

uint32 Since(uint32 then, uint32 now) { return now > then ? now - then : 0; }

uint32 SincePlayed(int32 then, int32 now) { return now > then ? static_cast<uint32>(int64(now) - then) : 0; }

int32 PlayedBy(Player* bot) { return static_cast<int32>(bot->GetTotalPlayedTime()); }

ObjectGuid PlayerGuid(uint32 guid) { return ObjectGuid::Create<HighGuid::Player>(guid); }

uint32 LevelOf(uint32 guid)
{
    Player const* bot = ObjectAccessor::FindConnectedPlayer(PlayerGuid(guid));
    return bot ? bot->GetLevel() : sCharacterCache->GetCharacterLevelByGuid(PlayerGuid(guid));
}

// What the split needs of a member that came, or nothing when it is not there to be asked: gone, dead, or taken
std::optional<GuildRules::Attendee> AttendeeAt(Guilds::GuildMeeting const& meeting, uint32 guild, uint32 guid)
{
    Player* bot = ObjectAccessor::FindPlayer(PlayerGuid(guid));
    if (!bot || !GET_PLAYERBOT_AI(bot) || bot->GetGuildId() != guild || !bot->IsAlive() || bot->GetGroup() ||
        GroupPurposeMgr::Instance().ByAsker(guid) || bot->GetMapId() != meeting.map ||
        !AssemblyRules::AtMeeting(bot->GetPositionX() - meeting.x, bot->GetPositionY() - meeting.y,
                                  bot->GetPositionZ() - meeting.z))
        return std::nullopt;

    GuildRules::PartyRole role = GuildRules::PartyRole::Damage;
    AssemblyRules::Role const own = DungeonWish::AskerRole(DungeonAsk::SpecRoles(bot));
    if (own == AssemblyRules::Role::Tank)
        role = GuildRules::PartyRole::Tank;
    else if (own == AssemblyRules::Role::Healer)
        role = GuildRules::PartyRole::Healer;
    return GuildRules::Attendee{guid, role, bot->GetLevel()};
}

// The dungeons a bot of this side may ask for now, whatever its level
std::vector<GuildRules::MeetingDungeon> OpenDungeons(TeamId team)
{
    std::vector<GuildRules::MeetingDungeon> dungeons;
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    if (!catalogue)
        return dungeons;

    DungeonCatalog::Team const side = team == TEAM_HORDE ? DungeonCatalog::Team::Horde : DungeonCatalog::Team::Alliance;
    for (DungeonCatalog::Entry const& entry : catalogue->entries)
        if (entry.row.offered && entry.ReachOf(side) != DungeonCatalog::Reach::Unknown &&
            !sDisableMgr->IsDisabledFor(DISABLE_TYPE_MAP, entry.mapId, nullptr))
            dungeons.push_back({entry.row.id, entry.askFrom, entry.maxLevel});
    return dungeons;
}

bool IsCleared(InstanceSave const& save)
{
    DungeonEncounterList const* encounters = sObjectMgr->GetDungeonEncounterList(save.GetMapId(), save.GetDifficulty());
    return encounters && std::all_of(encounters->begin(), encounters->end(),
                                     [mask = save.GetCompletedEncounterMask()](DungeonEncounter const* encounter)
                                     { return mask & (1u << encounter->dbcEntry->encounterIndex); });
}

// PvE development WPE32: the raids that are open now, with the members' saves that still stand at `start`. The binds
// are the core's for every character, online or not
std::vector<GuildRules::MeetingRaid> OpenRaids(std::vector<GuildRules::Raider> const& members, uint32 start)
{
    std::vector<GuildRules::MeetingRaid> raids;
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    if (!catalogue)
        return raids;

    for (DungeonCatalog::Entry const& entry : catalogue->raids)
    {
        if (sDisableMgr->IsDisabledFor(DISABLE_TYPE_MAP, entry.mapId, nullptr))
            continue;

        GuildRules::MeetingRaid raid{entry.row.id, entry.row.tier, entry.size, entry.askFrom, entry.maxLevel, {}};
        for (GuildRules::Raider const& member : members)
        {
            InstancePlayerBind const* bind = sInstanceSaveMgr->PlayerGetBoundInstance(
                PlayerGuid(member.guid), entry.mapId, RAID_DIFFICULTY_10MAN_NORMAL);  // a Classic raid's only one
            if (!bind || !bind->perm || !bind->save)
                continue;

            time_t const ends = bind->extended ? bind->save->GetExtendedResetTime() : bind->save->GetResetTime();
            if (ends > static_cast<time_t>(start))
                raid.saves.push_back({member.guid, bind->save->GetInstanceId(), IsCleared(*bind->save)});
        }
        raids.push_back(std::move(raid));
    }
    return raids;
}

ObjectGuid ItemGuid(uint32 guid) { return ObjectGuid::Create<HighGuid::Item>(guid); }

uint32 SignaturesOf(ObjectGuid petition)
{
    Signatures const* signatures = sPetitionMgr->GetSignature(petition);
    return signatures ? static_cast<uint32>(signatures->signatureMap.size()) : 0;
}

bool InCity(Player const* player)
{
    AreaTableEntry const* zone = sAreaTableStore.LookupEntry(player->GetZoneId());
    return zone && (zone->flags & AREA_FLAG_CAPITAL);
}

// The core keeps a guild's emblem protected and offers no reader
struct EmblemReader : Guild
{
    static EmblemInfo const& Of(Guild const& guild) { return guild.*(&EmblemReader::m_emblemInfo); }
};

bool HasEmblem(Guild const& guild)
{
    EmblemInfo const& emblem = EmblemReader::Of(guild);
    return emblem.GetStyle() || emblem.GetColor() || emblem.GetBorderStyle() || emblem.GetBorderColor() ||
           emblem.GetBackgroundColor();
}

// Any that the client's designer offers but style 0, so a guild with all zeros has none
EmblemInfo DrawEmblem()
{
    uint32 const style = urand(1, 180);
    uint32 const color = urand(0, 17);
    uint32 const borderStyle = urand(0, 7);
    uint32 const borderColor = urand(0, 17);
    return EmblemInfo(style, color, borderStyle, borderColor, urand(0, 51));
}

// The core's side of a charter given up: the petition with its signatures, and the item
void EndPetition(uint32 owner, ObjectGuid charter)
{
    CharacterDatabaseTransaction transaction = CharacterDatabase.BeginTransaction();
    if (Petition const* petition = sPetitionMgr->GetPetition(charter))
    {
        for (CharacterDatabaseStatements const statement : {CHAR_DEL_PETITION_BY_ID, CHAR_DEL_PETITION_SIGNATURE_BY_ID})
        {
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(statement);
            stmt->SetData(0, petition->petitionId);
            transaction->Append(stmt);
        }
        sPetitionMgr->RemovePetition(charter);
    }

    if (Player* player = ObjectAccessor::FindConnectedPlayer(PlayerGuid(owner)))
    {
        if (Item* item = player->GetItemByGuid(charter))
            player->DestroyItem(item->GetBagSlot(), item->GetSlot(), true);
    }
    else
        for (CharacterDatabaseStatements const statement : {CHAR_DEL_CHAR_INVENTORY_BY_ITEM, CHAR_DEL_ITEM_INSTANCE})
        {
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(statement);
            stmt->SetData(0, charter.GetCounter());
            transaction->Append(stmt);
        }
    CharacterDatabase.CommitTransaction(transaction);
}

char const* YesNo(bool yes) { return yes ? "yes" : "no"; }

std::string NameOf(uint32 guid)
{
    std::string name;
    if (!guid)
        name = "none";
    else if (!sCharacterCache->GetCharacterNameByGuid(PlayerGuid(guid), name))
        name = "#" + std::to_string(guid);
    return name;
}

using Guilds::LedByPerson;
using Guilds::OnBotAccount;

uint32 TargetOf(Guild const& guild, GuildRules::Aim aim)
{
    uint32 const cap = sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
    uint32 nearCap = 0;
    for (auto const& [guid, member] : guild.GetUnorderedMembers())
        if (GuildRules::NearCap(member.GetLevel(), cap))
            ++nearCap;
    return GuildRules::Target(aim, guild.GetId(), guild.GetMemberCount(), nearCap, GuildRules::LargestRaid(cap));
}

std::vector<uint32> LevelsOf(Guild const& guild)
{
    std::vector<uint32> levels;
    levels.reserve(guild.GetMemberCount());
    for (auto const& [guid, member] : guild.GetUnorderedMembers())
        levels.push_back(sCharacterCache->GetCharacterLevelByGuid(PlayerGuid(guid)));
    return levels;
}

uint32 CountNear(std::vector<uint32> const& levels, uint32 level)
{
    return static_cast<uint32>(std::count_if(levels.begin(), levels.end(),
                                             [level](uint32 other) { return GuildRules::LevelsNear(level, other); }));
}

GuildRules::GuildFacts FactsFor(Guild const& guild, GuildBook::Entry const& entry, std::vector<uint32> const& levels,
                                uint32 level)
{
    GuildRules::GuildFacts facts;
    facts.aim = entry.aim;
    facts.members = guild.GetMemberCount();
    facts.membersNear = CountNear(levels, level);
    facts.target = entry.target;
    return facts;
}

uint32 FriendsInside(Guild const& guild, uint32 bot)
{
    uint32 inside = 0;
    std::shared_ptr<FriendRules::FriendView const> const view = Friends::View();
    for (auto const& [mate, score] : view->Of(bot))
        if (score >= sPlayerbotAIConfig.Friends.FriendScore && guild.GetUnorderedMembers().contains(mate))
            ++inside;
    return inside;
}

// What a guild has of the roles and professions its aim asks for
class Supply
{
public:
    Supply(Guild const& guild, GuildRules::Aim aim, Planner::WhoSnapshot const& who)
        : _aim(aim), _members(guild.GetMemberCount())
    {
        for (auto const& [guid, member] : guild.GetUnorderedMembers())
        {
            if (aim == GuildRules::Aim::Professions)
                for (ProfessionRules::Skill const skill : MainsOf(guid))
                    ++_crafters[skill];

            // The role of a member is known while it is online: they are counted against each other
            Planner::WhoEntry const* entry = aim == GuildRules::Aim::Raiding ? who.Find(guid) : nullptr;
            if (!entry)
                continue;

            ++_online;
            uint8 const roles = AssemblyRules::OfferedRoles(*entry);
            _tanks += AssemblyRules::RolesFit(AssemblyRules::Role::Tank, roles) ? 1 : 0;
            _healers += AssemblyRules::RolesFit(AssemblyRules::Role::Healer, roles) ? 1 : 0;
        }
    }

    bool LacksRoleOf(Planner::WhoEntry const& bot) const
    {
        if (_aim != GuildRules::Aim::Raiding)
            return false;

        uint8 const roles = AssemblyRules::OfferedRoles(bot);
        return (AssemblyRules::RolesFit(AssemblyRules::Role::Tank, roles) && GuildRules::LacksTank(_tanks, _online)) ||
               (AssemblyRules::RolesFit(AssemblyRules::Role::Healer, roles) &&
                GuildRules::LacksHealer(_healers, _online));
    }

    bool LacksCraftOf(uint32 bot) const
    {
        if (_aim != GuildRules::Aim::Professions)
            return false;

        std::vector<ProfessionRules::Skill> const mains = MainsOf(bot);
        return std::any_of(mains.begin(), mains.end(),
                           [this](ProfessionRules::Skill skill)
                           {
                               auto const crafters = _crafters.find(skill);
                               return GuildRules::LacksCraft(crafters == _crafters.end() ? 0 : crafters->second,
                                                             _members);
                           });
    }

private:
    static std::vector<ProfessionRules::Skill> MainsOf(uint32 bot)
    {
        std::vector<ProfessionRules::Skill> mains;
        if (std::optional<ProfessionRules::BotProfessions> const person = BotProfessionMgr::instance().Find(bot))
            for (ProfessionRules::Skill const skill : person->Mains)
                if (skill != ProfessionRules::Skill::None)
                    mains.push_back(skill);
        return mains;
    }

    GuildRules::Aim _aim;
    uint32 _members;
    uint32 _online = 0;
    uint32 _tanks = 0;
    uint32 _healers = 0;
    std::unordered_map<ProfessionRules::Skill, uint32> _crafters;
};

// In the world and in no person's service
bool IsItsOwn(Player* bot)
{
    PlayerbotAI* botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    return botAI && !botAI->HasGameClientMaster();
}

// Any of the online members that may invite, null when there is none. In a person's guild the right of the rank says
// who may
Player* PickInviter(Guild const& guild, Planner::WhoSnapshot const& who)
{
    bool const byRight = LedByPerson(guild);
    std::vector<Player*> inviters;
    for (auto const& [guid, member] : guild.GetUnorderedMembers())
    {
        if (!who.Find(guid) || (!byRight && !GuildRules::MayInvite(static_cast<GuildRules::Rank>(member.GetRankId()))))
            continue;

        Player* player = ObjectAccessor::FindPlayer(PlayerGuid(guid));
        if (IsItsOwn(player) && (!byRight || guild.HasRankRight(player, GR_RIGHT_INVITE)))
            inviters.push_back(player);
    }
    return inviters.empty() ? nullptr : inviters[urand(0, static_cast<uint32>(inviters.size() - 1))];
}

// Nothing in the core stops this member from inviting the newcomer, once that has left its own guild. An invitation it
// holds into this guild is as good as a new one
bool CoreAdmits(Guild const& guild, Player* inviter, Player* newcomer)
{
    uint32 const limit = sWorld->getIntConfig(CONFIG_GUILD_MEMBER_LIMIT);
    uint32 const invited = newcomer->GetGuildIdInvited();
    return inviter->GetGuildId() == guild.GetId() && guild.HasRankRight(inviter, GR_RIGHT_INVITE) &&
           (!invited || invited == guild.GetId()) && !newcomer->GetSocial()->HasIgnore(inviter->GetGUID()) &&
           (!limit || guild.GetMemberCount() < limit) && inviter->GetTeamId(true) == newcomer->GetTeamId(true);
}

// A leader that cannot leave before it hands over
bool LeadsOthers(Guild const& guild, Player const* bot)
{
    return guild.GetLeaderGUID() == bot->GetGUID() &&
           GuildRules::MustHandOver(GuildRules::Rank::Leader, guild.GetMemberCount());
}

// False when the core refuses
bool SendGuildInvite(Player* inviter, Player* newcomer, uint32 guild)
{
    if (newcomer->GetGuildIdInvited() != guild)
    {
        WorldPackets::Guild::GuildInviteByName invite{WorldPacket(CMSG_GUILD_INVITE)};
        static_cast<std::string&>(invite.Name) = newcomer->GetName();
        inviter->GetSession()->HandleGuildInviteOpcode(invite);
    }
    return newcomer->GetGuildIdInvited() == guild;
}

void SendGuildDecline(Player* bot)
{
    WorldPackets::Guild::GuildDeclineInvitation packet{WorldPacket(CMSG_GUILD_DECLINE)};
    bot->GetSession()->HandleGuildDeclineOpcode(packet);
}

std::vector<std::string_view> Words(char const* args)
{
    return GroupPurposeRules::Words(args ? std::string_view(args) : std::string_view());
}

// The text from the first word to the last one, with the blanks between them
std::string_view Span(std::string_view first, std::string_view last)
{
    return std::string_view(first.data(), static_cast<size_t>(last.data() + last.size() - first.data()));
}

// An online random bot by name, or null after the refusal was sent
Player* OnlineBot(ChatHandler* handler, char const* verb, std::string_view name)
{
    std::string const text(name);
    Player* bot = ObjectAccessor::FindPlayerByName(text);
    if (bot && sRandomPlayerbotMgr.IsRandomBot(bot))
        return bot;

    handler->SendErrorMessage("GUILDS {} {}: refused, not an online random bot", verb, text);
    return nullptr;
}

void Emit(Player* bot, char const* word, uint32 guildId, uint32 members)
{
    EventLog::Emit(bot, EventLog::EventType::Guild, word, guildId, members);
}

// Of a member that may be offline: its row has no place then
void Emit(uint32 bot, char const* word, uint32 guildId, uint32 amount)
{
    if (Player* player = ObjectAccessor::FindPlayer(PlayerGuid(bot)))
        Emit(player, word, guildId, amount);
    else
        EventLog::EmitAt(bot, WorldLogFormat::Place{}, EventLog::EventType::Guild, word, guildId, amount);
}

// The word of a member's rank; one beyond the core's five defaults reads as its number
std::string RankIn(Guild const* guild, uint32 bot)
{
    if (!guild)
        return "none";

    auto const member = guild->GetUnorderedMembers().find(bot);
    if (member == guild->GetUnorderedMembers().end())
        return "none";

    uint8 const rank = member->second.GetRankId();
    return rank < GuildRules::RANK_WORDS.size() ? std::string(GuildRules::RANK_WORDS[rank]) : std::to_string(rank);
}

// The heir leads. A leader that is there hands over by its own command, one that is gone is replaced
bool HandOver(Guild& guild, uint32 heir, Player* leader)
{
    ObjectGuid const old = guild.GetLeaderGUID();
    if (leader)
        guild.HandleSetLeader(leader->GetSession(), NameOf(heir));
    else if (guild.ChangeMemberRank(PlayerGuid(heir), GR_GUILDMASTER))
        guild.ChangeMemberRank(old, static_cast<uint8>(GuildRules::Rank::Member));

    if (guild.GetLeaderGUID() != PlayerGuid(heir))
        return false;

    Emit(heir, "leader", guild.GetId(), guild.GetMemberCount());
    return true;
}

char const* DefaultNotice(GuildRules::MeetingKind kind)
{
    return kind == GuildRules::MeetingKind::Raid
               ? "Raid on %month/%day at %time server time. Meet in %place, bring food and potions."
               : "Dungeon run on %month/%day at %time server time. Meet in %place, we go in parties of five.";
}

// The same text at each call: one row per name, and an absolute time. The language is the module's
std::string NoticeOf(Guilds::GuildMeeting const& meeting)
{
    std::tm const start = Acore::Time::TimeBreakdown(meeting.time.start);
    std::string text = PlayerbotTextMgr::instance().GetBotTextOrDefault(
        "guild_meeting_" + std::string(GuildRules::MeetingKindWord(meeting.kind)), DefaultNotice(meeting.kind),
        {{"%month", std::to_string(start.tm_mon + 1)},
         {"%day", std::to_string(start.tm_mday)},
         {"%time", Acore::StringFormat("{:02}:{:02}", start.tm_hour, start.tm_min)},
         {"%place", PlayerbotAI::GetLocalizedAreaName(sAreaTableStore.LookupEntry(meeting.area))}});
    utf8truncate(text, MOTD_LENGTH);
    return text;
}

bool ShowsNotice(Guild const& guild, Guilds::GuildMeeting const& meeting)
{
    return meeting.time.end && guild.GetMOTD() == NoticeOf(meeting);
}

// Through the leader's own right to write the message; without it online the message stays as it is
void KeepNotice(Guild& guild, Guilds::GuildMeeting const& meeting, uint32 now)
{
    GuildRules::NoticeStep const step = GuildRules::JudgeNotice(meeting.time, now, ShowsNotice(guild, meeting));
    if (step == GuildRules::NoticeStep::Keep)
        return;

    if (Player* leader = ObjectAccessor::FindPlayer(guild.GetLeaderGUID()))
        guild.HandleSetMOTD(leader->GetSession(),
                            step == GuildRules::NoticeStep::Announce ? NoticeOf(meeting) : std::string());
}

struct CheckWants
{
    std::string entry;
    std::string aim;
    std::string founder;
    std::string members;
    std::string target;
    std::string open;
    std::string wish;
    std::string charter;
    std::string free;
    std::string rank;
    std::string event;
    std::string motd;

    bool OfBot() const { return !open.empty() || !wish.empty() || !charter.empty() || !free.empty() || !rank.empty(); }
};

bool IsYesNo(std::string_view value) { return value == "yes" || value == "no"; }

bool IsYesNone(std::string_view value) { return value == "yes" || value == "none"; }

bool IsStageOrNone(std::string_view value)
{
    return value == "none" || std::find(GuildRules::CHARTER_STAGE_WORDS.begin(), GuildRules::CHARTER_STAGE_WORDS.end(),
                                        value) != GuildRules::CHARTER_STAGE_WORDS.end();
}

bool IsRankOrNone(std::string_view value)
{
    return value == "none" || std::find(GuildRules::RANK_WORDS.begin(), GuildRules::RANK_WORDS.end(), value) !=
                                  GuildRules::RANK_WORDS.end();
}

bool ParseWant(std::string_view word, CheckWants& wants)
{
    size_t const split = word.find('=');
    std::string_view const key = word.substr(0, split);
    std::string const value(word.substr(split + 1));
    uint32 number = 0;
    GuildRules::Aim aim = GuildRules::Aim::Questing;
    if (key == "entry" && IsYesNone(value))
        wants.entry = value;
    else if (key == "aim" && GuildRules::ParseAim(value, aim))
        wants.aim = value;
    else if (key == "founder" && !value.empty())
        wants.founder = value;
    else if (key == "members" && GroupPurposeRules::ParseUint(value, number))
        wants.members = value;
    else if (key == "target" && GroupPurposeRules::ParseUint(value, number))
        wants.target = value;
    else if (key == "open" && IsYesNo(value))
        wants.open = value;
    else if (key == "wish" && IsYesNo(value))
        wants.wish = value;
    else if (key == "charter" && IsStageOrNone(value))
        wants.charter = value;
    else if (key == "free" && IsYesNo(value))
        wants.free = value;
    else if (key == "rank" && IsRankOrNone(value))
        wants.rank = value;
    else if (key == "event" && IsYesNone(value))
        wants.event = value;
    else if (key == "motd" && (IsYesNone(value) || value == MOTD_UNSET))
        wants.motd = value;
    else
        return false;

    return true;
}

void Gap(std::string& gaps, char const* what, std::string const& want, std::string const& have)
{
    if (!want.empty() && want != have)
        gaps += Acore::StringFormat("{}{} {} not {}", gaps.empty() ? "" : ", ", what, have, want);
}
}  // namespace

std::shared_ptr<Guilds::GuildView const> Guilds::View()
{
    static std::shared_ptr<GuildView const> const empty = std::make_shared<GuildView const>();
    std::shared_ptr<GuildView const> view = guildViewSlot.Current();
    return view ? view : empty;
}

std::shared_ptr<std::vector<GuildGiftRules::GiftPerson> const> Guilds::GiftPersons()
{
    static std::shared_ptr<std::vector<GuildGiftRules::GiftPerson> const> const empty =
        std::make_shared<std::vector<GuildGiftRules::GiftPerson> const>();
    std::shared_ptr<std::vector<GuildGiftRules::GiftPerson> const> persons = giftPersonsSlot.Current();
    return persons ? persons : empty;
}

std::optional<Guilds::GuildMeeting> Guilds::StandingMeeting(uint32 guild, uint32 now)
{
    std::shared_ptr<GuildView const> const view = View();
    auto const row = view->find(guild);
    if (row == view->end() || !GuildRules::IsStanding(row->second.meeting.time, now))
        return std::nullopt;

    return row->second.meeting;
}

std::optional<Guilds::GuildMeeting> Guilds::MeetingOf(Player const* bot, uint32 now)
{
    std::optional<GuildMeeting> const meeting = StandingMeeting(bot->GetGuildId(), now);
    if (!meeting || meeting->kind != GuildRules::MeetingKind::Raid)
        return meeting;

    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    if (!catalogue || !DungeonCatalog::IsRaidLevel(catalogue->raids, static_cast<uint8>(bot->GetLevel())))
        return std::nullopt;
    return meeting;
}

GuildRules::MasterTask Guilds::MasterTaskOf(uint32 bot)
{
    std::shared_ptr<MasterTasks const> const tasks = masterTaskSlot.Current();
    if (!tasks)
        return GuildRules::MasterTask::None;

    auto const task = tasks->find(bot);
    return task == tasks->end() ? GuildRules::MasterTask::None : task->second;
}

void GuildBook::Load()
{
    // Runs in OnBeforeWorldInitialized, before the world thread is known to the thread checks
    uint32 const start = getMSTime();
    PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_GUILD_BOOK_ALL);
    if (PreparedQueryResult result = PlayerbotsDatabase.Query(stmt))
    {
        do
        {
            Field* fields = result->Fetch();
            uint32 const id = fields[0].Get<uint32>();
            uint8 const aim = fields[1].Get<uint8>();
            if (aim >= GuildRules::AIM_COUNT)
            {
                Drop(id, "its aim is unknown");
                continue;
            }

            Entry& entry = _entries[id];
            entry.aim = static_cast<GuildRules::Aim>(aim);
            entry.founder = fields[2].Get<uint32>();
            entry.founded = fields[3].Get<uint32>();
            entry.target = fields[4].Get<uint32>();
            entry.alone.seconds = entry.alone.stored = fields[5].Get<uint32>();
            uint8 const kind = fields[6].Get<uint8>();
            if (kind < GuildRules::MEETING_KIND_WORDS.size())
                entry.meeting = {static_cast<GuildRules::MeetingKind>(kind),
                                 {fields[7].Get<uint32>(), fields[8].Get<uint32>()},
                                 fields[9].Get<uint32>(),
                                 fields[10].Get<uint32>(),
                                 fields[11].Get<float>(),
                                 fields[12].Get<float>(),
                                 fields[13].Get<float>()};
        } while (result->NextRow());
    }

    stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_GUILD_MEMBER_ALL);
    if (PreparedQueryResult result = PlayerbotsDatabase.Query(stmt))
    {
        do
        {
            Field* fields = result->Fetch();
            uint32 const bot = fields[0].Get<uint32>();
            uint32 const id = fields[1].Get<uint32>();
            auto const entry = _entries.find(id);
            if (entry == _entries.end())
                _deletedMembers.insert({id, bot});
            else
            {
                uint32 const absent = fields[5].Get<uint32>();
                entry->second.members[bot] = {
                    fields[2].Get<uint32>(), fields[3].Get<int32>(), fields[4].Get<int32>(), {absent, absent}};
            }
        } while (result->NextRow());
    }

    std::vector<uint32> loaded;
    loaded.reserve(_entries.size());
    for (auto const& [id, entry] : _entries)
        loaded.push_back(id);
    for (uint32 const id : loaded)
        Judge(id);
    DisbandLeftovers();

    // The pool of guild names, curated and written; the founder's character draws from it (PickName)
    if (QueryResult result = CharacterDatabase.Query("SELECT {}, side, aim, tone FROM playerbots_guild_names",
                                                     RandomPlayerbotFactory::GetGuildNameSelector("name")))
    {
        do
        {
            Field* fields = result->Fetch();
            std::string name = fields[0].Get<std::string>();
            if (name.empty())
                continue;

            std::optional<GuildRules::PoolName> entry = GuildRules::ReadPoolName(
                name, fields[1].Get<std::string>(), fields[2].Get<std::string>(), fields[3].Get<std::string>());
            if (entry)
                _names.push_back(std::move(*entry));
            else
                LOG_ERROR("playerbots", "playerbots_guild_names: '{}' has an unknown side, aim or tone", name);
        } while (result->NextRow());
    }
    if (_names.empty())
        LOG_ERROR("playerbots", "No entries in playerbots_guild_names: no bot guild can be named");

    stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_GUILD_CHARTER_ALL);
    if (PreparedQueryResult result = PlayerbotsDatabase.Query(stmt))
    {
        do
        {
            Field* fields = result->Fetch();
            uint32 const owner = fields[0].Get<uint32>();
            uint8 const stage = fields[3].Get<uint8>();
            if (stage >= GuildRules::CHARTER_STAGE_COUNT)
            {
                _deletedCharters.insert(owner);
                continue;
            }

            Charter& charter = _charters[owner];
            charter.petition = fields[1].Get<uint32>();
            charter.name = fields[2].Get<std::string>();
            charter.stage = static_cast<GuildRules::CharterStage>(stage);
            charter.since = fields[4].Get<uint32>();
        } while (result->NextRow());
    }

    _orders.Load();

    PublishView();
    LOG_INFO("server.loading",
             ">> Loaded {} bot guilds ({} entries dropped), {} guild charters and {} guild orders in {} ms",
             _entries.size(), _deletes.size(), _charters.size(), _orders.Size(), GetMSTimeDiffToNow(start));
}

void GuildBook::DisbandLeftovers()
{
    std::vector<uint32> ids;
    if (QueryResult result = CharacterDatabase.Query("SELECT guildid FROM guild"))
    {
        do
        {
            ids.push_back(result->Fetch()[0].Get<uint32>());
        } while (result->NextRow());
    }

    uint32 disbanded = 0;
    for (uint32 const id : ids)
    {
        Guild* guild = sGuildMgr->GetGuildById(id);
        if (!guild)
            continue;

        // One without a random bot is not learned
        _persons.Find(id);
        std::vector<bool> memberIsBot;
        memberIsBot.reserve(guild->GetMemberCount());
        for (auto const& [guid, member] : guild->GetUnorderedMembers())
            memberIsBot.push_back(OnBotAccount(PlayerGuid(guid)));
        if (!GuildRules::DisbandsAtLoad(_entries.count(id) != 0, OnBotAccount(guild->GetLeaderGUID()), memberIsBot))
            continue;

        guild->Disband();
        delete guild;  // as the core's own disband does
        ++disbanded;
    }
    if (disbanded)
        LOG_INFO("server.loading", ">> Disbanded {} bot guilds that the guild book does not know", disbanded);
}

void GuildBook::Update()
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::Update");
    bool const enabled = GuildsConfigStorage().Enable;
    if (enabled != _viewEnabled)
        PublishView();
    if (!enabled)
        return;

    uint32 const now = Now();
    if (_arrivalsQueued.load(std::memory_order_relaxed))
        TakeArrivals();
    if (_wishesQueued.load(std::memory_order_relaxed))
        TakeWishes();
    if (_noticesQueued.load(std::memory_order_relaxed))
        TakeNotices();
    if (_giftWordsQueued.load(std::memory_order_relaxed))
        TakeGiftWords();
    if (!_entries.empty())
    {
        auto next = _entries.upper_bound(_cursor);
        if (next == _entries.end())
            next = _entries.begin();
        _cursor = next->first;
        Judge(_cursor);
        Govern(_cursor, now);
        Meet(_cursor, now);
        Recruit(_cursor, now);
        if (auto const entry = _entries.find(_cursor); entry != _entries.end())
            Guilds::LearnRecipes(entry->second.members, now);
    }
    if (GuildPersons::Looked const looked = _persons.Look(now); looked.ledByBot)
        TakeBack(looked.id);
    else if (looked.id)
        Recruit(looked.id, now);

    if (!_charters.empty())
    {
        auto next = _charters.upper_bound(_charterCursor);
        if (next == _charters.end())
            next = _charters.begin();
        _charterCursor = next->first;
        JudgeCharter(_charterCursor, now);
    }

    LookAtGiftPersons();
    _orders.Update(now, [this](uint32 id) { return StandsForOrders(id); });
    Sweep(now);
    _persons.PublishView(enabled);
    Flush();
}

void GuildBook::Shutdown()
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::Shutdown");
    // The next load disbands a guild of bots alone that is not in the book
    for (uint32 const id : _persons.LedByBots())
        TakeBack(id);
    // What was counted since the last hourly write
    for (auto const& [id, entry] : _entries)
    {
        if (entry.alone.seconds != entry.alone.stored)
            _dirty.insert(id);
        for (auto const& [bot, member] : entry.members)
            if (member.absent.seconds != member.absent.stored)
                _dirtyMembers.insert({id, bot});
    }
    _orders.Shutdown(Now());
    Flush();
    LOG_INFO("playerbots", "Guilds: {} entries, {} rows written and {} deleted since startup", _entries.size(),
             _rowsWritten, _rowsDeleted);
}

void GuildBook::ForgetBot(uint32 bot)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::ForgetBot");
    for (auto& [id, entry] : _entries)
    {
        entry.recruiting.ForgetBot(bot);
        entry.members.erase(bot);
        _dirtyMembers.erase({id, bot});
        if (entry.founder == bot)
        {
            entry.founder = 0;
            _dirty.insert(id);
        }
    }

    // The delete clears the rows itself (BotRows)
    _viewStale = _charters.erase(bot) || _viewStale;
    _dirtyCharters.erase(bot);
    _reserved.erase(bot);
    _away.erase(bot);
    _persons.ForgetBot(bot);
    _orders.ForgetBot(bot, Now());
}

Guilds::BotMembers* GuildBook::BotsOf(uint32 guild)
{
    if (auto const entry = _entries.find(guild); entry != _entries.end())
        return &entry->second.members;
    GuildPersons::Entry* persons = _persons.Find(guild);
    return persons ? &persons->members : nullptr;
}

Guilds::Recruiting* GuildBook::RecruitingOf(uint32 guild)
{
    if (auto const entry = _entries.find(guild); entry != _entries.end())
        return &entry->second.recruiting;
    GuildPersons::Entry* persons = _persons.Find(guild);
    return persons ? &persons->recruiting : nullptr;
}

bool GuildBook::StandsForOrders(uint32 guild) const
{
    if (_entries.contains(guild) || _persons.Contains(guild))
        return true;

    Guild const* inCore = sGuildMgr->GetGuildById(guild);
    return inCore && LedByPerson(*inCore);
}

GuildOrderRules::Ask GuildBook::AskOrder(GuildOrderRules::Order order)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::AskOrder");
    order.guild = sCharacterCache->GetCharacterGuildIdByGuid(PlayerGuid(order.asker));
    if (!GuildsConfigStorage().Enable || !BotsOf(order.guild) ||
        sCharacterCache->GetCharacterGuildIdByGuid(PlayerGuid(order.crafter)) != order.guild)
        return GuildOrderRules::Ask::Nobody;
    return _orders.Ask(order, Now());
}

bool GuildBook::CancelOrder(uint32 order, uint32 person)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::CancelOrder");
    return _orders.Cancel(order, person, Now());
}

void GuildBook::PushWish(GuildOrderRules::Wish wish)
{
    std::lock_guard<std::mutex> const lock(_wishesLock);
    _wishes.push_back(std::move(wish));
    _wishesQueued.store(true, std::memory_order_relaxed);
}

void GuildBook::PushNotice(uint32 bot, uint32 person, char const* detail,
                           std::vector<GuildOrderRules::Material> missing)
{
    std::lock_guard<std::mutex> const lock(_noticesLock);
    _notices.push_back({bot, person, detail, std::move(missing)});
    _noticesQueued.store(true, std::memory_order_relaxed);
}

void GuildBook::TakeNotices()
{
    std::vector<Notice> taken;
    {
        std::lock_guard<std::mutex> const lock(_noticesLock);
        taken.swap(_notices);
        _noticesQueued.store(false, std::memory_order_relaxed);
    }

    for (Notice const& notice : taken)
        Guilds::TellNotice(notice.bot, notice.person, notice.detail, notice.missing);
}

void GuildBook::TakeWishes()
{
    std::vector<GuildOrderRules::Wish> taken;
    {
        std::lock_guard<std::mutex> const lock(_wishesLock);
        taken.swap(_wishes);
        _wishesQueued.store(false, std::memory_order_relaxed);
    }

    for (GuildOrderRules::Wish const& wish : taken)
        AskFor(wish);
}

GuildOrderRules::Chosen GuildBook::AskFor(GuildOrderRules::Wish const& wish)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::AskFor");
    Guilds::BotMembers const* members = BotsOf(sCharacterCache->GetCharacterGuildIdByGuid(PlayerGuid(wish.asker)));
    if (!members)
        return {};

    GuildOrderRules::Chosen chosen = GuildOrderRules::ChooseWish(
        wish, *Guilds::OrdersOf(wish.asker),
        [&](GuildOrderRules::WishRecipe const& recipe) { return CraftersOf(*members, recipe); }, Now());
    if (chosen.answer == GuildOrderRules::Ask::Ask)
        chosen.answer = AskOrder(chosen.order);
    return chosen;
}

void GuildBook::PushGiftWord(GiftWord word)
{
    std::lock_guard<std::mutex> const lock(_giftWordsLock);
    _giftWords.push_back(std::move(word));
    _giftWordsQueued.store(true, std::memory_order_relaxed);
}

void GuildBook::TakeGiftWords()
{
    std::vector<GiftWord> taken;
    {
        std::lock_guard<std::mutex> const lock(_giftWordsLock);
        taken.swap(_giftWords);
        _giftWordsQueued.store(false, std::memory_order_relaxed);
    }

    for (GiftWord const& word : taken)
    {
        if (word.paid)
        {
            _orders.AddGiven(word.bot, word.paid, Now());
            _viewStale = true;
        }
        if (word.spare)
            if (Guilds::BotMembers* members = BotsOf(sCharacterCache->GetCharacterGuildIdByGuid(PlayerGuid(word.bot))))
                if (auto const member = members->find(word.bot); member != members->end())
                    member->second.spare = *word.spare;
        if (word.wants && word.person)
            AskPersonGift(word.person, word.bot, *word.wants);
        else if (word.wants)
            AskGift(word.bot, *word.wants);
        if (word.mount && !_orders.LowerGold(word.bot, *word.mount, Now()) && *word.mount)
            AskGift(word.bot, {.price = *word.mount});
    }
}

GuildOrderRules::Ask GuildBook::AskGift(uint32 receiver, GuildGiftRules::Offer const& offer)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::AskGift");
    uint32 const guild = sCharacterCache->GetCharacterGuildIdByGuid(PlayerGuid(receiver));
    Guilds::BotMembers const* members = BotsOf(guild);
    if (!members)
        return GuildOrderRules::Ask::Nobody;
    // Told by an older view, or behind another wish of the same visit
    if (!_orders.MayBeGiven(receiver, !offer.item))
        return GuildOrderRules::Ask::TooMany;

    GuildOrderRules::Order order;
    order.kind = GuildOrderRules::Kind::Gift;
    order.asker = receiver;
    order.crafter =
        GuildGiftRules::PickSponsor(SponsorsOf(*members, receiver), receiver, LevelOf(receiver), offer.price);
    order.item = offer.item;
    order.units = offer.units;
    order.auction = offer.auction;
    order.money = offer.price;
    if (order.crafter)
        return AskOrder(order);

    WorldLog::Decision(receiver, WorldLogFormat::DecisionKind::GuildOrder, "none",
                       GuildOrderRules::KindWord(order.kind), 0.0f,
                       {{"guild", static_cast<float>(guild)},
                        {"item", static_cast<float>(order.item)},
                        {"units", static_cast<float>(order.units)},
                        {"money", static_cast<float>(order.money)}});
    return GuildOrderRules::Ask::Nobody;
}

GuildOrderRules::Ask GuildBook::AskPersonGift(uint32 person, uint32 sponsor, GuildGiftRules::Offer const& offer)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::AskPersonGift");
    uint32 const guild = sCharacterCache->GetCharacterGuildIdByGuid(PlayerGuid(person));
    Guilds::BotMembers const* members = BotsOf(guild);
    std::shared_ptr<std::vector<GuildGiftRules::GiftPerson> const> const persons = Guilds::GiftPersons();
    auto const found = std::find_if(persons->begin(), persons->end(),
                                    [person](GuildGiftRules::GiftPerson const& each) { return each.guid == person; });
    if (!members || found == persons->end())
        return GuildOrderRules::Ask::Nobody;
    if (!_orders.MayBeGiven(person, false))
        return GuildOrderRules::Ask::TooMany;

    std::vector<GuildGiftRules::Sponsor> sponsors = SponsorsOf(*members, person);
    std::erase_if(sponsors, [sponsor](GuildGiftRules::Sponsor const& each) { return each.guid != sponsor; });
    for (GuildGiftRules::Sponsor& each : sponsors)
        each.stranger = FriendMgr::Knows(each.guid, person) < CompanyConfigStorage().KnowingOf().knowScore;

    GuildOrderRules::Order order;
    order.kind = GuildOrderRules::Kind::Gift;
    order.asker = person;
    order.crafter = GuildGiftRules::PickPersonSponsor(sponsors, person, found->facts.level, offer);
    order.item = offer.item;
    order.units = offer.units;
    order.auction = offer.auction;
    order.money = offer.price;
    if (order.crafter)
        return AskOrder(order);

    WorldLog::Decision(person, WorldLogFormat::DecisionKind::GuildOrder, "none", GuildOrderRules::KindWord(order.kind),
                       0.0f,
                       {{"guild", static_cast<float>(guild)},
                        {"item", static_cast<float>(order.item)},
                        {"units", static_cast<float>(order.units)},
                        {"money", static_cast<float>(order.money)}});
    return GuildOrderRules::Ask::Nobody;
}

void GuildBook::LookAtGiftPersons()
{
    std::shared_ptr<Planner::WhoSnapshot const> const who = Planner::Who();
    if (!who || who->sequence == _giftPersonsSeen)
        return;
    _giftPersonsSeen = who->sequence;

    auto persons = std::make_shared<std::vector<GuildGiftRules::GiftPerson>>();
    int const knowScore = CompanyConfigStorage().KnowingOf().knowScore;
    for (Planner::WhoEntry const& entry : who->persons)
    {
        Guilds::BotMembers const* members = entry.guildId ? BotsOf(entry.guildId) : nullptr;
        // Between two map updates
        Player* person = members ? ObjectAccessor::FindConnectedPlayer(PlayerGuid(entry.guid)) : nullptr;
        if (!person)
            continue;

        GuildGiftRules::GiftPerson gift;
        for (auto const& [guid, member] : *members)
            if (FriendMgr::Knows(guid, entry.guid) >= knowScore)
                gift.knowers.push_back(guid);
        if (gift.knowers.empty())
            continue;

        gift.guid = entry.guid;
        gift.guild = entry.guildId;
        gift.classId = person->getClass();
        gift.raceMask = person->getRaceMask();
        gift.facts.level = person->GetLevel();
        gift.facts.smallestBag = ItemUsageValue::SmallestBagSize(person);
        for (uint8 slot = 0; slot < GuildGiftRules::WEAR_SLOTS; ++slot)
            if (Item const* worn = person->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                gift.facts.worn[slot] = static_cast<uint16>(worn->GetTemplate()->ItemLevel);
        persons->push_back(std::move(gift));
    }
    giftPersonsSlot.Publish(std::move(persons));
}

std::vector<GuildGiftRules::Sponsor> GuildBook::SponsorsOf(Guilds::BotMembers const& members, uint32 receiver) const
{
    uint32 const now = Now();
    std::vector<GuildGiftRules::Sponsor> sponsors;
    sponsors.reserve(members.size());
    for (auto const& [guid, member] : members)
    {
        std::shared_ptr<GuildOrderRules::BotOrders const> const orders = Guilds::OrdersOf(guid);
        GuildGiftRules::Sponsor& sponsor = sponsors.emplace_back();
        sponsor.guid = guid;
        sponsor.level = LevelOf(guid);
        sponsor.generosity = BotTraitMgr::instance().Trait(guid, TraitRules::Trait::Generosity);
        sponsor.openGifts = GuildOrderRules::OpenOf(orders->toMake, GuildOrderRules::Kind::Gift);
        sponsor.offlineFor = OfflineFor(guid, member, ObjectAccessor::FindConnectedPlayer(PlayerGuid(guid)));
        sponsor.spare = member.spare;
        sponsor.givenToday = orders->given.Today(now);
    }

    for (auto const& [mate, score] : Friends::View()->Of(receiver))
        if (score >= sPlayerbotAIConfig.Friends.FriendScore)
            for (GuildGiftRules::Sponsor& sponsor : sponsors)
                sponsor.isFriend = sponsor.isFriend || sponsor.guid == mate;
    return sponsors;
}

uint32 GuildBook::OfflineFor(uint32 guid, Member const& member, Player const* bot) const
{
    if (auto const away = _away.find(guid); away != _away.end())
        return away->second;
    return bot ? 0 : std::max<uint32>(member.absent.seconds, 1);
}

uint32 GuildBook::AgeOrders(uint32 bot, uint32 seconds)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::AgeOrders");
    uint32 const aged = _orders.Age(bot, seconds, Now());
    Flush();
    return aged;
}

std::vector<GuildOrderRules::Crafter> GuildBook::CraftersOf(Guilds::BotMembers const& members,
                                                            GuildOrderRules::WishRecipe const& recipe) const
{
    std::vector<GuildOrderRules::Crafter> crafters;
    for (auto const& [guid, member] : members)
    {
        Player* bot = ObjectAccessor::FindConnectedPlayer(PlayerGuid(guid));
        if (recipe.kind == GuildOrderRules::Kind::Gather)
        {
            uint32 const value = bot                               ? bot->GetSkillValue(recipe.skill)
                                 : recipe.skill == SKILL_HERBALISM ? member.herbalism
                                 : recipe.skill == SKILL_MINING    ? member.mining
                                                                   : 0;
            if (value < recipe.reqSkill)
                continue;
        }
        else if (bot ? !bot->HasSpell(recipe.spell)
                     : !std::binary_search(member.recipes.begin(), member.recipes.end(), recipe.spell))
            continue;

        crafters.push_back({guid, OfflineFor(guid, member, bot),
                            GuildOrderRules::OpenOf(Guilds::OrdersOf(guid)->toMake, recipe.kind)});
    }
    return crafters;
}

bool GuildBook::IsOpen(uint32 bot) const
{
    return !_reserved.contains(bot) && !GuildRules::IsReserved(bot, GuildsConfigStorage().ReservedPercent);
}

bool GuildBook::IsPromised(uint32 bot) const
{
    ObjectGuid const guid = PlayerGuid(bot);
    for (auto const& [owner, charter] : _charters)
    {
        if (!GuildRules::TakesPlace(charter.stage))
            continue;
        if (owner == bot)
            return true;
        if (charter.stage != GuildRules::CharterStage::Bought)
            continue;

        Signatures const* signatures = sPetitionMgr->GetSignature(ItemGuid(charter.petition));
        if (signatures && signatures->signatureMap.contains(guid))
            return true;
    }

    return false;
}

GuildRules::FounderFacts GuildBook::FactsOf(uint32 bot) const
{
    GuildRules::FounderFacts facts;
    facts.guid = bot;
    std::optional<TraitRules::BotTraits> const traits = BotTraitMgr::instance().Find(bot);
    if (!traits)
        return facts;

    ObjectGuid const guid = PlayerGuid(bot);
    facts.wish = GuildRules::Wish(*traits);
    facts.open = IsOpen(bot);
    facts.inGuild = sCharacterCache->GetCharacterGuildIdByGuid(guid) != 0;
    if (facts.wish < GuildRules::WISH_BAR || !facts.open || facts.inGuild)
        return facts;

    facts.promised = IsPromised(bot);
    auto const charter = _charters.find(bot);
    if (charter != _charters.end() && charter->second.stage == GuildRules::CharterStage::Lapsed)
        facts.sinceLapsedCharter = Since(charter->second.since, Now());

    // Friends that are online: the others cannot sign
    if (std::shared_ptr<Planner::WhoSnapshot const> const who = Planner::Who())
        for (auto const& [mate, score] : Friends::View()->Of(bot))
            if (score >= sPlayerbotAIConfig.Friends.FriendScore && who->Find(mate) && IsOpen(mate) &&
                !sCharacterCache->GetCharacterGuildIdByGuid(PlayerGuid(mate)))
                ++facts.openGuildlessFriends;

    // Between two map updates
    if (Player const* player = ObjectAccessor::FindConnectedPlayer(guid))
        facts.copper = player->GetMoney();
    return facts;
}

uint32 GuildBook::FreePlaces(uint32 team) const
{
    uint32 living = 0;
    for (auto const& [id, entry] : _entries)
        if (Guild const* guild = sGuildMgr->GetGuildById(id))
            if (sCharacterCache->GetCharacterTeamByGuid(guild->GetLeaderGUID()) == team)
                ++living;

    uint32 charters = 0;
    for (auto const& [owner, charter] : _charters)
        if (GuildRules::TakesPlace(charter.stage) && sCharacterCache->GetCharacterTeamByGuid(PlayerGuid(owner)) == team)
            ++charters;

    return GuildRules::FreePlaces(GuildRules::Places(_teamBots[team], GuildsConfigStorage().BotsPerGuild), living,
                                  charters);
}

void GuildBook::Sweep(uint32 now)
{
    if (!_sweep)
    {
        if (now < _sweepAt)
            return;

        _sweep = Planner::Who();
        _sweepNext = 0;
        _strongest = {};
        if (!_sweep)
            return;

        if (!_censusAt)
            _censusAt = now + FIRST_CENSUS_SECONDS;
        _inCensus = now >= _censusAt;
        if (_inCensus)
            _censusAt = now + CENSUS_EVERY_SECONDS;
    }

    uint32 const life = GuildsConfigStorage().CharterSeconds;
    bool changeJudged = false;  // one a tick: the next sweep finds the others still due
    std::vector<Planner::WhoEntry> const& bots = _sweep->entries;
    for (size_t const end = std::min(_sweepNext + SWEEP_BOTS, bots.size()); _sweepNext < end; ++_sweepNext)
    {
        Planner::WhoEntry const& bot = bots[_sweepNext];
        if (bot.team >= _strongest.size())
            continue;

        if (_inCensus)
            WriteCensus(bot.guid, bot.team);
        uint32 const guild = sCharacterCache->GetCharacterGuildIdByGuid(PlayerGuid(bot.guid));
        if (!_entries.contains(guild))
            _persons.Find(guild);
        else if (!changeJudged)
            if (Player* member = ObjectAccessor::FindPlayer(PlayerGuid(bot.guid)))
                changeJudged = ReviewChange(member, now).judged;
        GuildRules::FounderFacts const facts = FactsOf(bot.guid);
        std::optional<GuildRules::FounderFacts>& strongest = _strongest[bot.team];
        if (GuildRules::MayFound(facts, life) && (!strongest || GuildRules::AsksSooner(facts, *strongest)))
            strongest = facts;
    }
    if (_sweepNext < bots.size())
        return;

    _teamBots = {};
    for (Planner::WhoEntry const& bot : bots)
        if (bot.team < _teamBots.size())
            ++_teamBots[bot.team];

    for (uint32 team = 0; team < _strongest.size(); ++team)
    {
        if (!_strongest[team])
            continue;

        // Asked again: the sweep took some ticks
        GuildRules::FounderFacts const founder = FactsOf(_strongest[team]->guid);
        uint32 const free = FreePlaces(team);
        if (free && GuildRules::MayFound(founder, life))
            Grant(founder, free, now);
    }

    _sweep.reset();
    _sweepAt = now + SWEEP_EVERY_SECONDS;
}

void GuildBook::WriteCensus(uint32 bot, uint32 team) const
{
    ObjectGuid const guid = PlayerGuid(bot);
    uint32 const level = sCharacterCache->GetCharacterLevelByGuid(guid);
    uint32 const id = sCharacterCache->GetCharacterGuildIdByGuid(guid);
    WorldLogFormat::Alternatives facts = {{"faction", static_cast<float>(team)}};
    auto const entry = _entries.find(id);
    Guild const* guild = entry == _entries.end() ? nullptr : sGuildMgr->GetGuildById(id);
    if (guild)
    {
        // Without itself
        uint32 const nearby = CountNear(LevelsOf(*guild), level);
        facts.Add({"members", static_cast<float>(guild->GetMemberCount())});
        facts.Add({"near", static_cast<float>(nearby ? nearby - 1 : 0)});
        facts.Add({"aim", static_cast<float>(entry->second.aim)});
        facts.Add({"target", static_cast<float>(entry->second.target)});
    }
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Guild, "census", IsOpen(bot) ? "open" : "reserved",
                       static_cast<float>(level), facts, id);
}

void GuildBook::Grant(GuildRules::FounderFacts const& founder, uint32 free, uint32 now)
{
    std::string const name = PickName(founder.guid);
    if (name.empty())
    {
        LOG_ERROR("playerbots", "Guilds: no name left for {}'s guild (playerbots_guild_names)", NameOf(founder.guid));
        return;
    }

    Promise(founder.guid, name, now);
    WorldLog::Decision(
        founder.guid, WorldLogFormat::DecisionKind::Guild, "found", "granted", founder.wish,
        {{"free", static_cast<float>(free)}, {"friends", static_cast<float>(founder.openGuildlessFriends)}});
}

void GuildBook::Promise(uint32 founder, std::string const& name, uint32 now)
{
    _charters[founder] = {GuildRules::CharterStage::Granted, 0, now, name};
    _deletedCharters.erase(founder);
    _dirtyCharters.insert(founder);
}

bool GuildBook::IsFreeName(std::string const& name) const
{
    // The core keeps a petition's name as escaped for its query: a quote would be read back with a backslash
    return name.find_first_of("'\"\\") == std::string::npos && ObjectMgr::IsValidCharterName(name) &&
           !sGuildMgr->GetGuildByName(name) &&
           std::none_of(_charters.begin(), _charters.end(), [&name](auto const& charter)
                        { return GuildRules::TakesPlace(charter.second.stage) && charter.second.name == name; });
}

std::string GuildBook::PickName(uint32 founder) const
{
    GuildRules::NameTaste taste;
    taste.side = sCharacterCache->GetCharacterTeamByGuid(PlayerGuid(founder));
    if (std::optional<TraitRules::BotTraits> const traits = BotTraitMgr::instance().Find(founder))
    {
        taste.aim = GuildRules::AimOf(*traits);
        taste.tone = GuildRules::ToneOf(*traits);
    }

    std::optional<std::size_t> const drawn =
        GuildRules::DrawName(_names, taste, urand(0, std::numeric_limits<uint32>::max()),
                             [this](std::string const& name) { return IsFreeName(name); });
    return drawn ? _names[*drawn].name : std::string();
}

void GuildBook::JudgeCharter(uint32 owner, uint32 now)
{
    using GuildRules::CharterStage;
    Charter& charter = _charters.at(owner);
    ObjectGuid const guid = PlayerGuid(owner);
    // Its own guild or another's: the core ends its petition with either
    if (sCharacterCache->GetCharacterGuildIdByGuid(guid))
    {
        RemoveCharter(owner);
        return;
    }

    uint32 const life = GuildsConfigStorage().CharterSeconds;
    uint32 const age = Since(charter.since, now);
    switch (charter.stage)
    {
        case CharterStage::Granted:
        {
            Petition const* petition = sPetitionMgr->GetPetitionByOwnerWithType(guid, GUILD_CHARTER_TYPE);
            if (petition && petition->petitionName == charter.name)
            {
                charter.stage = CharterStage::Bought;
                charter.petition = petition->petitionGuid.GetCounter();
                charter.since = now;
                _dirtyCharters.insert(owner);
                if (Player* player = ObjectAccessor::FindPlayer(guid))
                    Emit(player, "charter", 0, 0);
            }
            else if (GuildRules::GrantLapsed(age, life))
                Lapse(owner, "unused", 0, now);
            break;
        }
        case CharterStage::Bought:
        {
            ObjectGuid const item = ItemGuid(charter.petition);
            Player const* founder = ObjectAccessor::FindPlayer(guid);
            uint32 const signatures = SignaturesOf(item);
            if (!sPetitionMgr->GetPetition(item) || (founder && !founder->GetItemByGuid(item)))
            {
                Lapse(owner, "lost", signatures, now);
                break;
            }

            uint32 const needed = sWorld->getIntConfig(CONFIG_MIN_PETITION_SIGNS);
            GuildRules::CharterState const state = GuildRules::JudgeCharter(signatures, needed, age, life);
            if (state == GuildRules::CharterState::Lapsed)
            {
                Lapse(owner, signatures >= needed ? "unclaimed" : "short", signatures, now);
                break;
            }

            bool const full = state == GuildRules::CharterState::Full;
            _viewStale = _viewStale || full != charter.full;
            charter.full = full;
            if (!full)
                OfferCharter(owner, charter, now);
            break;
        }
        case CharterStage::Lapsed:
            if (age >= life)
                RemoveCharter(owner);
            break;
    }
}

void GuildBook::Lapse(uint32 owner, char const* why, uint32 signatures, uint32 now)
{
    Charter& charter = _charters.at(owner);
    if (charter.petition)
        EndPetition(owner, ItemGuid(charter.petition));
    charter.stage = GuildRules::CharterStage::Lapsed;
    charter.petition = 0;
    charter.since = now;
    charter.full = false;
    charter.asked.clear();
    _dirtyCharters.insert(owner);
    WorldLog::Decision(owner, WorldLogFormat::DecisionKind::Guild, "lapse", why, static_cast<float>(signatures));
}

void GuildBook::RemoveCharter(uint32 owner)
{
    _charters.erase(owner);
    _dirtyCharters.erase(owner);
    _deletedCharters.insert(owner);
}

void GuildBook::OfferCharter(uint32 owner, Charter& charter, uint32 now)
{
    if (now < charter.nextOffer)
        return;

    charter.nextOffer = now + GuildRules::OFFER_EVERY;
    Player* founder = ObjectAccessor::FindPlayer(PlayerGuid(owner));
    std::shared_ptr<Planner::WhoSnapshot const> const who = Planner::Who();
    if (!founder || !who || !founder->IsAlive() || founder->IsInCombat() || founder->IsInFlight() ||
        founder->GetMap()->Instanceable())
        return;

    std::unordered_set<uint32> friends;
    for (auto const& [mate, score] : Friends::View()->Of(owner))
        if (score >= sPlayerbotAIConfig.Friends.FriendScore)
            friends.insert(mate);

    bool const inCity = InCity(founder);
    float const sight = sPlayerbotAIConfig.SightDistance;
    Player* pick = nullptr;
    GuildRules::OfferCandidate best;
    for (Planner::WhoEntry const& entry : who->entries)
    {
        if (entry.mapId != founder->GetMapId() || entry.team != founder->GetTeamId() || entry.guid == owner ||
            charter.asked.contains(entry.guid))
            continue;

        // The snapshot is some seconds old: it only spares the lookup of who is far away
        GuildRules::OfferCandidate candidate;
        candidate.isFriend = friends.contains(entry.guid);
        candidate.yards = founder->GetExactDist2d(entry.x, entry.y);
        if (!GuildRules::MayOffer(candidate, inCity, 2.0f * sight))
            continue;

        Player* bot = ObjectAccessor::FindPlayer(PlayerGuid(entry.guid));
        if (!bot || bot->GetMap() != founder->GetMap() || bot->GetGuildId() || bot->GetGuildIdInvited() ||
            !bot->IsAlive() || !bot->InSamePhase(founder))
            continue;

        candidate.yards = founder->GetExactDist(bot);
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
        // A bot in a person's service is not the book's
        if (!botAI || botAI->HasGameClientMaster() || !GuildRules::MayOffer(candidate, inCity, sight))
            continue;

        if (!pick || GuildRules::OfferedSooner(candidate, best))
        {
            pick = bot;
            best = candidate;
        }
    }

    if (!pick)
        return;

    uint32 const guid = pick->GetGUID().GetCounter();
    charter.asked.insert(guid);
    // Its signature from before a restart stands
    Signatures const* signatures = sPetitionMgr->GetSignature(ItemGuid(charter.petition));
    if (signatures && signatures->signatureMap.contains(pick->GetGUID()))
        return;

    WorldPacket packet = PetitionPackets::Offer(ItemGuid(charter.petition), pick->GetGUID());
    founder->GetSession()->HandleOfferPetitionOpcode(packet);
}

float GuildBook::WorthToSigner(uint32 bot, uint32 owner, uint32 petition) const
{
    std::vector<uint32> members = {owner};
    if (Signatures const* signatures = sPetitionMgr->GetSignature(ItemGuid(petition)))
        for (auto const& [signer, account] : signatures->signatureMap)
            members.push_back(signer.GetCounter());

    GuildRules::GuildFacts guild;
    guild.members = static_cast<uint32>(members.size());
    uint32 const level = sCharacterCache->GetCharacterLevelByGuid(PlayerGuid(bot));
    for (uint32 const member : members)
        if (GuildRules::LevelsNear(level, sCharacterCache->GetCharacterLevelByGuid(PlayerGuid(member))))
            ++guild.membersNear;

    GuildRules::CandidateFacts candidate;
    for (auto const& [mate, score] : Friends::View()->Of(bot))
        if (score >= sPlayerbotAIConfig.Friends.FriendScore &&
            std::find(members.begin(), members.end(), mate) != members.end())
            ++candidate.friendsInside;

    std::optional<TraitRules::BotTraits> const founder = BotTraitMgr::instance().Find(owner);
    std::optional<TraitRules::BotTraits> const signer = BotTraitMgr::instance().Find(bot);
    if (founder && signer)
        candidate.aimFit = GuildRules::AimFit(*signer, GuildRules::AimOf(*founder));
    return GuildRules::WorthToBot(guild, candidate);
}

void GuildBook::AnswerOffer(Player* bot, ObjectGuid petitionGuid)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::AnswerOffer");
    Petition const* petition = sPetitionMgr->GetPetition(petitionGuid);
    if (!petition)
        return;

    uint32 const guid = bot->GetGUID().GetCounter();
    uint32 const owner = petition->ownerGuid.GetCounter();
    float const worth = WorthToSigner(guid, owner, petitionGuid.GetCounter());
    GuildRules::SignAnswer const answer =
        GuildRules::JudgeOffer(sCharacterCache->GetCharacterTeamByGuid(petition->ownerGuid) == bot->GetTeamId(),
                               IsOpen(guid), bot->GetGuildId() || bot->GetGuildIdInvited(), IsPromised(guid), worth);

    bool const signs = answer == GuildRules::SignAnswer::Signs;
    WorldPacket packet = signs ? PetitionPackets::Sign(petitionGuid) : PetitionPackets::Decline(petitionGuid);
    if (signs)
        bot->GetSession()->HandlePetitionSignOpcode(packet);
    else
        bot->GetSession()->HandlePetitionDeclineOpcode(packet);

    // The core can refuse a signature
    Signatures const* signatures = sPetitionMgr->GetSignature(petitionGuid);
    bool const signedIt = signatures && signatures->signatureMap.contains(bot->GetGUID());
    uint32 const count = SignaturesOf(petitionGuid);
    Emit(bot, signedIt ? "sign" : "decline", 0, count);
    WorldLog::Decision(guid, WorldLogFormat::DecisionKind::Guild, "sign",
                       signs && !signedIt ? std::string_view("refused") : GuildRules::SignAnswerWord(answer), worth,
                       {{"signatures", static_cast<float>(count)}}, owner);
}

namespace
{
// The facts of the rule for an invitation, by the person or by a bot of its guild, and for a charter. `person`: guid
// counter, it may be offline
GuildRules::PersonAsk AskOf(Player* bot, uint32 person)
{
    uint32 const guid = bot->GetGUID().GetCounter();
    GuildRules::PersonAsk ask;
    ask.score = FriendMgr::Knows(guid, person);
    ask.knowScore = CompanyConfigStorage().KnowingOf().knowScore;
    ask.knowWellScore = QuestGroupConfigStorage().CloseFriendScore;
    if (std::optional<TraitRules::BotTraits> const traits = BotTraitMgr::instance().Find(guid))
    {
        ask.sociability = TraitRules::Unit(*traits, TraitRules::Trait::Sociability);
        ask.loyalty = TraitRules::Unit(*traits, TraitRules::Trait::Loyalty);
    }
    if (Guild const* guild = sGuildMgr->GetGuildById(bot->GetGuildId()))
    {
        ask.guilded = true;
        ask.friendsHere = FriendsInside(*guild, guid);
        ask.rank = guild->GetLeaderGUID() == bot->GetGUID() ? GuildRules::Rank::Leader : GuildRules::Rank::Member;
    }
    return ask;
}

// The model words the answer from the starter; with no reader of the starters the bot says it plainly
void TellPerson(Player* bot, Player* person, bool charter, GuildRules::PersonAnswer answer)
{
    bool const joins = answer == GuildRules::PersonAnswer::Join;
    if (StarterMgr::Instance().HasReader())
    {
        char const* const detail =
            charter ? (joins ? "charter_join" : "charter_stranger") : (joins ? "guild_join" : "guild_stranger");
        StarterMgr::Instance().OnAnswer(bot, person, detail);
        return;
    }

    std::string const line =
        joins ? PlayerbotTextMgr::instance().GetBotTextOrDefault("guild_person_join", "Sure, count me in!", {})
              : PlayerbotTextMgr::instance().GetBotTextOrDefault("guild_person_stranger",
                                                                 "Sorry, I don't know you well enough for that.", {});
    bot->Whisper(line, LANG_UNIVERSAL, person);
}

// The row of a person's ask for one guild
void WriteAsk(Player* bot, Guild const* guild, std::string_view reason, uint32 score, uint32 friends)
{
    WorldLog::Decision(bot->GetGUID().GetCounter(), WorldLogFormat::DecisionKind::Guild, "join", reason,
                       static_cast<float>(score),
                       {{"friends", static_cast<float>(friends)},
                        {"members", static_cast<float>(guild ? guild->GetMemberCount() : 0)}},
                       guild ? guild->GetId() : 0);
}

struct PersonReply
{
    GuildRules::PersonAnswer answer = GuildRules::PersonAnswer::Stranger;
    bool joined = false;  // the core can refuse a yes
};

// The bot answers the invitation it holds into a guild by its acquaintance with the person (guid counter)
PersonReply AnswerInvitation(Player* bot, Guild const& guild, uint32 person)
{
    GuildRules::PersonAsk const ask = AskOf(bot, person);
    PersonReply reply{GuildRules::AnswerPerson(ask)};
    bool const joins = reply.answer == GuildRules::PersonAnswer::Join;
    if (joins)
    {
        WorldPackets::Guild::AcceptGuildInvite packet{WorldPacket(CMSG_GUILD_ACCEPT)};
        bot->GetSession()->HandleGuildAcceptOpcode(packet);
    }
    reply.joined = joins && bot->GetGuildId() == guild.GetId();
    if (!reply.joined)
        SendGuildDecline(bot);

    Emit(bot, reply.joined ? "join" : "decline", guild.GetId(), guild.GetMemberCount());
    WriteAsk(bot, &guild, joins && !reply.joined ? "refused" : GuildRules::PersonAnswerWord(reply.answer), ask.score,
             ask.friendsHere);
    return reply;
}
}  // namespace

void GuildBook::AnswerPersonInvite(Player* bot, Player* person)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::AnswerPersonInvite");
    // Taken back since, or answered
    uint32 const id = bot->GetGuildIdInvited();
    if (!id)
        return;

    Guild* guild = sGuildMgr->GetGuildById(id);
    if (!person || !guild)
    {
        SendGuildDecline(bot);
        return;
    }

    PersonReply const reply = AnswerInvitation(bot, *guild, person->GetGUID().GetCounter());
    if (reply.joined == (reply.answer == GuildRules::PersonAnswer::Join))
        TellPerson(bot, person, false, reply.answer);
}

void GuildBook::AnswerPersonCharter(Player* bot, Player* person, ObjectGuid petitionGuid)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::AnswerPersonCharter");
    if (!sPetitionMgr->GetPetition(petitionGuid))
        return;

    GuildRules::PersonAsk const ask = AskOf(bot, person->GetGUID().GetCounter());
    GuildRules::PersonAnswer const answer = GuildRules::AnswerPerson(ask);
    bool const signs = answer == GuildRules::PersonAnswer::Join;
    WorldPacket packet = signs ? PetitionPackets::Sign(petitionGuid) : PetitionPackets::Decline(petitionGuid);
    if (signs)
        bot->GetSession()->HandlePetitionSignOpcode(packet);
    else
        bot->GetSession()->HandlePetitionDeclineOpcode(packet);

    // The core can refuse a signature
    Signatures const* signatures = sPetitionMgr->GetSignature(petitionGuid);
    bool const signedIt = signatures && signatures->signatureMap.contains(bot->GetGUID());
    uint32 const count = SignaturesOf(petitionGuid);
    Emit(bot, signedIt ? "sign" : "decline", 0, count);
    WorldLog::Decision(bot->GetGUID().GetCounter(), WorldLogFormat::DecisionKind::Guild, "sign",
                       signs && !signedIt ? std::string_view("refused") : GuildRules::PersonAnswerWord(answer),
                       static_cast<float>(ask.score), {{"signatures", static_cast<float>(count)}},
                       person->GetGUID().GetCounter());
    if (signs == signedIt)
        TellPerson(bot, person, true, answer);
}

GuildBook::PersonPlan GuildBook::PlanWithPerson(Player* bot, Player* person, uint32 now) const
{
    using GuildRules::PersonGuild;
    Guild* own = sGuildMgr->GetGuildById(bot->GetGuildId());
    Guild* theirs = sGuildMgr->GetGuildById(person->GetGuildId());
    PersonPlan plan;
    plan.guild = theirs ? theirs : own;
    if (!plan.guild)
        return plan;

    if (own == theirs)
    {
        plan.end = PersonGuild::Together;
        return plan;
    }

    // Another person's own character is no bot that decides for itself
    if (!sRandomPlayerbotMgr.IsRandomBot(bot))
    {
        plan.end = PersonGuild::CannotNow;
        return plan;
    }

    GuildRules::PersonAsk const ask = AskOf(bot, person->GetGUID().GetCounter());
    plan.score = ask.score;
    if (theirs)
    {
        plan.inviter = person;
        plan.friends = ask.friendsHere;
        if (!theirs->HasRankRight(person, GR_RIGHT_INVITE))
            plan.end = PersonGuild::NoRight;
        else if (own && LedByPerson(*own))
            plan.end = PersonGuild::Stays;
        else
            plan.end = GuildRules::PersonGuildOf(GuildRules::AnswerPerson(ask));
        if (plan.end == PersonGuild::BotJoins && !MayMove(bot, person, *theirs, now).empty())
            plan.end = PersonGuild::CannotNow;
        return plan;
    }

    auto const found = _entries.find(own->GetId());
    if (found == _entries.end() || LedByPerson(*own))
        return plan;

    for (auto const& [guid, member] : own->GetUnorderedMembers())
        if (FriendMgr::Knows(guid, person->GetGUID().GetCounter()) >= ask.knowScore)
            ++plan.friends;
    if (!GuildRules::TakesPerson(FactsFor(*own, found->second, LevelsOf(*own), person->GetLevel()), plan.friends))
    {
        plan.end = PersonGuild::NotTaken;
        return plan;
    }

    // The asked bot itself also while it is in the person's group
    if (own->HasRankRight(bot, GR_RIGHT_INVITE))
        plan.inviter = bot;
    else if (std::shared_ptr<Planner::WhoSnapshot const> const who = Planner::Who())
        plan.inviter = PickInviter(*own, *who);
    if (!plan.inviter || !CoreAdmits(*own, plan.inviter, person))
        plan.end = PersonGuild::CannotNow;
    else
        plan.end = plan.inviter == bot ? PersonGuild::PersonJoins : PersonGuild::AskOfficer;
    return plan;
}

GuildRules::PersonGuild GuildBook::JudgePersonAsk(Player* bot, Player* person)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::JudgePersonAsk");
    PersonPlan const plan = PlanWithPerson(bot, person, Now());
    if (!GuildRules::Refuses(plan.end))
        return plan.end;

    WriteAsk(bot, plan.guild, GuildRules::PersonGuildWord(plan.end), plan.score, plan.friends);
    // The refusal's sentence cannot name anybody
    if (plan.end == GuildRules::PersonGuild::AskOfficer)
        bot->Whisper(PlayerbotTextMgr::instance().GetBotTextOrDefault("guild_person_ask_officer",
                                                                      "I can't invite anyone. Ask %name, they can.",
                                                                      {{"%name", plan.inviter->GetName()}}),
                     LANG_UNIVERSAL, person);
    return plan.end;
}

bool GuildBook::ActOnPersonAsk(Player* bot, Player* person)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::ActOnPersonAsk");
    uint32 const now = Now();
    PersonPlan const plan = PlanWithPerson(bot, person, now);
    if (plan.end == GuildRules::PersonGuild::Together)
        return true;
    if (GuildRules::Refuses(plan.end))
        return false;

    std::string_view failed;
    if (plan.end == GuildRules::PersonGuild::BotJoins)
    {
        failed = MoveTo(bot, plan.inviter, *plan.guild, now);
        Flush();
    }
    else if (SendGuildInvite(plan.inviter, person, plan.guild->GetId()))
        Emit(plan.inviter, "invite", plan.guild->GetId(), plan.guild->GetMemberCount());
    else
        failed = "refused";
    WriteAsk(bot, plan.guild, failed.empty() ? GuildRules::PersonGuildWord(plan.end) : failed, plan.score,
             plan.friends);
    return failed.empty();
}

void GuildBook::Recruit(uint32 id, uint32 now)
{
    Guilds::Recruiting* const recruiting = RecruitingOf(id);
    if (!recruiting)
        return;

    if (recruiting->invited && Since(recruiting->invitedAt, now) >= GuildRules::INVITE_ANSWERED_WITHIN)
    {
        Player* bot = ObjectAccessor::FindConnectedPlayer(PlayerGuid(recruiting->invited));
        if (bot && bot->GetGuildIdInvited() == id)
        {
            // Counted as a no, else the next search would ask the same bot again
            SendGuildDecline(bot);
            recruiting->refusals[recruiting->invited] = now;
            Emit(bot, "decline", id, sGuildMgr->GetGuildById(id)->GetMemberCount());
            WorldLog::Decision(recruiting->invited, WorldLogFormat::DecisionKind::Guild, "join", "no_answer", 0.0f, {},
                               id);
        }
        recruiting->invited = 0;
    }

    if (recruiting->nextSearch && now < recruiting->nextSearch)
        return;

    // A guild just made, learned or loaded waits its first span
    bool const due = recruiting->nextSearch != 0;
    recruiting->nextSearch = now + GuildRules::INVITE_EVERY;
    if (due)
        Invite(id, now);
}

GuildBook::Search GuildBook::Invite(uint32 id, uint32 now)
{
    using GuildRules::InviteSource;
    Search search;
    auto const found = _entries.find(id);
    Entry const* const entry = found == _entries.end() ? nullptr : &found->second;
    GuildPersons::Entry* const persons = entry ? nullptr : _persons.Find(id);
    Guild* guild = sGuildMgr->GetGuildById(id);
    if (persons && !GuildRules::BotsBringMore(guild->GetMemberCount(), persons->limit))
    {
        search.why = "its bots bring in no more members";
        return search;
    }

    Guilds::Recruiting* const recruiting = RecruitingOf(id);
    std::shared_ptr<Planner::WhoSnapshot const> const who = recruiting ? Planner::Who() : nullptr;
    Player* inviter = guild && who ? PickInviter(*guild, *who) : nullptr;
    if (!inviter)
    {
        search.why = "no member that may invite is online";
        return search;
    }

    if (recruiting->invited)
    {
        search.why = "an invitation is pending";
        return search;
    }

    std::erase_if(recruiting->refusals,
                  [now](auto const& refusal) { return Since(refusal.second, now) >= GuildRules::REFUSAL_REMEMBERED; });

    std::vector<uint32> levels;
    std::optional<Supply> supply;
    if (entry)
    {
        levels = LevelsOf(*guild);
        supply.emplace(*guild, entry->aim, *who);
    }
    std::unordered_set<uint32> seen = {inviter->GetGUID().GetCounter()};
    std::vector<GuildRules::InviteCandidate> candidates;
    auto const consider = [&](uint32 guid, InviteSource source)
    {
        Planner::WhoEntry const* listed = who->Find(guid);
        if (!listed || !seen.insert(guid).second)
            return;

        GuildRules::AskFacts ask;
        ask.inviter = static_cast<GuildRules::Rank>(inviter->GetRank());
        ask.sameFaction = listed->team == inviter->GetTeamId();
        ask.open = IsOpen(guid);
        ask.inGuild = sCharacterCache->GetCharacterGuildIdByGuid(PlayerGuid(guid)) != 0;
        ask.promised = (ask.open || !entry) && !ask.inGuild && IsPromised(guid);
        auto const refusal = recruiting->refusals.find(guid);
        if (refusal != recruiting->refusals.end())
            ask.sinceRefusal = Since(refusal->second, now);
        if ((entry ? GuildRules::MayAsk(ask) : GuildRules::MayAskForPerson(ask)) != GuildRules::AskVerdict::Ask)
            return;

        // The snapshot is some seconds old. The core drops an ignored member's invitation without a word
        Player* bot = ObjectAccessor::FindPlayer(PlayerGuid(guid));
        if (!IsItsOwn(bot) || bot->GetGuildIdInvited() || bot->GetSocial()->HasIgnore(inviter->GetGUID()))
            return;

        if (!entry)
        {
            candidates.push_back({guid, source});
            return;
        }

        GuildRules::GuildFacts const facts =
            FactsFor(*guild, *entry, levels, sCharacterCache->GetCharacterLevelByGuid(PlayerGuid(guid)));
        GuildRules::CandidateFacts candidate;
        candidate.friendsInside = FriendsInside(*guild, guid);
        if (std::optional<TraitRules::BotTraits> const traits = BotTraitMgr::instance().Find(guid))
            candidate.drive = TraitRules::Unit(*traits, TraitRules::Trait::Drive);
        candidate.fillsRole = supply->LacksRoleOf(*listed);
        candidate.bringsCraft = supply->LacksCraftOf(guid);
        candidates.push_back({guid, source, GuildRules::WorthToGuild(facts, candidate)});
    };

    uint32 const inviterGuid = inviter->GetGUID().GetCounter();
    std::shared_ptr<FriendRules::FriendView const> const friends = Friends::View();
    for (auto const& [mate, score] : friends->Of(inviterGuid))
        consider(mate,
                 score >= sPlayerbotAIConfig.Friends.FriendScore ? InviteSource::Friend : InviteSource::GroupedWith);
    for (uint32 const index : who->InZone(inviter->GetZoneId()))
        consider(who->entries[index].guid, InviteSource::Zone);

    search.candidates = candidates.size();
    std::optional<size_t> const pick =
        entry ? GuildRules::PickInvite(candidates) : GuildRules::PickForPerson(candidates, rand32());
    if (!pick)
    {
        search.why = candidates.empty() ? "nobody to ask" : "nobody is worth it to the guild";
        return search;
    }

    GuildRules::InviteCandidate const& picked = candidates[*pick];
    Player* bot = ObjectAccessor::FindPlayer(PlayerGuid(picked.guid));
    WorldPackets::Guild::GuildInviteByName packet{WorldPacket(CMSG_GUILD_INVITE)};
    static_cast<std::string&>(packet.Name) = bot->GetName();
    inviter->GetSession()->HandleGuildInviteOpcode(packet);
    if (bot->GetGuildIdInvited() != id)
    {
        search.why = "the core refused the invitation";
        return search;
    }

    recruiting->invited = picked.guid;
    recruiting->invitedAt = now;
    search.bot = picked.guid;
    search.source = picked.source;
    search.worth = picked.worthToGuild;
    Emit(inviter, "invite", id, guild->GetMemberCount());
    WorldLog::Decision(inviterGuid, WorldLogFormat::DecisionKind::Guild, "invite",
                       GuildRules::InviteSourceWord(picked.source), picked.worthToGuild,
                       {{"candidates", static_cast<float>(candidates.size())},
                        {"members", static_cast<float>(guild->GetMemberCount())},
                        {"target", static_cast<float>(entry ? entry->target : persons->limit)}},
                       picked.guid);
    return search;
}

void GuildBook::AnswerInvite(Player* bot)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::AnswerInvite");
    // Taken back since, or answered
    uint32 const id = bot->GetGuildIdInvited();
    if (!id)
        return;

    auto const found = _entries.find(id);
    Guild* guild = sGuildMgr->GetGuildById(id);
    if (found == _entries.end() && guild && LedByPerson(*guild))
    {
        AnswerForPerson(bot, *guild);
        return;
    }
    if (found == _entries.end() || !guild)
    {
        SendGuildDecline(bot);
        return;
    }

    Entry& entry = found->second;
    uint32 const guid = bot->GetGUID().GetCounter();
    GuildRules::GuildFacts const facts = FactsFor(*guild, entry, LevelsOf(*guild), bot->GetLevel());
    GuildRules::CandidateFacts candidate;
    candidate.friendsInside = FriendsInside(*guild, guid);
    if (std::optional<TraitRules::BotTraits> const traits = BotTraitMgr::instance().Find(guid))
        candidate.aimFit = GuildRules::AimFit(*traits, entry.aim);
    float const worth = GuildRules::WorthToBot(facts, candidate);
    GuildRules::SignAnswer const answer =
        GuildRules::JudgeOffer(sCharacterCache->GetCharacterTeamByGuid(guild->GetLeaderGUID()) == bot->GetTeamId(),
                               IsOpen(guid), bot->GetGuildId() != 0, IsPromised(guid), worth);

    bool const joins = answer == GuildRules::SignAnswer::Signs;
    if (joins)
    {
        WorldPackets::Guild::AcceptGuildInvite packet{WorldPacket(CMSG_GUILD_ACCEPT)};
        bot->GetSession()->HandleGuildAcceptOpcode(packet);
    }
    // The core can refuse the join, and keeps the invitation then
    bool const joined = joins && bot->GetGuildId() == id;
    if (!joined)
    {
        SendGuildDecline(bot);
        entry.recruiting.refusals[guid] = Now();
    }
    if (entry.recruiting.invited == guid)
        entry.recruiting.invited = 0;

    uint32 const members = guild->GetMemberCount();
    Emit(bot, joined ? "join" : "decline", id, members);
    WorldLog::Decision(guid, WorldLogFormat::DecisionKind::Guild, "join",
                       joined  ? std::string_view("joins")
                       : joins ? std::string_view("refused")
                               : GuildRules::SignAnswerWord(answer),
                       worth,
                       {{"friends", static_cast<float>(candidate.friendsInside)},
                        {"near", static_cast<float>(facts.membersNear)},
                        {"members", static_cast<float>(facts.members)},
                        {"fit", candidate.aimFit}},
                       id);
    if (joined)
    {
        Judge(id);
        Flush();
    }
}

void GuildBook::AnswerForPerson(Player* bot, Guild& guild)
{
    uint32 const guid = bot->GetGUID().GetCounter();
    bool const joined = AnswerInvitation(bot, guild, guild.GetLeaderGUID().GetCounter()).joined;
    Guilds::Recruiting* const recruiting = RecruitingOf(guild.GetId());
    if (!recruiting)
        return;

    if (!joined)
        recruiting->refusals[guid] = Now();
    if (recruiting->invited == guid)
        recruiting->invited = 0;
}

void GuildBook::ActAtMaster(Player* bot, ObjectGuid master)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::ActAtMaster");
    Creature* creature = bot->GetNPCIfCanInteractWith(master, UNIT_NPC_FLAG_PETITIONER);
    if (!creature || !creature->IsTabardDesigner())
        return;

    uint32 const owner = bot->GetGUID().GetCounter();
    auto const found = _charters.find(owner);
    if (found != _charters.end() && !bot->GetGuildId())
    {
        Charter const& charter = found->second;
        if (charter.stage == GuildRules::CharterStage::Granted)
        {
            EventLog::SourceScope const source("guild_charter");
            WorldPacket packet = PetitionPackets::Buy(master, charter.name);
            bot->GetSession()->HandlePetitionBuyOpcode(packet);
            JudgeCharter(owner, Now());
        }
        else if (charter.stage == GuildRules::CharterStage::Bought && charter.full)
            TurnIn(bot, ItemGuid(charter.petition));
    }
    else if (_entries.contains(bot->GetGuildId()) && _entries.at(bot->GetGuildId()).emblemFor == owner)
    {
        uint32 const id = bot->GetGuildId();
        Guild* guild = sGuildMgr->GetGuildById(id);
        if (guild && !HasEmblem(*guild))
        {
            EventLog::SourceScope const source("guild_emblem");
            guild->HandleSetEmblem(bot->GetSession(), DrawEmblem());
            if (HasEmblem(*guild))
                Emit(bot, "emblem", id, guild->GetMemberCount());
        }
        Judge(id);
    }

    Flush();
}

void GuildBook::TurnIn(Player* bot, ObjectGuid charter)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::TurnIn");
    // A second turn-in queued before the first ran finds the bot in a guild already
    if (bot->GetGuildId())
        return;

    WorldPacket packet = PetitionPackets::TurnIn(charter);
    bot->GetSession()->HandleTurnInPetitionOpcode(packet);
    Guild* guild = sGuildMgr->GetGuildById(bot->GetGuildId());
    if (!guild)
        return;

    AddEntry(bot, *guild);
    if (_charters.contains(bot->GetGUID().GetCounter()))
        RemoveCharter(bot->GetGUID().GetCounter());
    Flush();
    Emit(bot, "found", guild->GetId(), guild->GetMemberCount());
}

void GuildBook::AddEntry(Player* founder, Guild& guild)
{
    MakeEntry(guild).founder = founder->GetGUID().GetCounter();
    Judge(guild.GetId());
}

void GuildBook::TakeBack(uint32 id)
{
    Guild* guild = sGuildMgr->GetGuildById(id);
    if (!guild)
        return;

    Entry& entry = MakeEntry(*guild);
    GuildPersons::Entry kept = _persons.Release(id);
    entry.members = std::move(kept.members);
    entry.recruiting = std::move(kept.recruiting);
    for (auto const& [bot, member] : entry.members)
        _dirtyMembers.insert({id, bot});
    LOG_INFO("playerbots", "Guilds: guild {} ({}) has an entry again, {} leads it", id, guild->GetName(),
             NameOf(guild->GetLeaderGUID().GetCounter()));
    Judge(id);
}

GuildBook::Entry& GuildBook::MakeEntry(Guild& guild)
{
    uint32 const id = guild.GetId();
    Entry& entry = _entries[id];
    std::optional<TraitRules::BotTraits> const traits =
        BotTraitMgr::instance().Find(guild.GetLeaderGUID().GetCounter());
    if (traits)
        entry.aim = GuildRules::AimOf(*traits);
    entry.founded = static_cast<uint32>(guild.GetCreatedDate());
    _dirty.insert(id);
    guild.HandleSetRankInfo(static_cast<uint8>(GuildRules::Rank::Veteran), {},
                            GR_RIGHT_GCHATLISTEN | GR_RIGHT_GCHATSPEAK | GR_RIGHT_INVITE);
    return entry;
}

// No thread check here and below: Load runs before the world thread is known; the other callers check themselves
void GuildBook::Judge(uint32 id)
{
    auto const found = _entries.find(id);
    if (found == _entries.end())
        return;

    Entry& entry = found->second;
    Guild* guild = sGuildMgr->GetGuildById(id);
    if (!guild || static_cast<uint32>(guild->GetCreatedDate()) != entry.founded)
    {
        Drop(id, "the guild is gone");
        return;
    }

    if (LedByPerson(*guild))
    {
        _persons.Add(id, std::move(entry.members), std::move(entry.recruiting));
        Drop(id, "a person leads it");
        return;
    }

    if (entry.name != guild->GetName())
        entry.name = guild->GetName();

    uint32 const emblemFor = HasEmblem(*guild) ? 0 : guild->GetLeaderGUID().GetCounter();
    _viewStale = _viewStale || emblemFor != entry.emblemFor;
    entry.emblemFor = emblemFor;

    uint32 const target = entry.fixedTarget ? entry.fixedTarget : TargetOf(*guild, entry.aim);
    if (target != entry.target)
    {
        entry.target = target;
        _dirty.insert(id);
    }

    KnowMembers(id, entry, *guild, Now());
}

void GuildBook::KnowMembers(uint32 id, Entry& entry, Guild const& guild, uint32 now)
{
    Guilds::MemberChanges const changes = Guilds::SyncMembers(entry.members, guild, now);
    for (uint32 const guid : changes.gone)
    {
        _dirtyMembers.erase({id, guid});
        _deletedMembers.insert({id, guid});
    }
    for (uint32 const guid : changes.added)
        _dirtyMembers.insert({id, guid});
}

void GuildBook::TallyAbsence(uint32 id, Entry& entry, Guild const& guild, uint32 now)
{
    uint32 const elapsed = GuildRules::SinceLook(entry.lastLook, now);
    entry.lastLook = now;

    entry.alone = GuildRules::CountSpan(entry.alone, elapsed, guild.GetMemberCount() == 1);
    if (GuildRules::IsStoreDue(entry.alone))
        _dirty.insert(id);
    for (auto& [bot, member] : entry.members)
    {
        member.absent =
            GuildRules::CountSpan(member.absent, elapsed, !ObjectAccessor::FindConnectedPlayer(PlayerGuid(bot)));
        if (GuildRules::IsStoreDue(member.absent))
            _dirtyMembers.insert({id, bot});
    }
}

std::vector<GuildRules::MemberFacts> GuildBook::MembersOf(Entry const& entry, Guild const& guild, uint32 now) const
{
    std::vector<GuildRules::MemberFacts> facts;
    facts.reserve(guild.GetMemberCount());
    for (auto const& [guid, member] : guild.GetUnorderedMembers())
    {
        auto const known = entry.members.find(guid);
        if (known == entry.members.end() && !OnBotAccount(PlayerGuid(guid)))
            continue;

        // A bot that was never online since the book knows it has no row: it just joined and is not away
        bool const hasRow = known != entry.members.end();
        auto const away = _away.find(guid);
        facts.push_back({guid, hasRow ? Since(known->second.joined, now) : 0,
                         away != _away.end() ? away->second
                         : hasRow            ? known->second.absent.seconds
                                             : 0,
                         static_cast<GuildRules::Rank>(member.GetRankId())});
    }
    return facts;
}

void GuildBook::Govern(uint32 id, uint32 now)
{
    auto const found = _entries.find(id);
    Guild* guild = found == _entries.end() ? nullptr : sGuildMgr->GetGuildById(id);
    if (!guild)
        return;

    Entry& entry = found->second;
    TallyAbsence(id, entry, *guild, now);
    uint32 leader = guild->GetLeaderGUID().GetCounter();
    if (GuildRules::GuildEnds(guild->GetMemberCount(), entry.alone.seconds))
    {
        Remove(leader, id);
        return;
    }

    std::vector<GuildRules::MemberFacts> const members = MembersOf(entry, *guild, now);
    if (std::any_of(members.begin(), members.end(), [leader](GuildRules::MemberFacts const& member)
                    { return member.guid == leader && GuildRules::LeaderGone(member.offlineFor); }))
        if (std::optional<uint32> const heir = GuildRules::PickSuccessor(members, leader))
            if (HandOver(*guild, *heir, nullptr))
                leader = *heir;

    std::vector<GuildRules::Rank> const ranks = GuildRules::AssignRanks(members, leader);
    for (size_t i = 0; i < members.size(); ++i)
    {
        uint32 const guid = members[i].guid;
        uint8 const rank = static_cast<uint8>(ranks[i]);
        if (guid != leader && guild->GetUnorderedMembers().at(guid).GetRankId() != rank &&
            guild->ChangeMemberRank(PlayerGuid(guid), rank))
            Emit(guid, "rank", id, rank);
    }
}

void GuildBook::Meet(uint32 id, uint32 now)
{
    auto const found = _entries.find(id);
    Guild* guild = found == _entries.end() ? nullptr : sGuildMgr->GetGuildById(id);
    if (!guild)
        return;

    Entry& entry = found->second;
    if (!GuildRules::IsStanding(entry.meeting.time, now) && guild->GetMemberCount() >= GuildRules::MEETING_MEMBERS)
        PlanNext(id, entry.meeting.time, now);
    if (!entry.formed && entry.meeting.kind == GuildRules::MeetingKind::Raid && now >= entry.nextRaidAsk &&
        GuildRules::IsTimeToRaid(entry.meeting.time, now))
        AskRaid(id, entry, *guild, now);
    if (!entry.formed && GuildRules::IsTimeToForm(entry.meeting.time, now))
    {
        entry.formed = true;
        FormParties(id, entry, *guild);
    }
    KeepNotice(*guild, entry.meeting, now);
}

std::vector<GuildRules::Raider> GuildBook::ActiveOf(Entry const& entry, Guild const& guild, uint32 now) const
{
    std::vector<GuildRules::Raider> active;
    for (GuildRules::MemberFacts const& member : MembersOf(entry, guild, now))
        if (GuildRules::IsActive(member))
            active.push_back({member.guid, sCharacterCache->GetCharacterLevelByGuid(PlayerGuid(member.guid))});
    return active;
}

void GuildBook::AskRaid(uint32 id, Entry& entry, Guild const& guild, uint32 now)
{
    entry.nextRaidAsk = now + GuildRules::RAID_ASK_EVERY;
    std::vector<GuildRules::Raider> const active = ActiveOf(entry, guild, now);
    std::vector<GuildRules::MeetingRaid> const raids = OpenRaids(active, now);
    std::optional<GuildRules::RaidChoice> const choice = GuildRules::PickRaid(entry.aim, active, raids);
    std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current();
    DungeonCatalog::Entry const* const raid = choice && catalogue ? catalogue->FindRaid(raids[choice->at].id) : nullptr;

    std::string_view word = RAID_NONE;
    uint32 asker = guild.GetLeaderGUID().GetCounter();
    std::vector<uint32> came;
    if (raid)
    {
        std::vector<GuildRules::RaidLead> present;
        for (uint32 const guid : entry.arrived)
        {
            if (!AttendeeAt(entry.meeting, id, guid))
                continue;

            came.push_back(guid);
            Player* bot = ObjectAccessor::FindPlayer(PlayerGuid(guid));
            DungeonCatalog::RaidFacts const facts = DungeonCatalog::RaidFactsOf(bot, *raid);
            bool const mayGo = DungeonCatalog::CheckRaider(*raid, true, static_cast<uint8>(bot->GetLevel()), facts,
                                                           choice->copy) == DungeonCatalog::RaidRefusal::None;
            present.push_back({guid, static_cast<GuildRules::Rank>(bot->GetRank()), facts.copy, mayGo});
        }

        std::vector<uint32> const askers = GuildRules::RaidAskers(std::move(present), choice->copy);
        word = askers.empty() ? RAID_NO_ASKER : RAID_REFUSED;
        for (uint32 const guid : askers)
        {
            std::vector<uint32> others;
            std::copy_if(came.begin(), came.end(), std::back_inserter(others),
                         [guid](uint32 member) { return member != guid; });
            Player* bot = ObjectAccessor::FindPlayer(PlayerGuid(guid));
            if (!DungeonAsk::AskForRaid(bot, *raid, std::move(others)).empty())
                continue;

            Emit(bot, "raid", id, raid->row.id);
            word = RAID_ASKED;
            asker = guid;
            entry.formed = true;
            break;
        }
    }

    if (word == entry.raidWord)
        return;

    entry.raidWord = word;
    WorldLog::Decision(asker, WorldLogFormat::DecisionKind::Guild, "raid", word,
                       static_cast<float>(raid ? raid->row.id : 0),
                       {{"attendees", static_cast<float>(came.size())},
                        {"arrived", static_cast<float>(entry.arrived.size())},
                        {"copy", static_cast<float>(choice ? choice->copy : 0)}},
                       id);
}

void GuildBook::PushArrival(uint32 guild, uint32 bot)
{
    std::lock_guard<std::mutex> const lock(_arrivalsLock);
    _arrivals.emplace_back(guild, bot);
    _arrivalsQueued.store(true, std::memory_order_relaxed);
}

void GuildBook::TakeArrivals()
{
    std::vector<std::pair<uint32, uint32>> taken;
    {
        std::lock_guard<std::mutex> const lock(_arrivalsLock);
        taken.swap(_arrivals);
        _arrivalsQueued.store(false, std::memory_order_relaxed);
    }

    for (auto const& [guild, bot] : taken)
        if (auto const found = _entries.find(guild); found != _entries.end())
            found->second.arrived.insert(bot);
}

void GuildBook::FormParties(uint32 id, Entry const& entry, Guild const& guild)
{
    std::vector<GuildRules::Attendee> attendees;
    for (uint32 const bot : entry.arrived)
        if (std::optional<GuildRules::Attendee> const attendee = AttendeeAt(entry.meeting, id, bot))
            attendees.push_back(*attendee);

    size_t const came = attendees.size();
    TeamId const team = static_cast<TeamId>(sCharacterCache->GetCharacterTeamByGuid(guild.GetLeaderGUID()));
    GuildRules::MeetingSplit const split =
        GuildRules::SplitMeeting(std::move(attendees), OpenDungeons(team), id, entry.meeting.time.start);
    uint32 asked = 0;
    for (GuildRules::MeetingParty const& party : split.parties)
        if (AskParty(id, party))
            ++asked;

    std::string_view const reason =
        !split.parties.empty() && !asked ? PARTIES_REFUSED : GuildRules::SplitEndWord(split.end);
    WorldLog::Decision(guild.GetLeaderGUID().GetCounter(), WorldLogFormat::DecisionKind::Guild, "party", reason,
                       static_cast<float>(asked),
                       {{"attendees", static_cast<float>(came)},
                        {"arrived", static_cast<float>(entry.arrived.size())},
                        {"split", static_cast<float>(split.parties.size())}},
                       id);
}

bool GuildBook::AskParty(uint32 id, GuildRules::MeetingParty const& party) const
{
    std::vector<uint32> askers = {party.asker};
    std::copy_if(party.members.begin(), party.members.end(), std::back_inserter(askers),
                 [&party](uint32 member) { return member != party.asker; });
    for (uint32 const asker : askers)
    {
        Player* bot = ObjectAccessor::FindPlayer(PlayerGuid(asker));
        if (!bot)
            continue;

        std::vector<uint32> others;
        std::copy_if(party.members.begin(), party.members.end(), std::back_inserter(others),
                     [asker](uint32 member) { return member != asker; });
        if (DungeonAsk::AskFor(bot, party.dungeon, std::move(others)).empty())
        {
            Emit(bot, "party", id, party.dungeon);
            return true;
        }
    }
    return false;
}

std::string_view GuildBook::PlanNext(uint32 id, GuildRules::Meeting const& last, uint32 now)
{
    Entry& entry = _entries.at(id);
    Guild const& guild = *sGuildMgr->GetGuildById(id);
    std::vector<GuildRules::Raider> const active = ActiveOf(entry, guild, now);
    std::vector<uint32> levels;
    for (GuildRules::Raider const& member : active)
        levels.push_back(member.level);

    GuildRules::LevelBand const band = GuildRules::FullestBand(std::move(levels));
    std::optional<GuildRules::Meeting> const time =
        GuildRules::PlanMeeting({id, entry.aim, band.members, last, now, GuildsConfigStorage().EventGapSeconds});
    if (!time)
        return "too few members of one level band, or one stands";

    std::vector<GuildRules::MeetingRaid> const raids =
        entry.aim == GuildRules::Aim::Raiding ? OpenRaids(active, time->start) : std::vector<GuildRules::MeetingRaid>();
    std::optional<GuildRules::RaidChoice> const raid = GuildRules::PickRaid(entry.aim, active, raids);
    GuildRules::MeetingKind const kind = raid ? GuildRules::MeetingKind::Raid : GuildRules::MeetingKind::DungeonRun;
    std::shared_ptr<Planner::WhoSnapshot const> const who = Planner::Who();
    std::vector<GuildRules::MeetingSpot> members;
    for (auto const& [guid, level] : active)
        if (raid ? GuildRules::IsInRaidBand(raids[raid->at], level) : GuildRules::IsInBand(band, level))
            if (Planner::WhoEntry const* listed = who ? who->Find(guid) : nullptr)
                members.push_back({listed->mapId, listed->zoneId, listed->x, listed->y});
    if (members.empty())
        return "none of its level band is online";

    TeamId const team = static_cast<TeamId>(sCharacterCache->GetCharacterTeamByGuid(guild.GetLeaderGUID()));
    std::vector<TravelMgr::InnInfo> const& inns = sTravelMgr.GetInns(team);
    std::vector<WorldLocation> const capitals = sTravelMgr.CapitalSpots(team);
    std::vector<GuildRules::MeetingPlace> places;  // the inns, then the capitals
    places.reserve(inns.size() + capitals.size());
    for (TravelMgr::InnInfo const& inn : inns)
        places.push_back({{inn.loc.GetMapId(), inn.zoneId, inn.loc.GetPositionX(), inn.loc.GetPositionY()}, false});
    for (WorldLocation const& spot : capitals)
        places.push_back({{spot.GetMapId(), 0, spot.GetPositionX(), spot.GetPositionY()}, true});
    std::optional<size_t> const place = GuildRules::PickMeetingPlace(id, members, places);
    if (!place)
        return "its side has no place";

    bool const inn = *place < inns.size();
    WorldLocation const& spot = inn ? inns[*place].loc : capitals[*place - inns.size()];
    uint32 const area = inn ? inns[*place].areaId : sMapMgr->GetZoneId(PHASEMASK_NORMAL, spot);
    entry.meeting = {kind,
                     GuildRules::MeetingFrom(time->start, kind),
                     area,
                     spot.GetMapId(),
                     spot.GetPositionX(),
                     spot.GetPositionY(),
                     spot.GetPositionZ()};
    entry.arrived.clear();
    entry.formed = false;
    entry.nextRaidAsk = 0;
    entry.raidWord = {};
    _dirty.insert(id);
    Emit(guild.GetLeaderGUID().GetCounter(), "event", id, band.members);
    return {};
}

void GuildBook::Remove(uint32 bot, uint32 id)
{
    // The core disbands and frees the guild with its last member: resolved anew
    sGuildMgr->GetGuildById(id)->DeleteMember(PlayerGuid(bot), false, false, true);
    Guild const* guild = sGuildMgr->GetGuildById(id);
    Emit(bot, "leave", id, guild ? guild->GetMemberCount() : 0);
    if (!guild)
        Emit(bot, "dissolve", id, 0);
    Judge(id);
}

GuildBook::Review GuildBook::ReviewChange(Player* bot, uint32 now)
{
    Review review;
    uint32 const guid = bot->GetGUID().GetCounter();
    uint32 const id = bot->GetGuildId();
    auto const found = _entries.find(id);
    Guild const* guild = found == _entries.end() ? nullptr : sGuildMgr->GetGuildById(id);
    std::shared_ptr<Planner::WhoSnapshot const> const who = Planner::Who();
    if (!guild || !who)
    {
        review.why = "no bot guild";
        return review;
    }

    Entry& here = found->second;
    auto const member = here.members.find(guid);
    if (member == here.members.end() || !IsOpen(guid) || !IsItsOwn(bot))
    {
        review.why = "not its own to judge";
        return review;
    }

    GuildRules::ChangeFacts facts;
    int32 const played = PlayedBy(bot);
    facts.sinceJudged = SincePlayed(member->second.judgedPlayed, played);
    facts.sinceJoined = SincePlayed(member->second.joinedPlayed, played);
    if (!GuildRules::ChangeIsDue(facts.sinceJudged, facts.sinceJoined))
    {
        review.why = "too early";
        return review;
    }

    member->second.judgedPlayed = played;
    _dirtyMembers.insert({id, guid});
    review.judged = true;

    // Its friends' guilds, and some raiding guild of its faction it heard of
    std::map<uint32, uint32> friendsIn;
    for (auto const& [mate, score] : Friends::View()->Of(guid))
        if (score >= sPlayerbotAIConfig.Friends.FriendScore)
            ++friendsIn[sCharacterCache->GetCharacterGuildIdByGuid(PlayerGuid(mate))];
    facts.friendsHere = friendsIn[id];

    std::vector<std::pair<uint32, uint32>> offers;  // the guild, the friends in it
    uint32 raiding = 0;
    uint32 raidingSeen = 0;
    for (auto const& [other, entry] : _entries)
    {
        Guild const* there = other == id ? nullptr : sGuildMgr->GetGuildById(other);
        if (!there || sCharacterCache->GetCharacterTeamByGuid(there->GetLeaderGUID()) != bot->GetTeamId())
            continue;

        if (auto const friends = friendsIn.find(other); friends != friendsIn.end())
            offers.push_back(*friends);
        else if (entry.aim == GuildRules::Aim::Raiding && !urand(0, raidingSeen++))
            raiding = other;
    }
    std::stable_sort(offers.begin(), offers.end(), [](auto const& a, auto const& b) { return a.second > b.second; });
    if (raiding)
        offers.push_back({raiding, 0});

    std::optional<TraitRules::BotTraits> const traits = BotTraitMgr::instance().Find(guid);
    if (traits)
    {
        facts.loyalty = TraitRules::Unit(*traits, TraitRules::Trait::Loyalty);
        facts.drive = TraitRules::Unit(*traits, TraitRules::Trait::Drive);
    }
    facts.nearCap = GuildRules::NearCap(bot->GetLevel(), sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL));
    facts.aimHere = here.aim;

    // The row tells of the guild it goes to or failed to reach, else of the one with the most friends
    GuildRules::ChangeFacts told = facts;
    uint32 toldId = 0;
    std::string_view reason = GuildRules::ChangeWord(GuildRules::Change::Stay);
    Planner::WhoEntry const* listed = who->Find(guid);
    for (auto const& [other, friends] : offers)
    {
        Entry const& entry = _entries.at(other);
        Guild& there = *sGuildMgr->GetGuildById(other);
        GuildRules::GuildFacts const guildFacts = FactsFor(there, entry, LevelsOf(there), bot->GetLevel());
        Supply const supply(there, entry.aim, *who);
        GuildRules::CandidateFacts candidate;
        candidate.friendsInside = friends;
        candidate.drive = facts.drive;
        candidate.aimFit = traits ? GuildRules::AimFit(*traits, entry.aim) : 0.0f;
        candidate.fillsRole = listed && supply.LacksRoleOf(*listed);
        candidate.bringsCraft = supply.LacksCraftOf(guid);
        facts.friendsThere = friends;
        facts.aimThere = entry.aim;
        facts.worthThereToGuild = GuildRules::WorthToGuild(guildFacts, candidate);
        facts.worthThereToBot = GuildRules::WorthToBot(guildFacts, candidate);
        GuildRules::Change const change = GuildRules::JudgeChange(facts);
        if (!toldId || change != GuildRules::Change::Stay)
        {
            told = facts;
            toldId = other;
        }
        if (change == GuildRules::Change::Stay)
            continue;

        // `here` may be gone after it
        Player* inviter = PickInviter(there, *who);
        std::string_view const failed = inviter ? MoveTo(bot, inviter, there, now) : "no_inviter";
        reason = failed.empty() ? GuildRules::ChangeWord(change) : failed;
        if (failed.empty())
        {
            review.change = change;
            break;
        }
        if (bot->GetGuildId() != id)
            break;
    }

    if (review.change == GuildRules::Change::Stay)
        review.why = toldId ? reason : "no other guild";
    WorldLog::Decision(guid, WorldLogFormat::DecisionKind::Guild, "change", reason, told.worthThereToBot,
                       {{"friends_here", static_cast<float>(told.friendsHere)},
                        {"friends_there", static_cast<float>(told.friendsThere)},
                        {"loyalty", told.loyalty},
                        {"drive", told.drive}},
                       toldId);
    return review;
}

std::optional<uint32> GuildBook::HeirOf(Guild const& guild, uint32 now) const
{
    auto const found = _entries.find(guild.GetId());
    if (found == _entries.end())
        return std::nullopt;

    return GuildRules::PickSuccessor(MembersOf(found->second, guild, now), guild.GetLeaderGUID().GetCounter());
}

std::string_view GuildBook::MayMove(Player* bot, Player* inviter, Guild const& there, uint32 now) const
{
    if (!CoreAdmits(there, inviter, bot))
        return "refused";

    Guild const* here = sGuildMgr->GetGuildById(bot->GetGuildId());
    return here && LeadsOthers(*here, bot) && !HeirOf(*here, now) ? "no_heir" : "";
}

std::string_view GuildBook::MoveTo(Player* bot, Player* inviter, Guild& there, uint32 now)
{
    // All that the core would refuse, before the leave
    if (std::string_view const kept = MayMove(bot, inviter, there, now); !kept.empty())
        return kept;

    uint32 const from = bot->GetGuildId();
    uint32 const to = there.GetId();
    if (Guild* here = sGuildMgr->GetGuildById(from))
    {
        if (LeadsOthers(*here, bot) && !HandOver(*here, *HeirOf(*here, now), bot))
            return "no_heir";

        // The core disbands and frees a guild that its last member leaves: resolved anew
        WorldPackets::Guild::GuildLeave leave{WorldPacket(CMSG_GUILD_LEAVE)};
        bot->GetSession()->HandleGuildLeaveOpcode(leave);
        if (bot->GetGuildId())
            return "refused";

        here = sGuildMgr->GetGuildById(from);
        Emit(bot, "leave", from, here ? here->GetMemberCount() : 0);
        if (!here)
            Emit(bot, "dissolve", from, 0);
    }

    SendGuildInvite(inviter, bot, to);
    WorldPackets::Guild::AcceptGuildInvite accept{WorldPacket(CMSG_GUILD_ACCEPT)};
    bot->GetSession()->HandleGuildAcceptOpcode(accept);
    bool const joined = bot->GetGuildId() == to;
    if (joined)
        Emit(bot, "join", to, there.GetMemberCount());
    else
    {
        LOG_ERROR("playerbots", "Guilds: {} left guild {} and the core did not let it join guild {}", bot->GetName(),
                  from, to);
        SendGuildDecline(bot);
    }

    Judge(from);
    Judge(to);
    return joined ? "" : "join_failed";
}

void GuildBook::Drop(uint32 id, char const* why)
{
    auto const found = _entries.find(id);
    LOG_INFO("playerbots", "Guilds: the entry of guild {} ({}) is dropped, {}", id,
             found == _entries.end() ? std::string() : found->second.name, why);
    if (found != _entries.end())
        _entries.erase(found);
    _dirty.erase(id);
    // The rows of its members go with it
    std::erase_if(_dirtyMembers, [id](auto const& member) { return member.first == id; });
    std::erase_if(_deletedMembers, [id](auto const& member) { return member.first == id; });
    _deletes.insert(id);
}

void GuildBook::Flush()
{
    bool const bookChanged = !_dirty.empty() || !_deletes.empty() || !_dirtyCharters.empty() ||
                             !_deletedCharters.empty() || !_dirtyMembers.empty() || !_deletedMembers.empty();
    _viewStale = _viewStale || bookChanged;
    if (!bookChanged && !_orders.HasWrites())
    {
        if (_viewStale)
            PublishView();
        return;
    }

    PlayerbotsDatabaseTransaction transaction = PlayerbotsDatabase.BeginTransaction();
    _orders.Write(transaction);
    for (uint32 const id : _deletes)
    {
        PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_GUILD_BOOK);
        stmt->SetData(0, id);
        transaction->Append(stmt);

        stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_GUILD_MEMBERS);
        stmt->SetData(0, id);
        transaction->Append(stmt);
    }

    // A row names its guild, so a leave written after the join of another guild does not take the new row
    for (auto const& [id, bot] : _deletedMembers)
    {
        PlayerbotsDatabasePreparedStatement* stmt =
            PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_GUILD_MEMBER);
        stmt->SetData(0, bot);
        stmt->SetData(1, id);
        transaction->Append(stmt);
    }

    for (auto const& [id, bot] : _dirtyMembers)
    {
        Member& member = _entries.at(id).members.at(bot);
        PlayerbotsDatabasePreparedStatement* stmt =
            PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_REP_GUILD_MEMBER);
        stmt->SetData(0, bot);
        stmt->SetData(1, id);
        stmt->SetData(2, member.joined);
        stmt->SetData(3, member.joinedPlayed);
        stmt->SetData(4, member.judgedPlayed);
        stmt->SetData(5, member.absent.seconds);
        member.absent.stored = member.absent.seconds;
        transaction->Append(stmt);
    }

    for (uint32 const id : _dirty)
    {
        Entry& entry = _entries.at(id);
        PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_REP_GUILD_BOOK);
        stmt->SetData(0, id);
        stmt->SetData(1, static_cast<uint8>(entry.aim));
        stmt->SetData(2, entry.founder);
        stmt->SetData(3, entry.founded);
        stmt->SetData(4, entry.target);
        stmt->SetData(5, entry.alone.seconds);
        stmt->SetData(6, static_cast<uint8>(entry.meeting.kind));
        stmt->SetData(7, entry.meeting.time.start);
        stmt->SetData(8, entry.meeting.time.end);
        stmt->SetData(9, entry.meeting.area);
        stmt->SetData(10, entry.meeting.map);
        stmt->SetData(11, entry.meeting.x);
        stmt->SetData(12, entry.meeting.y);
        stmt->SetData(13, entry.meeting.z);
        entry.alone.stored = entry.alone.seconds;
        transaction->Append(stmt);
    }

    for (uint32 const owner : _deletedCharters)
    {
        PlayerbotsDatabasePreparedStatement* stmt =
            PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_GUILD_CHARTER);
        stmt->SetData(0, owner);
        transaction->Append(stmt);
    }

    for (uint32 const owner : _dirtyCharters)
    {
        Charter const& charter = _charters.at(owner);
        PlayerbotsDatabasePreparedStatement* stmt =
            PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_REP_GUILD_CHARTER);
        stmt->SetData(0, owner);
        stmt->SetData(1, charter.petition);
        stmt->SetData(2, charter.name);
        stmt->SetData(3, static_cast<uint8>(charter.stage));
        stmt->SetData(4, charter.since);
        transaction->Append(stmt);
    }

    _rowsDeleted += _deletes.size() + _deletedCharters.size() + _deletedMembers.size();
    _rowsWritten += _dirty.size() + _dirtyCharters.size() + _dirtyMembers.size();
    _deletedMembers.clear();
    _dirtyMembers.clear();
    _deletes.clear();
    _dirty.clear();
    _deletedCharters.clear();
    _dirtyCharters.clear();
    PlayerbotsDatabase.CommitTransaction(transaction);
    if (_viewStale)
        PublishView();
    _orders.PublishView(_viewEnabled);
}

void GuildBook::PublishView()
{
    _viewEnabled = GuildsConfigStorage().Enable;
    _viewStale = false;
    auto view = std::make_shared<Guilds::GuildView>();
    if (_viewEnabled)
        for (auto const& [id, entry] : _entries)
            view->emplace(id, Guilds::ViewRow{entry.aim, entry.target, entry.meeting});
    guildViewSlot.Publish(std::move(view));

    auto tasks = std::make_shared<Guilds::MasterTasks>();
    if (_viewEnabled)
    {
        for (auto const& [owner, charter] : _charters)
            if (charter.stage == GuildRules::CharterStage::Granted)
                tasks->emplace(owner, GuildRules::MasterTask::BuyCharter);
            else if (charter.full)
                tasks->emplace(owner, GuildRules::MasterTask::TurnIn);
        for (auto const& [id, entry] : _entries)
            if (entry.emblemFor)
                tasks->emplace(entry.emblemFor, GuildRules::MasterTask::BuyEmblem);
    }
    masterTaskSlot.Publish(std::move(tasks));
    _persons.PublishView(_viewEnabled);
    _orders.PublishView(_viewEnabled);
}

GuildBook::Subject GuildBook::Find(std::string_view text) const
{
    Subject subject;
    std::string const name(text);
    subject.guild = sGuildMgr->GetGuildByName(name);
    if (!subject.guild)
    {
        std::string character = name;
        normalizePlayerName(character);
        if (ObjectGuid const guid = sCharacterCache->GetCharacterGuidByName(character))
        {
            subject.guild = sGuildMgr->GetGuildById(sCharacterCache->GetCharacterGuildIdByGuid(guid));
            if (sPlayerbotAIConfig.IsInRandomAccountList(sCharacterCache->GetCharacterAccountIdByGuid(guid)))
                subject.bot = guid.GetCounter();
        }
    }

    if (subject.guild)
        subject.id = subject.guild->GetId();
    else
        for (auto const& [id, entry] : _entries)
            if (entry.name == name)
                subject.id = id;

    auto const found = _entries.find(subject.id);
    if (found != _entries.end())
        subject.entry = &found->second;
    return subject;
}

std::string GuildBook::Describe(Subject const& subject) const
{
    std::string text = subject.guild ? Acore::StringFormat("guild {} {}, members {}, leader {}", subject.id,
                                                           subject.guild->GetName(), subject.guild->GetMemberCount(),
                                                           NameOf(subject.guild->GetLeaderGUID().GetCounter()))
                                     : std::string("no guild");
    if (Entry const* entry = subject.entry)
    {
        text +=
            Acore::StringFormat(", entry yes, aim {}, founder {}, founded {}, target {}",
                                GuildRules::AimWord(entry->aim), NameOf(entry->founder), entry->founded, entry->target);
        Guilds::GuildMeeting const& meeting = entry->meeting;
        if (GuildRules::IsStanding(meeting.time, Now()))
            text +=
                Acore::StringFormat(", event {} in {} (map {}, {:.0f} {:.0f} {:.0f}) from {} to {}",
                                    GuildRules::MeetingKindWord(meeting.kind),
                                    PlayerbotAI::GetLocalizedAreaName(sAreaTableStore.LookupEntry(meeting.area)),
                                    meeting.map, meeting.x, meeting.y, meeting.z, meeting.time.start, meeting.time.end);
        else
            text += ", event none";
        if (subject.guild)
            text += Acore::StringFormat(", motd {} \"{}\"", ShowsNotice(*subject.guild, meeting) ? "yes" : "none",
                                        subject.guild->GetMOTD());
    }
    else
        text += _persons.Contains(subject.id) ? ", entry none, a person's guild" : ", entry none";

    if (subject.bot)
    {
        GuildRules::FounderFacts const facts = FactsOf(subject.bot);
        auto const charter = _charters.find(subject.bot);
        text +=
            Acore::StringFormat(", open {}, wish {:.2f}, friends {}, charter {}, free places {}", YesNo(facts.open),
                                facts.wish, facts.openGuildlessFriends,
                                charter == _charters.end()
                                    ? std::string("none")
                                    : Acore::StringFormat("{} {}", GuildRules::CharterStageWord(charter->second.stage),
                                                          charter->second.name),
                                FreePlaces(sCharacterCache->GetCharacterTeamByGuid(PlayerGuid(subject.bot))));
        text += Acore::StringFormat(", rank {}", RankIn(subject.guild, subject.bot));
        if (subject.entry)
            if (auto const member = subject.entry->members.find(subject.bot); member != subject.entry->members.end())
                text += Acore::StringFormat(", in it for {} h, away for {} h",
                                            Since(member->second.joined, Now()) / GuildRules::HOUR,
                                            member->second.absent.seconds / GuildRules::HOUR);
    }
    return text;
}

bool GuildBook::HandleListCommand(ChatHandler* handler, char const* /*args*/)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::HandleListCommand");
    GuildBook& book = Instance();
    handler->PSendSysMessage("GUILDS: {} entries, {} in the view, {} rows written and {} deleted; enabled {}",
                             book._entries.size(), Guilds::View()->size(), book._rowsWritten, book._rowsDeleted,
                             GuildsConfigStorage().Enable ? 1 : 0);
    handler->PSendSysMessage("GUILDS: {} charters; free places: alliance {} of {} bots, horde {} of {} bots",
                             book._charters.size(), book.FreePlaces(TEAM_ALLIANCE), book._teamBots[TEAM_ALLIANCE],
                             book.FreePlaces(TEAM_HORDE), book._teamBots[TEAM_HORDE]);
    handler->PSendSysMessage("GUILDS: {} guilds of persons with a random bot in them", book._persons.Size());
    size_t lines = 0;
    for (auto const& [id, entry] : book._entries)
    {
        if (++lines > LIST_LIMIT)
        {
            handler->PSendSysMessage("GUILDS: {} more", book._entries.size() - LIST_LIMIT);
            break;
        }
        handler->PSendSysMessage("GUILDS {}", book.Describe({id, sGuildMgr->GetGuildById(id), &entry}));
    }

    lines = 0;
    for (auto const& [owner, charter] : book._charters)
    {
        if (++lines > LIST_LIMIT)
        {
            handler->PSendSysMessage("GUILDS: {} more charters", book._charters.size() - LIST_LIMIT);
            break;
        }
        handler->PSendSysMessage("GUILDS charter of {}: {} for {} s, {}", NameOf(owner),
                                 GuildRules::CharterStageWord(charter.stage), Since(charter.since, Now()),
                                 charter.name);
    }

    return true;
}

bool GuildBook::HandleShowCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::HandleShowCommand");
    std::vector<std::string_view> const words = Words(args);
    if (words.empty())
    {
        handler->SendErrorMessage(SHOW_USAGE);
        return false;
    }

    std::string_view const name = Span(words.front(), words.back());
    GuildBook& book = Instance();
    handler->PSendSysMessage("GUILDS show {}: {}", name, book.Describe(book.Find(name)));
    return true;
}

bool GuildBook::HandleCheckCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::HandleCheckCommand");
    std::vector<std::string_view> const words = Words(args);
    // A guild's name can have blanks but no '=': the wants are the last words
    size_t names = 0;
    while (names < words.size() && words[names].find('=') == std::string_view::npos)
        ++names;

    CheckWants wants;
    bool valid = names && names < words.size();
    for (size_t i = names; valid && i < words.size(); ++i)
        valid = words[i].find('=') != std::string_view::npos && ParseWant(words[i], wants);
    if (!valid)
    {
        handler->SendErrorMessage(CHECK_USAGE);
        return false;
    }

    std::string_view const name = Span(words.front(), words[names - 1]);
    GuildBook& book = Instance();
    Subject const subject = book.Find(name);
    Entry const* entry = subject.entry;
    std::string gaps;
    Gap(gaps, "entry", wants.entry, entry ? "yes" : "none");
    Gap(gaps, "aim", wants.aim, entry ? std::string(GuildRules::AimWord(entry->aim)) : "none");
    Gap(gaps, "founder", wants.founder, entry ? NameOf(entry->founder) : "none");
    Gap(gaps, "target", wants.target, entry ? std::to_string(entry->target) : "none");
    Gap(gaps, "members", wants.members, std::to_string(subject.guild ? subject.guild->GetMemberCount() : 0));
    Gap(gaps, "event", wants.event, entry && GuildRules::IsStanding(entry->meeting.time, Now()) ? "yes" : "none");
    if (wants.motd == MOTD_UNSET)
        Gap(gaps, "motd", wants.motd,
            subject.guild && subject.guild->GetMOTD() == MOTD_OF_NEW_GUILD ? wants.motd : "written");
    else
        Gap(gaps, "motd", wants.motd,
            entry && subject.guild && ShowsNotice(*subject.guild, entry->meeting) ? "yes" : "none");
    if (wants.OfBot() && !subject.bot)
        Gap(gaps, "bot", "yes", "no");
    else if (wants.OfBot())
    {
        GuildRules::FounderFacts const founder = book.FactsOf(subject.bot);
        auto const charter = book._charters.find(subject.bot);
        uint32 const team = sCharacterCache->GetCharacterTeamByGuid(PlayerGuid(subject.bot));
        Gap(gaps, "open", wants.open, YesNo(founder.open));
        Gap(gaps, "wish", wants.wish, YesNo(GuildRules::MayFound(founder, GuildsConfigStorage().CharterSeconds)));
        Gap(gaps, "charter", wants.charter,
            charter == book._charters.end() ? "none"
                                            : std::string(GuildRules::CharterStageWord(charter->second.stage)));
        Gap(gaps, "free", wants.free, YesNo(book.FreePlaces(team) != 0));
        Gap(gaps, "rank", wants.rank, RankIn(subject.guild, subject.bot));
    }

    std::string const facts = book.Describe(subject);
    std::string const reply = gaps.empty() ? Acore::StringFormat("FIXTURE check {}: ok, {}", name, facts)
                                           : Acore::StringFormat("FIXTURE check {}: gap, {}; {}", name, gaps, facts);
    LOG_INFO("playerbots", "{}", reply);
    handler->SendSysMessage(reply);
    return true;
}

bool GuildBook::HandleFoundCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::HandleFoundCommand");
    std::vector<std::string_view> const words = Words(args);
    if (words.size() < 2)
    {
        handler->SendErrorMessage(FOUND_USAGE);
        return false;
    }

    Player* bot = OnlineBot(handler, "found", words[0]);
    if (!bot)
        return false;

    std::string const name(Span(words[1], words.back()));
    char const* refusal = nullptr;
    if (!GuildsConfigStorage().Enable)
        refusal = "Playerbots.Guilds.Enable is 0";
    else if (bot->GetGuildId())
        refusal = "it has a guild";
    else if (!BotTraitMgr::instance().Find(bot->GetGUID().GetCounter()))
        refusal = "it has no traits";
    else if (!ObjectMgr::IsValidCharterName(name))
        refusal = "not a valid guild name";
    else if (sGuildMgr->GetGuildByName(name))
        refusal = "the name is taken";
    if (refusal)
    {
        handler->SendErrorMessage("GUILDS found {}: refused, {}", bot->GetName(), refusal);
        return false;
    }

    Guild* guild = new Guild();
    if (!guild->Create(bot, name))
    {
        delete guild;
        handler->SendErrorMessage("GUILDS found {}: refused, the core did not create it", bot->GetName());
        return false;
    }
    sGuildMgr->AddGuild(guild);

    GuildBook& book = Instance();
    book.AddEntry(bot, *guild);
    book.Flush();
    Emit(bot, "found", guild->GetId(), guild->GetMemberCount());
    handler->PSendSysMessage("GUILDS found {}: ok, {}", bot->GetName(), book.Describe(book.Find(name)));
    return true;
}

bool GuildBook::HandleJoinCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::HandleJoinCommand");
    std::vector<std::string_view> const words = Words(args);
    if (words.size() != 2)
    {
        handler->SendErrorMessage(JOIN_USAGE);
        return false;
    }

    Player* bot = OnlineBot(handler, "join", words[0]);
    if (!bot)
        return false;

    GuildBook& book = Instance();
    Subject const subject = book.Find(words[1]);
    char const* refusal = nullptr;
    if (bot->GetGuildId())
        refusal = "it has a guild";
    else if (!subject.guild)
        refusal = "the other has no guild";
    else if (!subject.entry)
        refusal = "not a bot guild";
    else if (sCharacterCache->GetCharacterTeamByGuid(subject.guild->GetLeaderGUID()) != bot->GetTeamId())
        refusal = "the guild is of the other faction";
    else if (!subject.guild->AddMember(bot->GetGUID()))
        refusal = "the core did not add it";
    if (refusal)
    {
        handler->SendErrorMessage("GUILDS join {}: refused, {}", bot->GetName(), refusal);
        return false;
    }

    book.Judge(subject.id);
    book.Flush();
    Emit(bot, "join", subject.id, subject.guild->GetMemberCount());
    bool const reserved = !book.IsOpen(bot->GetGUID().GetCounter());
    handler->PSendSysMessage("GUILDS join {}: ok{}, {}", bot->GetName(), reserved ? " (a reserved bot)" : "",
                             book.Describe(book.Find(bot->GetName())));
    return true;
}

bool GuildBook::HandleLeaveCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::HandleLeaveCommand");
    std::vector<std::string_view> const words = Words(args);
    if (words.size() != 1)
    {
        handler->SendErrorMessage(LEAVE_USAGE);
        return false;
    }

    Player* bot = OnlineBot(handler, "leave", words[0]);
    if (!bot)
        return false;

    uint32 const id = bot->GetGuildId();
    if (!id || !sGuildMgr->GetGuildById(id))
    {
        handler->SendErrorMessage("GUILDS leave {}: refused, it has no guild", bot->GetName());
        return false;
    }

    GuildBook& book = Instance();
    book.Remove(bot->GetGUID().GetCounter(), id);
    book.Flush();
    Guild* guild = sGuildMgr->GetGuildById(id);
    auto const entry = book._entries.find(id);
    handler->PSendSysMessage("GUILDS leave {}: ok, {}", bot->GetName(),
                             book.Describe({id, guild, entry == book._entries.end() ? nullptr : &entry->second}));
    return true;
}

bool GuildBook::HandleAimCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::HandleAimCommand");
    std::vector<std::string_view> const words = Words(args);
    GuildRules::Aim aim = GuildRules::Aim::Questing;
    if (words.size() < 2 || !GuildRules::ParseAim(words.back(), aim))
    {
        handler->SendErrorMessage(AIM_USAGE);
        return false;
    }

    std::string_view const name = Span(words.front(), words[words.size() - 2]);
    GuildBook& book = Instance();
    Subject const subject = book.Find(name);
    if (!subject.entry)
    {
        handler->SendErrorMessage("GUILDS aim {}: refused, no bot guild", name);
        return false;
    }

    book._entries.at(subject.id).aim = aim;
    book._dirty.insert(subject.id);
    book.Judge(subject.id);
    book.Flush();
    handler->PSendSysMessage("GUILDS aim {}: ok, {}", name, book.Describe(book.Find(name)));
    return true;
}

bool GuildBook::HandleReserveCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::HandleReserveCommand");
    std::vector<std::string_view> const words = Words(args);
    if (words.size() != 1)
    {
        handler->SendErrorMessage(RESERVE_USAGE);
        return false;
    }

    Player* bot = OnlineBot(handler, "reserve", words[0]);
    if (!bot)
        return false;

    Instance()._reserved.insert(bot->GetGUID().GetCounter());
    handler->PSendSysMessage("GUILDS reserve {}: ok", bot->GetName());
    return true;
}

bool GuildBook::HandleRecruitCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::HandleRecruitCommand");
    constexpr std::string_view EXPECT = "expect=";
    std::vector<std::string_view> words = Words(args);
    std::string expect;
    if (!words.empty() && words.back().starts_with(EXPECT))
    {
        expect = words.back().substr(EXPECT.size());
        words.pop_back();
        if (expect.empty())
            words.clear();
    }
    if (words.empty())
    {
        handler->SendErrorMessage(RECRUIT_USAGE);
        return false;
    }

    std::string_view const name = Span(words.front(), words.back());
    GuildBook& book = Instance();
    Subject const subject = book.Find(name);
    bool const enabled = GuildsConfigStorage().Enable;
    if (!enabled || !book.RecruitingOf(subject.id))
    {
        handler->SendErrorMessage("GUILDS recruit {}: refused, {}", name,
                                  enabled ? "no guild with a random bot" : "Playerbots.Guilds.Enable is 0");
        return false;
    }

    Search const search = book.Invite(subject.id, Now());
    std::string const picked = NameOf(search.bot);
    if (expect != "none")
        normalizePlayerName(expect);
    bool const ok = expect.empty() ? search.bot != 0 : expect == picked;
    std::string const how = search.bot ? Acore::StringFormat("by {}, worth {:.2f}",
                                                             GuildRules::InviteSourceWord(search.source), search.worth)
                                       : std::string(search.why);
    std::string const reply =
        Acore::StringFormat("FIXTURE recruit {}: {}, picked {} {}, {} candidates; {}", name, ok ? "ok" : "gap", picked,
                            how, search.candidates, book.Describe(book.Find(name)));
    LOG_INFO("playerbots", "{}", reply);
    handler->SendSysMessage(reply);
    return true;
}

bool GuildBook::HandleTargetCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::HandleTargetCommand");
    std::vector<std::string_view> const words = Words(args);
    uint32 target = 0;
    if (words.size() < 2 || !GroupPurposeRules::ParseUint(words.back(), target))
    {
        handler->SendErrorMessage(TARGET_USAGE);
        return false;
    }

    std::string_view const name = Span(words.front(), words[words.size() - 2]);
    GuildBook& book = Instance();
    Subject const subject = book.Find(name);
    if (subject.entry)
    {
        book._entries.at(subject.id).fixedTarget = target;
        book.Judge(subject.id);
        book.Flush();
    }
    else if (GuildPersons::Entry* persons = book._persons.Find(subject.id))
        persons->limit = target ? target : GuildRules::PERSON_GUILD_MEMBERS;
    else
    {
        handler->SendErrorMessage("GUILDS target {}: refused, no guild with a random bot", name);
        return false;
    }

    handler->PSendSysMessage("GUILDS target {}: ok, {}", name, book.Describe(book.Find(name)));
    return true;
}

bool GuildBook::HandleAgeCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::HandleAgeCommand");
    std::vector<std::string_view> const words = Words(args);
    uint32 days = 0;
    uint32 hours = 0;
    if (words.size() < 2 || words.size() > 3 || !GroupPurposeRules::ParseUint(words[1], days) ||
        (words.size() == 3 && !GroupPurposeRules::ParseUint(words[2], hours)) || days > MAX_FIXTURE_DAYS ||
        hours > MAX_FIXTURE_DAYS * 24)
    {
        handler->SendErrorMessage(AGE_USAGE);
        return false;
    }

    GuildBook& book = Instance();
    Subject const subject = book.Find(words[0]);
    if (subject.entry)
        book.Judge(subject.id);
    auto const found = book._entries.find(subject.id);
    if (found == book._entries.end() || !found->second.members.contains(subject.bot))
    {
        handler->SendErrorMessage("GUILDS age {}: refused, not a bot the book knows in a bot guild", words[0]);
        return false;
    }

    Entry& entry = found->second;
    Member& member = entry.members.at(subject.bot);
    uint32 const back = days * GuildRules::DAY;
    int32 const played = static_cast<int32>(hours * GuildRules::HOUR);
    member.joined -= std::min(member.joined, back);
    member.joinedPlayed -= played;
    member.judgedPlayed -= played;
    book._dirtyMembers.insert({subject.id, subject.bot});
    if (subject.guild && subject.guild->GetMemberCount() == 1)
    {
        entry.alone = GuildRules::CountSpan(entry.alone, back, true);
        book._dirty.insert(subject.id);
    }
    book.Flush();
    handler->PSendSysMessage("GUILDS age {}: ok, {}", words[0], book.Describe(book.Find(words[0])));
    return true;
}

bool GuildBook::HandleAwayCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::HandleAwayCommand");
    std::vector<std::string_view> const words = Words(args);
    uint32 days = 0;
    if (words.size() != 2 || !GroupPurposeRules::ParseUint(words[1], days) || days > MAX_FIXTURE_DAYS)
    {
        handler->SendErrorMessage(AWAY_USAGE);
        return false;
    }

    GuildBook& book = Instance();
    Subject const subject = book.Find(words[0]);
    if (!subject.entry || !subject.bot)
    {
        handler->SendErrorMessage("GUILDS away {}: refused, not a bot in a bot guild", words[0]);
        return false;
    }

    if (days)
        book._away[subject.bot] = days * GuildRules::DAY;
    else
        book._away.erase(subject.bot);
    handler->PSendSysMessage("GUILDS away {}: ok, {} days", words[0], days);
    return true;
}

bool GuildBook::HandleReviewCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::HandleReviewCommand");
    std::vector<std::string_view> const words = Words(args);
    if (words.size() != 1)
    {
        handler->SendErrorMessage(REVIEW_USAGE);
        return false;
    }

    Player* bot = OnlineBot(handler, "review", words[0]);
    if (!bot)
        return false;

    GuildBook& book = Instance();
    uint32 const id = bot->GetGuildId();
    if (!book._entries.contains(id) || !GuildsConfigStorage().Enable)
    {
        handler->SendErrorMessage("GUILDS review {}: refused, {}", bot->GetName(),
                                  book._entries.contains(id) ? "Playerbots.Guilds.Enable is 0" : "no bot guild");
        return false;
    }

    uint32 const now = Now();
    book.Judge(id);
    book.Govern(id, now);
    Review review;
    if (bot->GetGuildId())
        review = book.ReviewChange(bot, now);
    else
        review.why = "its guild ended";
    book.Flush();

    std::string const reply = Acore::StringFormat("FIXTURE review {}: change {}{}{}; {}", bot->GetName(),
                                                  GuildRules::ChangeWord(review.change), review.why.empty() ? "" : ", ",
                                                  review.why, book.Describe(book.Find(bot->GetName())));
    LOG_INFO("playerbots", "{}", reply);
    handler->SendSysMessage(reply);
    return true;
}

bool GuildBook::HandleEventCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::HandleEventCommand");
    std::vector<std::string_view> words = Words(args);
    std::string_view const last = words.size() > 1 ? words.back() : std::string_view();
    bool const ends = last == EVENT_END;
    bool const moves = last.starts_with(EVENT_AT);
    std::optional<int32> const shift = moves ? Acore::StringTo<int32>(last.substr(EVENT_AT.size())) : 0;
    if (ends || moves)
        words.pop_back();
    if (words.empty() || !shift || std::abs(int64(*shift)) > GuildRules::DAY)
    {
        handler->SendErrorMessage(EVENT_USAGE);
        return false;
    }

    std::string_view const name = Span(words.front(), words.back());
    GuildBook& book = Instance();
    Subject const subject = book.Find(name);
    if (!subject.entry || !subject.guild || !GuildsConfigStorage().Enable)
    {
        handler->SendErrorMessage("GUILDS event {}: refused, {}", name,
                                  subject.entry && subject.guild ? "Playerbots.Guilds.Enable is 0" : "no bot guild");
        return false;
    }

    uint32 const now = Now();
    Guilds::GuildMeeting& meeting = book._entries.at(subject.id).meeting;
    bool const standing = GuildRules::IsStanding(meeting.time, now);
    std::string_view why;
    if (ends)
        why = standing ? "" : "none stands";
    else if (!moves || !standing)
        why = book.PlanNext(subject.id, {}, now);
    if (why.empty() && ends)
        meeting.time.end = now;  // the book's pass clears the message, as at any end
    if (why.empty() && moves)
        meeting.time = GuildRules::MeetingFrom(static_cast<uint32>(int64(now) + *shift), meeting.kind);
    if (why.empty() && !ends)
        KeepNotice(*subject.guild, meeting, now);
    book._dirty.insert(subject.id);
    book.Flush();
    std::string const reply = Acore::StringFormat("FIXTURE event {}: {}{}; {}", name, why.empty() ? "ok" : "gap, ", why,
                                                  book.Describe(book.Find(name)));
    LOG_INFO("playerbots", "{}", reply);
    handler->SendSysMessage(reply);
    return true;
}

bool GuildBook::HandleCharterCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::HandleCharterCommand");
    std::vector<std::string_view> const words = Words(args);
    if (words.size() < 2)
    {
        handler->SendErrorMessage(CHARTER_USAGE);
        return false;
    }

    Player* bot = OnlineBot(handler, "charter", words[0]);
    if (!bot)
        return false;

    GuildBook& book = Instance();
    uint32 const guid = bot->GetGUID().GetCounter();
    std::string const name(Span(words[1], words.back()));
    char const* refusal = nullptr;
    if (!GuildsConfigStorage().Enable)
        refusal = "Playerbots.Guilds.Enable is 0";
    else if (bot->GetGuildId())
        refusal = "it has a guild";
    else if (book.IsPromised(guid))
        refusal = "it holds or signed a charter";
    else if (!book.IsFreeName(name))
        refusal = "not a valid guild name, or taken";
    if (refusal)
    {
        handler->SendErrorMessage("GUILDS charter {}: refused, {}", bot->GetName(), refusal);
        return false;
    }

    book.Promise(guid, name, Now());
    book.Flush();
    handler->PSendSysMessage("GUILDS charter {}: ok, {}", bot->GetName(), book.Describe(book.Find(bot->GetName())));
    return true;
}
