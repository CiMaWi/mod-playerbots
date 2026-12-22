/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BotCircleMgr.h"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>

#include "BotPastMgr.h"
#include "BotRowStore.h"
#include "BotStores.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "PlayerbotsDatabase.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "ThreadCheck.h"
#include "WorldSession.h"

using CircleRules::Kind;

namespace
{
// The store's Policy (BotRowStore.h): a row's asynchronous save. The forget is BotCircleMgr's own: it needs the
// deleted bot's circle, which BotRowStore's hook no longer has
struct CircleRowPolicy
{
    static void Save(uint32 guid, BotCircleMgr::Row const& row)
    {
        PlayerbotsDatabase.Execute(
            Acore::StringFormat("REPLACE INTO playerbots_bot_circle (guid, circle_id, kind) VALUES ({}, {}, {})", guid,
                                row.CircleId, static_cast<uint32>(row.Of)));
    }
};

using CircleStore = BotRowStore<BotCircleMgr::Row, CircleRowPolicy>;

CircleStore& Rows() { return CircleStore::Instance(); }

bool HoldsShared(uint32 guid, uint32 circleId)
{
    std::vector<PastRules::Statement> const statements = BotPastMgr::Instance().Statements(guid);
    return std::any_of(statements.begin(), statements.end(),
                       [circleId](PastRules::Statement const& statement) { return statement.SharedId == circleId; });
}

// The console's name or guid of a character; 0 and an answer when there is none
uint32 ReadCharacter(ChatHandler* handler, std::string const& target)
{
    ObjectGuid guid = ObjectGuid::Empty;
    std::string name = target;
    if (std::optional<uint32> const number = Acore::StringTo<uint32>(target))
        guid = ObjectGuid::Create<HighGuid::Player>(*number);
    else if (normalizePlayerName(name))
        guid = sCharacterCache->GetCharacterGuidByName(name);

    if (!guid.IsEmpty() && sCharacterCache->GetCharacterCacheByGuid(guid))
        return guid.GetCounter();

    handler->PSendSysMessage("No character {}.", target);
    return 0;
}

std::string NameOf(uint32 guid)
{
    CharacterCacheEntry const* character =
        sCharacterCache->GetCharacterCacheByGuid(ObjectGuid::Create<HighGuid::Player>(guid));
    return character ? character->Name : "#" + std::to_string(guid);
}

void Show(ChatHandler* handler, uint32 guid)
{
    std::optional<BotCircleMgr::Row> const row = BotCircleMgr::Instance().Find(guid);
    if (!row)
    {
        handler->PSendSysMessage("CIRCLE {} none", NameOf(guid));
        return;
    }

    std::string members;
    for (uint32 const member : BotCircleMgr::Instance().Members(row->CircleId))
        members += " " + NameOf(member);
    handler->PSendSysMessage("CIRCLE {} {} {} members{}", NameOf(guid), CircleRules::KindWord(row->Of), row->CircleId,
                             members);
}
}  // namespace

void BotCircleMgr::StoreRow(uint32 guid, Row const& row)
{
    Rows().Replace(guid, [&row](Row const*) { return row; });
    std::unique_lock<std::shared_mutex> guard(_circlesLock);
    _circles[row.CircleId].insert(guid);
}

void BotCircleMgr::DeleteRow(uint32 guid, uint32 circleId)
{
    Rows().Erase(guid);
    PlayerbotsDatabase.Execute(Acore::StringFormat("DELETE FROM playerbots_bot_circle WHERE guid = {}", guid));
    std::unique_lock<std::shared_mutex> guard(_circlesLock);
    auto const it = _circles.find(circleId);
    if (it == _circles.end())
        return;

    it->second.erase(guid);
    if (it->second.empty())
        _circles.erase(it);
}

BotCircleMgr::ByCircle BotCircleMgr::AllCircles() const
{
    std::shared_lock<std::shared_mutex> guard(_circlesLock);
    return _circles;
}

void BotCircleMgr::ShowCounts(ChatHandler* handler) const
{
    // Per kind the circles of one (a bot whose shared past outlived the others), two and three bots
    std::array<std::array<uint32, CircleRules::MAX_MEMBERS>, CircleRules::KINDS.size()> counts = {};
    ByCircle const circles = AllCircles();
    std::size_t bots = 0;
    for (auto const& [circleId, members] : circles)
    {
        bots += members.size();
        if (std::optional<Row> const row = Find(*members.begin()))
            ++counts[static_cast<std::size_t>(row->Of)][std::min(members.size(), CircleRules::MAX_MEMBERS) - 1];
    }

    handler->PSendSysMessage("Bot circles: {} circles of {} bots", circles.size(), bots);
    for (CircleRules::KindRow const& kind : CircleRules::KINDS)
    {
        std::array<uint32, CircleRules::MAX_MEMBERS> const& sizes = counts[static_cast<std::size_t>(kind.Of)];
        handler->PSendSysMessage("CIRCLES {} one {} two {} three {}", kind.Word, sizes[0], sizes[1], sizes[2]);
    }
}

void BotCircleMgr::Load()
{
    PLAYERBOT_CHECK_WORLD_THREAD("BotCircleMgr::Load");
    // One query for all bots (startup, world thread)
    if (QueryResult result = PlayerbotsDatabase.Query("SELECT guid, circle_id, kind FROM playerbots_bot_circle"))
    {
        do
        {
            Field* fields = result->Fetch();
            uint32 const guid = fields[0].Get<uint32>();
            uint32 const circleId = fields[1].Get<uint32>();
            std::optional<Kind> const kind = CircleRules::KindOf(fields[2].Get<uint8>());
            _lastId = std::max(_lastId, circleId);  // a skipped row's too: a new id is above every one in the table
            if (!circleId || !kind)
            {
                LOG_ERROR("playerbots", "playerbots_bot_circle: guid {} has circle {} of kind {}, skipped", guid,
                          circleId, fields[2].Get<uint8>());
                continue;
            }

            Rows().LoadRow(guid, {circleId, *kind});
            std::unique_lock<std::shared_mutex> guard(_circlesLock);
            _circles[circleId].insert(guid);
        } while (result->NextRow());
    }

    // The startup sweep deletes rows without a forget (BotStores::SweepPlayerbotsRows), so a bot may be alone now
    ByCircle const circles = AllCircles();
    for (auto const& [circleId, members] : circles)
        if (members.size() == 1)
            EndIfAlone(circleId);

    LOG_INFO("playerbots", "Bot circles loaded: {} bots", Rows().Size());
    BotStores::RegisterForget("circle", [](uint32 guid) { Instance().Leave(guid); });
}

std::optional<BotCircleMgr::Row> BotCircleMgr::Find(uint32 guid) const { return Rows().Find(guid); }

std::vector<uint32> BotCircleMgr::Members(uint32 circleId) const
{
    std::shared_lock<std::shared_mutex> guard(_circlesLock);
    auto const it = _circles.find(circleId);
    return it == _circles.end() ? std::vector<uint32>() : std::vector<uint32>(it->second.begin(), it->second.end());
}

bool BotCircleMgr::Empty() const { return !Rows().Size(); }

uint32 BotCircleMgr::RetireProtect(uint32 guid) const
{
    PLAYERBOT_CHECK_WORLD_THREAD("BotCircleMgr::RetireProtect");
    std::optional<Row> const row = Find(guid);
    if (!row)
        return 0;

    return CircleRules::RetireProtectOf(guid, Members(row->CircleId),
                                        [&row](uint32 member) { return HoldsShared(member, row->CircleId); });
}

std::optional<CircleRules::Bot> BotCircleMgr::Facts(uint32 guid) const
{
    PLAYERBOT_CHECK_WORLD_THREAD("BotCircleMgr::Facts");
    CharacterCacheEntry const* character =
        sCharacterCache->GetCharacterCacheByGuid(ObjectGuid::Create<HighGuid::Player>(guid));
    if (!character)
        return std::nullopt;

    CircleRules::Bot bot;
    bot.Guid = guid;
    bot.Race = character->Race;
    bot.Class = character->Class;
    bot.Level = character->Level;
    bot.Female = character->Sex == GENDER_FEMALE;
    bot.HasPast = !BotPastMgr::Instance().Statements(guid).empty();
    return bot;
}

std::vector<CircleRules::Circle> BotCircleMgr::Circles() const
{
    std::vector<CircleRules::Circle> circles;
    for (auto const& [circleId, members] : AllCircles())
    {
        CircleRules::Circle circle;
        circle.Id = circleId;
        for (uint32 const guid : members)
        {
            if (std::optional<Row> const row = Find(guid))
                circle.Of = row->Of;
            if (std::optional<CircleRules::Bot> const bot = Facts(guid))
                circle.Members.push_back(*bot);
        }
        circles.push_back(std::move(circle));
    }
    return circles;
}

uint32 BotCircleMgr::Apply(uint32 newcomer, CircleRules::Answer const& answer)
{
    PLAYERBOT_CHECK_WORLD_THREAD("BotCircleMgr::Apply");
    if (answer.What == CircleRules::Outcome::Nothing || Find(newcomer))
        return 0;

    if (answer.What == CircleRules::Outcome::NewCircle)
        return Find(answer.With) ? 0 : Tie(answer.Of, {newcomer, answer.With});

    if (Members(answer.CircleId).size() != CircleRules::MAX_MEMBERS - 1)
        return 0;

    StoreRow(newcomer, {answer.CircleId, answer.Of});
    return answer.CircleId;
}

uint32 BotCircleMgr::Tie(Kind kind, std::vector<uint32> const& guids)
{
    PLAYERBOT_CHECK_WORLD_THREAD("BotCircleMgr::Tie");
    uint32 const circleId = NewId();
    if (!circleId)
        return 0;

    for (uint32 const guid : guids)
        Leave(guid);
    for (uint32 const guid : guids)
        StoreRow(guid, {circleId, kind});
    return circleId;
}

void BotCircleMgr::Leave(uint32 guid)
{
    PLAYERBOT_CHECK_WORLD_THREAD("BotCircleMgr::Leave");
    std::optional<Row> const row = Find(guid);
    if (!row)
        return;

    DeleteRow(guid, row->CircleId);
    EndIfAlone(row->CircleId);
}

void BotCircleMgr::EndIfAlone(uint32 circleId)
{
    std::vector<uint32> const members = Members(circleId);
    if (members.size() == 1 && CircleRules::Ends(members.size(), HoldsShared(members.front(), circleId)))
        DeleteRow(members.front(), circleId);
}

uint32 BotCircleMgr::NewId()
{
    uint32 const last = std::max(_lastId, BotPastMgr::Instance().MaxSharedId());
    if (last == std::numeric_limits<uint32>::max())
    {
        LOG_ERROR("playerbots", "Bot circles: no circle id is left above {}", last);
        return 0;
    }

    _lastId = last + 1;
    return _lastId;
}

bool BotCircleMgr::HandleCircleCommand(ChatHandler* handler, char const* args)
{
    std::istringstream in(args ? args : "");
    std::vector<std::string> words;
    for (std::string word; in >> word;)
        words.push_back(word);

    if (words.empty())
    {
        Instance().ShowCounts(handler);
        return true;
    }

    std::string const& verb = words[0];
    bool const set = verb == "set" && words.size() > 1;
    bool const clear = verb == "clear" && words.size() > 1;
    if (!set && !clear)
    {
        if (words.size() > 1 || verb == "set" || verb == "clear")
        {
            handler->PSendSysMessage(
                "Usage: .playerbots circle [<bot name|guid>] | set <siblings|cousins|couple|friends|rivals> <bot> "
                "<bot> [<bot>] | clear <bot>");
            return false;
        }

        uint32 const guid = ReadCharacter(handler, verb);
        if (guid)
            Show(handler, guid);
        return guid != 0;
    }

    WorldSession* const session = handler->GetSession();
    if (session && session->GetSecurity() < SEC_GAMEMASTER)
    {
        handler->PSendSysMessage("A change of a bot's circle needs a game master.");
        return false;
    }

    std::vector<uint32> guids;
    for (std::size_t i = set ? 2 : 1; i < words.size(); ++i)
    {
        uint32 const guid = ReadCharacter(handler, words[i]);
        if (!guid)
            return false;
        guids.push_back(guid);
    }

    BotCircleMgr& mgr = Instance();
    if (clear)
    {
        for (uint32 const guid : guids)
        {
            mgr.Leave(guid);
            Show(handler, guid);
        }
        return true;
    }

    std::optional<Kind> const kind = CircleRules::KindOf(words[1]);
    std::vector<CircleRules::Bot> bots;
    for (uint32 const guid : guids)
        if (std::optional<CircleRules::Bot> const bot = mgr.Facts(guid))
            bots.push_back(*bot);

    // The levels and a written past are the draw's rules only: a test ties the bots it has
    if (!kind || !CircleRules::MayForm(*kind, bots))
    {
        handler->PSendSysMessage("CIRCLE set {} refused {}", words[1], kind ? "bots" : "kind");
        return false;
    }

    if (!mgr.Tie(*kind, guids))
    {
        handler->PSendSysMessage("CIRCLE set {} refused id", words[1]);
        return false;
    }

    Show(handler, guids.front());
    return true;
}
