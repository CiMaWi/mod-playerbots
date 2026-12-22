/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildBook.h"

#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

#include "BotTraitMgr.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "EventLog.h"
#include "GroupPurposeRules.h"
#include "Guild.h"
#include "GuildMgr.h"
#include "GuildsConfig.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PlannerIndexes.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotsDatabase.h"
#include "RandomPlayerbotMgr.h"
#include "StringFormat.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "World.h"

namespace
{
constexpr uint32 LARGEST_RAID = 40;
constexpr size_t LIST_LIMIT = 100;
constexpr char const* SHOW_USAGE = "GUILDS show: wants <member or guild name>";
constexpr char const* CHECK_USAGE =
    "GUILDS check: wants <member or guild name>, then any of entry=yes, entry=none, aim=, members=, target=, founder=";
constexpr char const* FOUND_USAGE = "GUILDS found: wants <bot> <guild name>";
constexpr char const* JOIN_USAGE = "GUILDS join: wants <bot> <member>";
constexpr char const* LEAVE_USAGE = "GUILDS leave: wants <bot>";
constexpr char const* AIM_USAGE = "GUILDS aim: wants <member or guild name> <questing, raiding, professions or social>";

Planner::SharedSlot<Guilds::GuildView> guildViewSlot;

std::string NameOf(uint32 guid)
{
    std::string name;
    if (!guid)
        name = "none";
    else if (!sCharacterCache->GetCharacterNameByGuid(ObjectGuid::Create<HighGuid::Player>(guid), name))
        name = "#" + std::to_string(guid);
    return name;
}

// By the leader's account: IsRandomBot is false for a bot that is not streamed now. Without any bot account (the
// module is off or has none yet) nobody can be judged a person
bool LedByPerson(Guild const& guild)
{
    if (sPlayerbotAIConfig.RandomBotAccounts.empty())
        return false;

    uint32 const account = sCharacterCache->GetCharacterAccountIdByGuid(guild.GetLeaderGUID());
    return !sPlayerbotAIConfig.IsInRandomAccountList(account);
}

uint32 TargetOf(Guild const& guild, GuildRules::Aim aim)
{
    uint32 const cap = sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
    uint32 nearCap = 0;
    for (auto const& [guid, member] : guild.GetUnorderedMembers())
        if (GuildRules::NearCap(member.GetLevel(), cap))
            ++nearCap;
    return GuildRules::Target(aim, guild.GetId(), guild.GetMemberCount(), nearCap, LARGEST_RAID);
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

struct CheckWants
{
    std::string entry;
    std::string aim;
    std::string founder;
    std::string members;
    std::string target;
};

bool ParseWant(std::string_view word, CheckWants& wants)
{
    size_t const split = word.find('=');
    std::string_view const key = word.substr(0, split);
    std::string const value(word.substr(split + 1));
    uint32 number = 0;
    GuildRules::Aim aim = GuildRules::Aim::Questing;
    if (key == "entry" && (value == "yes" || value == "none"))
        wants.entry = value;
    else if (key == "aim" && GuildRules::ParseAim(value, aim))
        wants.aim = value;
    else if (key == "founder" && !value.empty())
        wants.founder = value;
    else if (key == "members" && GroupPurposeRules::ParseUint(value, number))
        wants.members = value;
    else if (key == "target" && GroupPurposeRules::ParseUint(value, number))
        wants.target = value;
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
            entry.nextEvent = fields[5].Get<uint32>();
            Judge(id);
        } while (result->NextRow());
    }

    PublishView();
    LOG_INFO("server.loading", ">> Loaded {} bot guilds ({} entries dropped) in {} ms", _entries.size(),
             _deletes.size(), GetMSTimeDiffToNow(start));
}

void GuildBook::Update()
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::Update");
    bool const enabled = GuildsConfigStorage().Enable;
    if (enabled != _viewEnabled)
        PublishView();
    if (!enabled)
        return;

    if (!_entries.empty())
    {
        auto next = _entries.upper_bound(_cursor);
        if (next == _entries.end())
            next = _entries.begin();
        _cursor = next->first;
        Judge(_cursor);
    }

    Flush();
}

void GuildBook::Shutdown()
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::Shutdown");
    Flush();
    LOG_INFO("playerbots", "Guilds: {} entries, {} rows written and {} deleted since startup", _entries.size(),
             _rowsWritten, _rowsDeleted);
}

void GuildBook::ForgetBot(uint32 bot)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::ForgetBot");
    for (auto& [id, entry] : _entries)
        if (entry.founder == bot)
        {
            entry.founder = 0;
            _dirty.insert(id);
        }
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
        Drop(id, "a person leads it");
        return;
    }

    if (entry.name != guild->GetName())
        entry.name = guild->GetName();

    uint32 const target = TargetOf(*guild, entry.aim);
    if (target != entry.target)
    {
        entry.target = target;
        _dirty.insert(id);
    }
}

void GuildBook::Drop(uint32 id, char const* why)
{
    auto const found = _entries.find(id);
    LOG_INFO("playerbots", "Guilds: the entry of guild {} ({}) is dropped, {}", id,
             found == _entries.end() ? std::string() : found->second.name, why);
    if (found != _entries.end())
        _entries.erase(found);
    _dirty.erase(id);
    _deletes.insert(id);
}

void GuildBook::Flush()
{
    if (_dirty.empty() && _deletes.empty())
        return;

    PlayerbotsDatabaseTransaction transaction = PlayerbotsDatabase.BeginTransaction();
    for (uint32 const id : _deletes)
    {
        PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_GUILD_BOOK);
        stmt->SetData(0, id);
        transaction->Append(stmt);
    }

    for (uint32 const id : _dirty)
    {
        Entry const& entry = _entries.at(id);
        PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_REP_GUILD_BOOK);
        stmt->SetData(0, id);
        stmt->SetData(1, static_cast<uint8>(entry.aim));
        stmt->SetData(2, entry.founder);
        stmt->SetData(3, entry.founded);
        stmt->SetData(4, entry.target);
        stmt->SetData(5, entry.nextEvent);
        transaction->Append(stmt);
    }

    _rowsDeleted += _deletes.size();
    _rowsWritten += _dirty.size();
    _deletes.clear();
    _dirty.clear();
    PlayerbotsDatabase.CommitTransaction(transaction);
    PublishView();
}

void GuildBook::PublishView()
{
    _viewEnabled = GuildsConfigStorage().Enable;
    auto view = std::make_shared<Guilds::GuildView>();
    if (_viewEnabled)
        for (auto const& [id, entry] : _entries)
            view->emplace(id, Guilds::ViewRow{entry.aim, entry.target, entry.nextEvent});
    guildViewSlot.Publish(std::move(view));
}

GuildBook::Subject GuildBook::Find(std::string_view text) const
{
    Subject subject;
    std::string const name(text);
    subject.guild = sGuildMgr->GetGuildByName(name);
    if (!subject.guild)
    {
        if (Player* online = ObjectAccessor::FindPlayerByName(name))
            subject.guild = sGuildMgr->GetGuildById(online->GetGuildId());
        else if (ObjectGuid const guid = sCharacterCache->GetCharacterGuidByName(name))
            subject.guild = sGuildMgr->GetGuildById(sCharacterCache->GetCharacterGuildIdByGuid(guid));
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
        text += Acore::StringFormat(", entry yes, aim {}, founder {}, founded {}, target {}, next event {}",
                                    GuildRules::AimWord(entry->aim), NameOf(entry->founder), entry->founded,
                                    entry->target, entry->nextEvent);
    else
        text += ", entry none";
    return text;
}

bool GuildBook::HandleListCommand(ChatHandler* handler, char const* /*args*/)
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBook::HandleListCommand");
    GuildBook& book = Instance();
    handler->PSendSysMessage("GUILDS: {} entries, {} in the view, {} rows written and {} deleted; enabled {}",
                             book._entries.size(), Guilds::View()->size(), book._rowsWritten, book._rowsDeleted,
                             GuildsConfigStorage().Enable ? 1 : 0);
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
    std::optional<TraitRules::BotTraits> const traits = BotTraitMgr::instance().Find(bot->GetGUID().GetCounter());
    if (!GuildsConfigStorage().Enable)
        refusal = "Playerbots.Guilds.Enable is 0";
    else if (bot->GetGuildId())
        refusal = "it has a guild";
    else if (!traits)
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
    uint32 const id = guild->GetId();
    Entry& entry = book._entries[id];
    entry.aim = GuildRules::AimOf(*traits);
    entry.founder = bot->GetGUID().GetCounter();
    entry.founded = static_cast<uint32>(guild->GetCreatedDate());
    book._dirty.insert(id);
    book.Judge(id);
    book.Flush();
    Emit(bot, "found", id, guild->GetMemberCount());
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
    bool const reserved = GuildRules::IsReserved(bot->GetGUID().GetCounter(), GuildsConfigStorage().ReservedPercent);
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
    Guild* guild = id ? sGuildMgr->GetGuildById(id) : nullptr;
    if (!guild)
    {
        handler->SendErrorMessage("GUILDS leave {}: refused, it has no guild", bot->GetName());
        return false;
    }

    // The core disbands and frees the guild with its last member: resolved anew
    guild->DeleteMember(bot->GetGUID(), false, false, true);
    guild = sGuildMgr->GetGuildById(id);

    GuildBook& book = Instance();
    book.Judge(id);
    book.Flush();
    Emit(bot, "leave", id, guild ? guild->GetMemberCount() : 0);
    if (!guild)
        Emit(bot, "dissolve", id, 0);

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
