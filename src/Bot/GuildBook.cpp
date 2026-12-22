/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildBook.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

#include "BotTraitMgr.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "EventLog.h"
#include "FriendMgr.h"
#include "FriendsConfig.h"
#include "GameTime.h"
#include "GroupPurposeRules.h"
#include "Guild.h"
#include "GuildMgr.h"
#include "GuildsConfig.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PetitionMgr.h"
#include "PlannerIndexes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotGuildMgr.h"
#include "PlayerbotsDatabase.h"
#include "RandomPlayerbotMgr.h"
#include "StringFormat.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "World.h"
#include "WorldLog.h"

namespace
{
constexpr uint32 LARGEST_RAID = 40;
constexpr size_t LIST_LIMIT = 100;
constexpr size_t SWEEP_BOTS = 50;          // per world tick
constexpr uint32 SWEEP_EVERY_SECONDS = 5;  // between two sweeps: one place per faction each
constexpr char const* SHOW_USAGE = "GUILDS show: wants <member or guild name>";
constexpr char const* CHECK_USAGE =
    "GUILDS check: wants <member, bot or guild name>, then any of entry=yes, entry=none, aim=, members=, target=, "
    "founder=, open=yes, open=no, wish=yes, wish=no, charter=none, charter=<stage>, free=yes, free=no";
constexpr char const* FOUND_USAGE = "GUILDS found: wants <bot> <guild name>";
constexpr char const* JOIN_USAGE = "GUILDS join: wants <bot> <member>";
constexpr char const* LEAVE_USAGE = "GUILDS leave: wants <bot>";
constexpr char const* AIM_USAGE = "GUILDS aim: wants <member or guild name> <questing, raiding, professions or social>";
constexpr char const* RESERVE_USAGE = "GUILDS reserve: wants <bot>";

Planner::SharedSlot<Guilds::GuildView> guildViewSlot;
Planner::SharedSlot<Guilds::CharterView> charterViewSlot;

uint32 Now() { return static_cast<uint32>(GameTime::GetGameTime().count()); }

uint32 Since(uint32 then, uint32 now) { return now > then ? now - then : 0; }

ObjectGuid PlayerGuid(uint32 guid) { return ObjectGuid::Create<HighGuid::Player>(guid); }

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
    std::string open;
    std::string wish;
    std::string charter;
    std::string free;

    bool OfBot() const { return !open.empty() || !wish.empty() || !charter.empty() || !free.empty(); }
};

bool IsYesNo(std::string_view value) { return value == "yes" || value == "no"; }

bool IsStageOrNone(std::string_view value)
{
    return value == "none" || std::find(GuildRules::CHARTER_STAGE_WORDS.begin(), GuildRules::CHARTER_STAGE_WORDS.end(),
                                        value) != GuildRules::CHARTER_STAGE_WORDS.end();
}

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
    else if (key == "open" && IsYesNo(value))
        wants.open = value;
    else if (key == "wish" && IsYesNo(value))
        wants.wish = value;
    else if (key == "charter" && IsStageOrNone(value))
        wants.charter = value;
    else if (key == "free" && IsYesNo(value))
        wants.free = value;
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

std::shared_ptr<Guilds::CharterView const> Guilds::Charters()
{
    static std::shared_ptr<CharterView const> const empty = std::make_shared<CharterView const>();
    std::shared_ptr<CharterView const> view = charterViewSlot.Current();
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

    PublishView();
    LOG_INFO("server.loading", ">> Loaded {} bot guilds ({} entries dropped) and {} guild charters in {} ms",
             _entries.size(), _deletes.size(), _charters.size(), GetMSTimeDiffToNow(start));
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

    uint32 const now = Now();
    if (!_charters.empty())
    {
        auto next = _charters.upper_bound(_charterCursor);
        if (next == _charters.end())
            next = _charters.begin();
        _charterCursor = next->first;
        JudgeCharter(_charterCursor, now);
    }

    Sweep(now);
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

    // The delete clears the row itself (BotRows)
    _charters.erase(bot);
    _dirtyCharters.erase(bot);
    _reserved.erase(bot);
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

        Signatures const* signatures = sPetitionMgr->GetSignature(ObjectGuid::Create<HighGuid::Item>(charter.petition));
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
    }

    uint32 const life = GuildsConfigStorage().CharterSeconds;
    std::vector<Planner::WhoEntry> const& bots = _sweep->entries;
    for (size_t const end = std::min(_sweepNext + SWEEP_BOTS, bots.size()); _sweepNext < end; ++_sweepNext)
    {
        Planner::WhoEntry const& bot = bots[_sweepNext];
        if (bot.team >= _strongest.size())
            continue;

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

void GuildBook::Grant(GuildRules::FounderFacts const& founder, uint32 free, uint32 now)
{
    std::string const name = PickName();
    if (name.empty())
    {
        LOG_ERROR("playerbots", "Guilds: no name left for {}'s guild (playerbots_guild_names)", NameOf(founder.guid));
        return;
    }

    _charters[founder.guid] = {GuildRules::CharterStage::Granted, 0, now, name};
    _deletedCharters.erase(founder.guid);
    _dirtyCharters.insert(founder.guid);
    WorldLog::Decision(
        founder.guid, WorldLogFormat::DecisionKind::Guild, "found", "granted", founder.wish,
        {{"free", static_cast<float>(free)}, {"friends", static_cast<float>(founder.openGuildlessFriends)}});
}

std::string GuildBook::PickName() const
{
    std::vector<std::string> const& names = PlayerbotGuildMgr::instance().Names();
    size_t const first = names.empty() ? 0 : urand(0, static_cast<uint32>(names.size() - 1));
    for (size_t i = 0; i < names.size(); ++i)
    {
        std::string const& name = names[(first + i) % names.size()];
        // The core keeps a petition's name as escaped for its query: a quote would be read back with a backslash
        if (name.find_first_of("'\"\\") != std::string::npos || !ObjectMgr::IsValidCharterName(name) ||
            sGuildMgr->GetGuildByName(name))
            continue;

        if (std::none_of(_charters.begin(), _charters.end(), [&name](auto const& charter)
                         { return GuildRules::TakesPlace(charter.second.stage) && charter.second.name == name; }))
            return name;
    }

    return {};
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
            ObjectGuid const item = ObjectGuid::Create<HighGuid::Item>(charter.petition);
            if (!sPetitionMgr->GetPetition(item))
            {
                Lapse(owner, "lost", 0, now);
                break;
            }

            Signatures const* signers = sPetitionMgr->GetSignature(item);
            uint32 const signatures = signers ? static_cast<uint32>(signers->signatureMap.size()) : 0;
            uint32 const needed = sWorld->getIntConfig(CONFIG_MIN_PETITION_SIGNS);
            if (GuildRules::JudgeCharter(signatures, needed, age, life) == GuildRules::CharterState::Lapsed)
                Lapse(owner, signatures >= needed ? "unclaimed" : "short", signatures, now);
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
    charter.stage = GuildRules::CharterStage::Lapsed;
    charter.petition = 0;
    charter.since = now;
    _dirtyCharters.insert(owner);
    WorldLog::Decision(owner, WorldLogFormat::DecisionKind::Guild, "lapse", why, static_cast<float>(signatures));
}

void GuildBook::RemoveCharter(uint32 owner)
{
    _charters.erase(owner);
    _dirtyCharters.erase(owner);
    _deletedCharters.insert(owner);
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
    if (_dirty.empty() && _deletes.empty() && _dirtyCharters.empty() && _deletedCharters.empty())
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

    _rowsDeleted += _deletes.size() + _deletedCharters.size();
    _rowsWritten += _dirty.size() + _dirtyCharters.size();
    _deletes.clear();
    _dirty.clear();
    _deletedCharters.clear();
    _dirtyCharters.clear();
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

    auto charters = std::make_shared<Guilds::CharterView>();
    if (_viewEnabled)
        for (auto const& [owner, charter] : _charters)
            charters->emplace(owner, Guilds::CharterRow{charter.stage, charter.name});
    charterViewSlot.Publish(std::move(charters));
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
        text += Acore::StringFormat(", entry yes, aim {}, founder {}, founded {}, target {}, next event {}",
                                    GuildRules::AimWord(entry->aim), NameOf(entry->founder), entry->founded,
                                    entry->target, entry->nextEvent);
    else
        text += ", entry none";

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
