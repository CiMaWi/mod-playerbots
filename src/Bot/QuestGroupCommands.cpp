/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <mutex>
#include <string_view>

#include "AiFactory.h"
#include "AwarenessRules.h"
#include "BotWatch.h"
#include "Chat.h"
#include "FriendMgr.h"
#include "Group.h"
#include "GroupMgr.h"
#include "GroupPurposeMgr.h"
#include "Log.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "QuestGroupBoard.h"
#include "QuestGroupBoardState.h"
#include "TestConstraints.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "TravelGraph.h"

using GroupPurposeRules::Kind;
using GroupPurposeRules::Purpose;

namespace
{
// A roster member's name for the console (its guid while it is offline)
std::string NameOfGuid(uint64 guid)
{
    if (Player const* player = ObjectAccessor::FindConnectedPlayer(ObjectGuid(guid)))
        return player->GetName();
    return std::to_string(ObjectGuid(guid).GetCounter());
}
}  // namespace

bool QuestGroupBoard::HandleFormCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("QuestGroupBoard::HandleFormCommand");
    std::vector<Player*> bots;
    for (std::string_view const word : GroupPurposeRules::Words(args ? args : ""))
    {
        std::string const name(word);
        Player* bot = ObjectAccessor::FindPlayerByName(name);
        if (!bot)
        {
            handler->SendErrorMessage("QGROUP form: refused, {} is not online", name);
            return false;
        }
        bots.push_back(bot);
    }

    std::string const refused = Instance().Form(bots);
    if (!refused.empty())
    {
        handler->SendErrorMessage("QGROUP form: refused, {}", refused);
        return false;
    }

    Group const* group = bots[0]->GetGroup();
    handler->PSendSysMessage("QGROUP form: group {} formed, {} members", group ? group->GetGUID().GetCounter() : 0,
                             bots.size());
    return true;
}

bool QuestGroupBoard::HandleListCommand(ChatHandler* handler, char const* /*args*/)
{
    PLAYERBOT_CHECK_WORLD_THREAD("QuestGroupBoard::HandleListCommand");
    uint32 count = 0;
    for (Purpose const* purpose : GroupPurposeMgr::Instance().All())
    {
        if (purpose->kind != Kind::Questing)
            continue;

        ++count;
        std::string members;
        if (Group const* group = sGroupMgr->GetGroupByGUID(purpose->group))
            for (Group::MemberSlot const& slot : group->GetMemberSlots())
                members += (members.empty() ? "" : ",") + slot.name;
        handler->PSendSysMessage("QGROUP {}: state {} members {}", purpose->group,
                                 GroupPurposeRules::StateWord(purpose->state), members.empty() ? "-" : members);
    }
    QuestGroupBoard& board = Instance();
    {
        std::lock_guard<std::mutex> lock(board._state->formMutex);
        handler->PSendSysMessage("QGROUP forming: asks {} jobs {} joins {} declined {} dropped {} pairs {} asking {}",
                                 board._state->asks, board._state->jobs, board._state->joins, board._state->refused,
                                 board._state->dropped, board._state->pairs.Stamped(), board._state->pairs.InFlight());
    }
    handler->PSendSysMessage("QGROUP list: {} groups", count);
    return true;
}

bool QuestGroupBoard::HandleFailCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("QuestGroupBoard::HandleFailCommand");
    std::vector<std::string_view> const words = GroupPurposeRules::Words(args ? args : "");
    if (words.size() != 1)
    {
        handler->SendErrorMessage("QGROUP fail: refused, usage fail <bot>");
        return false;
    }
    std::string const name(words.front());
    Player* bot = ObjectAccessor::FindPlayerByName(name);
    if (!bot)
    {
        handler->SendErrorMessage("QGROUP fail: refused, {} is not online", name);
        return false;
    }

    uint64 const self = bot->GetGUID().GetRawValue();
    QuestGroupBoard& board = Instance();
    uint32 id = 0;
    uint32 node = 0;
    bool away = false;
    {
        std::lock_guard<std::mutex> lock(board._state->mutex);
        auto const group = board._state->memberGroup.find(self);
        auto const found = group != board._state->memberGroup.end() ? board._state->groups.find(group->second)
                                                                    : board._state->groups.end();
        if (found != board._state->groups.end())
        {
            id = found->first;
            node = found->second.stop.hold.Held().node;
            auto const own = found->second.members.find(self);
            away = own == found->second.members.end() || own->second.away;
        }
    }
    if (!node || away)
    {
        handler->SendErrorMessage("QGROUP fail: refused, {}", !id     ? "the bot is in no questing group"
                                                              : !node ? "the group holds no stop"
                                                                      : "the bot is away from its group");
        return false;
    }

    board.NoteOrderFailed(self, node);
    handler->PSendSysMessage("QGROUP fail: group {} node {}", id, node);
    return true;
}

bool QuestGroupBoard::HandleCheckCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("QuestGroupBoard::HandleCheckCommand");
    std::vector<std::string_view> const words = GroupPurposeRules::Words(args ? args : "");
    if (words.empty())
    {
        handler->SendErrorMessage(
            "QGROUP check: usage check <bot> [members=N] [version=V] [held=yes|no] [shared=yes|no] [loot=free|other] "
            "[stop=N|mine] [gaveway=N] [away=yes|no]");
        return false;
    }
    std::string const name(words.front());
    Player* bot = ObjectAccessor::FindPlayerByName(name);
    if (!bot)
    {
        handler->SendErrorMessage("QGROUP check: {} is not online", name);
        return false;
    }

    Group const* group = bot->GetGroup();
    uint32 const id = group ? group->GetGUID().GetCounter() : 0;
    uint64 const self = bot->GetGUID().GetRawValue();
    QuestGroupBoard& board = Instance();
    std::lock_guard<std::mutex> lock(board._state->mutex);
    auto const found = board._state->groups.find(id);
    State::Entry const* entry = found != board._state->groups.end() ? &found->second : nullptr;
    Published const* published = entry ? entry->published.get() : nullptr;
    uint32 const version = published ? published->version : 0;
    uint32 const node = published ? FirstNode(published->route.get()) : 0;

    // A member holds the plan when its last plan taken read this version and begins at the shared first stop
    auto const holds = [entry, version, node](uint64 guid)
    {
        if (!entry || !version)
            return false;
        auto const it = entry->members.find(guid);
        return it != entry->members.end() && it->second.held == version && it->second.heldNode == node;
    };
    std::string held;
    size_t holding = 0;
    size_t written = 0;
    if (entry)
        for (uint64 guid : entry->roster)
        {
            auto const it = entry->members.find(guid);
            bool const has = it != entry->members.end();
            written += has && it->second.inputs.snapshot ? 1 : 0;
            holding += holds(guid) ? 1 : 0;
            held += Acore::StringFormat("{}{}:{}:{}", held.empty() ? "" : ",", NameOfGuid(guid),
                                        has ? it->second.held : 0, has ? it->second.heldNode : 0);
        }
    size_t const members = entry ? entry->roster.size() : 0;
    // WS13d: the shares the published plan names (recipient<quest@holder) and those waiting for holder and recipient
    // to stand together (recipient<quest@holder:yards apart, -1 when one is not on the other's map)
    std::string shares;
    if (published)
        for (size_t i = 0; i < published->roster.size() && i < published->sharedFrom.size(); ++i)
            for (SharedFrom const& from : published->sharedFrom[i])
                shares += Acore::StringFormat("{}{}<{}@{}", shares.empty() ? "" : ",", NameOfGuid(published->roster[i]),
                                              from.quest, NameOfGuid(from.holder));
    std::string waiting;
    for (State::PendingShare const& share : board._state->pendingShares)
    {
        if (share.group != id)
            continue;
        Player* recipient = ObjectAccessor::FindConnectedPlayer(ObjectGuid(share.recipient));
        Player* holder = ObjectAccessor::FindConnectedPlayer(ObjectGuid(share.holder));
        int32 const yards =
            recipient && holder && recipient->IsInMap(holder) ? static_cast<int32>(recipient->GetDistance(holder)) : -1;
        waiting += Acore::StringFormat("{}{}<{}@{}:{}", waiting.empty() ? "" : ",", NameOfGuid(share.recipient),
                                       share.quest, NameOfGuid(share.holder), yards);
    }
    std::string_view const loot = !group ? "-" : group->GetLootMethod() == FREE_FOR_ALL ? "free" : "other";
    std::string const facts = Acore::StringFormat(
        "group {} members {} inputs {} version {} node {} stops {} jobs {} out {} dropped {} failed {} held {} away {} "
        "waits {} waiting {} left {} stop {} ends {} shares {} due {} loot {}",
        id, members, written, version, node, published && published->route ? published->route->orders.size() : 0,
        entry ? entry->jobs : 0, entry && entry->turn.inFlight ? 1 : 0, entry ? entry->dropped : 0,
        entry ? entry->failed : 0, held.empty() ? "-" : held, entry ? static_cast<uint32>(entry->away) : 0,
        entry ? entry->waits : 0, entry && entry->stop.hold.WaitFromMs() ? 1 : 0, entry ? entry->stop.hold.Left() : 0,
        entry ? entry->stop.hold.Held().node : 0, entry ? entry->stopEnds : 0, shares.empty() ? "-" : shares,
        waiting.empty() ? "-" : waiting, loot);

    std::string gaps;
    auto const gap = [&gaps](std::string const& text) { gaps += (gaps.empty() ? "" : ", ") + text; };
    for (size_t i = 1; i < words.size(); ++i)
    {
        std::string_view const word = words[i];
        size_t const equals = word.find('=');
        std::string_view const key = word.substr(0, equals);
        std::string_view const value = equals == std::string_view::npos ? std::string_view{} : word.substr(equals + 1);
        if (key == "members")
        {
            if (std::to_string(members) != value)
                gap(Acore::StringFormat("members {} not {}", members, value));
        }
        else if (key == "version")
        {
            if (std::to_string(version) != value)
                gap(Acore::StringFormat("version {} not {}", version, value));
        }
        else if (key == "held" && (value == "yes" || value == "no"))
        {
            if (holds(self) != (value == "yes"))
                gap(Acore::StringFormat("held {}", holds(self) ? "yes" : "no"));
        }
        else if (key == "shared" && (value == "yes" || value == "no"))
        {
            bool const shared = entry && version && holding == members;
            if (shared != (value == "yes"))
                gap(Acore::StringFormat("shared {} ({} of {} hold version {})", shared ? "yes" : "no", holding, members,
                                        version));
        }
        // WS17c: the group's held stop is node N, or (mine) the one the member's last plan taken begins at. The check
        // reads the board when the runner gets to the row (about 2 s late): a member whose stop ended after its last
        // take (present or away), and that has not taken the next share yet, still holds the stop just over
        else if (key == "stop" && !value.empty())
        {
            uint32 const stop = entry ? entry->stop.hold.Held().node : 0;
            uint32 mine = 0;
            bool between = false;
            if (entry)
                if (auto const it = entry->members.find(self); it != entry->members.end())
                {
                    mine = it->second.heldNode;
                    between = mine && mine == entry->endNode && it->second.heldMs &&
                              entry->endMs - it->second.heldMs < 0x80000000u;  // the end came after its take
                }
            if (value == "mine" ? (!stop || stop != mine) && !between : std::to_string(stop) != value)
                gap(Acore::StringFormat("stop {} (its own {})", stop, mine));
        }
        // WS17c fix round: no plan moved the held stop off the front while a member's own orders still led there
        else if (key == "gaveway")
        {
            uint32 const gave = entry ? entry->gaveWay : 0;
            if (std::to_string(gave) != value)
                gap(Acore::StringFormat("gaveway {} not {}", gave, value));
        }
        // GC21: every bot of the roster has a price (a person's ask is answered by it)
        else if (key == "priced" && (value == "yes" || value == "no"))
        {
            bool const priced = entry && std::all_of(entry->roster.begin(), entry->roster.end(),
                                                     [entry](uint64 guid)
                                                     {
                                                         auto const it = entry->members.find(guid);
                                                         return it != entry->members.end() &&
                                                                (it->second.price || it->second.inputs.person);
                                                     });
            if (priced != (value == "yes"))
                gap(Acore::StringFormat("priced {}", priced ? "yes" : "no"));
        }
        // Map chunks 2 MD4a: the board has this member away (IsAway), what a mate beyond its reach goes by
        else if (key == "away" && (value == "yes" || value == "no"))
        {
            bool const away = entry && entry->members.count(self) && entry->members.at(self).away;
            if (away != (value == "yes"))
                gap(Acore::StringFormat("away {}", away ? "yes" : "no"));
        }
        else if (key == "loot" && (value == "free" || value == "other"))
        {
            if (loot != value)
                gap(Acore::StringFormat("loot {} not {}", loot, value));
        }
        else
        {
            handler->SendErrorMessage("QGROUP check: unknown {}", std::string(word));
            return false;
        }
    }

    std::string const reply = gaps.empty()
                                  ? Acore::StringFormat("FIXTURE check {}: ok, {}", bot->GetName(), facts)
                                  : Acore::StringFormat("FIXTURE check {}: gap, {}; {}", bot->GetName(), gaps, facts);
    LOG_INFO("playerbots", "{}", reply);
    handler->SendSysMessage(reply);
    return true;
}

// Groups and guilds WS18i (WS.67): `group show [bot] [members=N]`, the bot's group for the watcher: group id and age
// (since the board's first write of a member), leader, each member's level, class, spec, yards from the viewer's bot
// and state, the purpose and its state, the held stop and its kind, the shared quests. The bot is the first word, else
// the selected player, else the watched bot. With members=N it answers with one `FIXTURE check` row only (the
// scenario runner reads that prefix)
bool QuestGroupBoard::HandleShowCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("QuestGroupBoard::HandleShowCommand");
    std::vector<std::string_view> const words = GroupPurposeRules::Words(args ? args : "");
    Player* bot = nullptr;
    size_t first = 0;
    if (!words.empty() && words.front().find('=') == std::string_view::npos)
    {
        std::string const name(words.front());
        bot = ObjectAccessor::FindPlayerByName(name);
        first = 1;
        if (!bot)
        {
            handler->SendErrorMessage("GROUP show: {} is not online", name);
            return false;
        }
    }
    else
    {
        // Without a selection the core answers with the viewer, who comes after the bot it watches
        Player* const viewer = handler->GetPlayer();
        bot = handler->getSelectedPlayer();
        if (!bot || bot == viewer)
            if (Player* const watched = BotWatch::WatchedBotOf(viewer))
                bot = watched;
        if (!bot)
        {
            handler->SendErrorMessage("GROUP show: usage show [bot] [members=N] (or select or watch a bot)");
            return false;
        }
    }

    Group const* group = bot->GetGroup();
    if (!group)
    {
        handler->PSendSysMessage("GROUP show {}: not in a group", bot->GetName());
        return true;
    }
    uint32 const id = group->GetGUID().GetCounter();
    uint32 const now = getMSTime();

    std::string const prefix = Acore::StringFormat("GROUP show {}:", bot->GetName());
    uint32 members = 0;
    std::vector<std::string> roster;
    std::string stopText = "none";
    std::string shares;
    uint32 ageMs = 0;
    {
        QuestGroupBoard& board = Instance();
        std::lock_guard<std::mutex> lock(board._state->mutex);
        auto const found = board._state->groups.find(id);
        State::Entry const* entry = found != board._state->groups.end() ? &found->second : nullptr;
        if (entry)
        {
            for (auto const& [guid, mate] : entry->members)
                if (mate.since && now - mate.since > ageMs)
                    ageMs = now - mate.since;
            if (entry->stop.hold.Held().node)
                stopText = Acore::StringFormat(
                    "{} kind {} held {} ms", entry->stop.hold.Held().node, entry->stop.heldFar ? "far" : "quest",
                    entry->stop.hold.Held().begunMs ? now - entry->stop.hold.Held().begunMs : 0);
            if (Published const* published = entry->published.get())
                for (size_t i = 0; i < published->roster.size() && i < published->sharedFrom.size(); ++i)
                    for (SharedFrom const& from : published->sharedFrom[i])
                        shares +=
                            Acore::StringFormat("{}{}<{}@{}", shares.empty() ? "" : ",",
                                                NameOfGuid(published->roster[i]), from.quest, NameOfGuid(from.holder));
        }
        for (Group::MemberSlot const& slot : group->GetMemberSlots())
        {
            ++members;
            Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid);
            if (!member)
            {
                roster.push_back(Acore::StringFormat("{} {} offline", prefix, slot.name));
                continue;
            }
            bool const away = entry && entry->members.count(slot.guid.GetRawValue()) &&
                              entry->members.at(slot.guid.GetRawValue()).away;
            char const* state = !member->IsAlive()    ? "dead"
                                : InInterlude(member) ? "errand"
                                : away                ? "away"
                                                      : "questing";
            std::string const yards =
                member->IsInMap(bot) ? std::to_string(static_cast<int32>(member->GetDistance(bot))) : std::string("-");
            roster.push_back(Acore::StringFormat("{} {} level {} class {} spec {} yd {} state {}", prefix, slot.name,
                                                 member->GetLevel(), member->getClass(),
                                                 AiFactory::GetPlayerSpecName(member), yards, state));
        }
    }
    std::string purposeText = "none";
    if (GroupPurposeRules::Purpose const* purpose = GroupPurposeMgr::Instance().ByGroup(id))
        purposeText = Acore::StringFormat("{} state {}", GroupPurposeRules::KindWord(purpose->kind),
                                          GroupPurposeRules::StateWord(purpose->state));
    std::string const age = ageMs ? Acore::StringFormat("{}s", ageMs / 1000) : std::string("-");
    std::string const leader = NameOfGuid(group->GetLeaderGUID().GetRawValue());

    // members=N answers as the board's check does: one verdict row, the facts in it
    uint32 want = 0;
    bool wanted = false;
    for (size_t i = first; i < words.size(); ++i)
    {
        std::string_view const word = words[i];
        if (word.rfind("members=", 0) != 0)
        {
            handler->SendErrorMessage("GROUP show: unknown {}", std::string(word));
            return false;
        }
        wanted = true;
        want = static_cast<uint32>(std::strtoul(std::string(word.substr(8)).c_str(), nullptr, 10));
    }
    std::string const facts =
        Acore::StringFormat("group {} age {} leader {} members {} purpose {} stop {} shares {}", id, age, leader,
                            members, purposeText, stopText, shares.empty() ? "-" : shares);
    if (wanted)
    {
        std::string const reply = want == members
                                      ? Acore::StringFormat("FIXTURE check {}: ok, {}", bot->GetName(), facts)
                                      : Acore::StringFormat("FIXTURE check {}: gap, members {} not {}; {}",
                                                            bot->GetName(), members, want, facts);
        LOG_INFO("playerbots", "{}", reply);
        handler->SendSysMessage(reply);
        return true;
    }
    handler->PSendSysMessage("{} {}", prefix, facts);
    for (std::string const& line : roster)
        handler->SendSysMessage(line);
    return true;
}
