/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PvpTestUtil.h"

#include <atomic>
#include <cctype>

#include "BattlegroundMgr.h"
#include "BattlegroundQueue.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "Group.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "StringFormat.h"
#include "TestPlayer.h"
#include "World.h"
#include "WorldConfig.h"

namespace
{
// Constant-initialized: no static-init order and no guard on the per-aura reads
std::atomic<bool> pvpTestHooks{false};
}  // namespace

void SetPvpTestHooks(bool on) { pvpTestHooks.store(on, std::memory_order_relaxed); }

bool PvpTestHooksOn() { return pvpTestHooks.load(std::memory_order_relaxed); }

namespace PvpTestUtil
{
bool CommandFail(ChatHandler* handler, std::string const& text)
{
    handler->SendSysMessage(text);
    handler->SetSentErrorMessage(true);
    return false;
}

// The startup read, not the reloadable member: a command never runs with the harness's hooks unregistered
bool CheckEnabled(ChatHandler* handler)
{
    if (PvpTestHooksOn())
        return true;

    return CommandFail(handler, "The PvP test harness is disabled (Playerbots.PvpTest.Enable = 0 at startup)");
}

std::vector<std::string> Tokenize(std::string const& text)
{
    std::vector<std::string> tokens;
    std::string current;
    bool quoted = false;
    bool hasToken = false;
    for (char const c : text)
    {
        if (c == '"')
        {
            quoted = !quoted;
            hasToken = true;
            continue;
        }

        if (!quoted && std::isspace(static_cast<unsigned char>(c)))
        {
            if (hasToken)
                tokens.push_back(current);

            current.clear();
            hasToken = false;
            continue;
        }

        current += c;
        hasToken = true;
    }

    if (hasToken)
        tokens.push_back(current);

    return tokens;
}

std::string FormatDuration(uint32 ms)
{
    uint32 const seconds = ms / MsPerSecond;
    return Acore::StringFormat("{}:{:02}", seconds / SecondsPerMinute, seconds % SecondsPerMinute);
}

std::string DescribeMember(ObjectGuid const& guid)
{
    Player* player = ObjectAccessor::FindConnectedPlayer(guid);
    if (!player)
    {
        CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(guid);
        return Acore::StringFormat("  {}: offline", entry ? entry->Name : guid.ToString());
    }

    uint32 queues = 0;
    for (uint32 slot = 0; slot < PLAYER_MAX_BATTLEGROUND_QUEUES; ++slot)
    {
        if (player->GetBattlegroundQueueTypeId(slot) != BATTLEGROUND_QUEUE_NONE)
            ++queues;
    }

    Group const* group = player->GetGroup();
    return Acore::StringFormat("  {}: map {}, group {}, battleground {}, queues {}", player->GetName(),
                               player->GetMapId(), group ? std::to_string(group->GetGUID().GetCounter()) : "none",
                               player->InBattleground() ? std::to_string(player->GetBattlegroundId()) : "none", queues);
}

void LeaveQueues(Player* player)
{
    for (uint32 slot = 0; slot < PLAYER_MAX_BATTLEGROUND_QUEUES; ++slot)
    {
        BattlegroundQueueTypeId const queueTypeId = player->GetBattlegroundQueueTypeId(slot);
        if (queueTypeId == BATTLEGROUND_QUEUE_NONE)
            continue;

        sBattlegroundMgr->GetBattlegroundQueue(queueTypeId).RemovePlayer(player->GetGUID(), true);
        player->RemoveBattlegroundQueueId(queueTypeId);
    }
}

void Restock(Player* player)
{
    PlayerbotFactory factory(player, player->GetLevel());
    factory.InitAmmo();
    factory.InitReagents();
    factory.InitConsumables();
}

PvpTestLevels LevelsOrCap(PvpTestLevels const& levels)
{
    if (levels.Min)
        return levels;

    uint8 const cap = static_cast<uint8>(sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL));
    return {cap, cap};
}

namespace
{
bool CheckLevel(std::string const& name, uint8 level, PvpTestLevels const& levels, std::string& error)
{
    PvpTestLevels const wanted = LevelsOrCap(levels);
    if (level >= wanted.Min && level <= wanted.Max)
        return true;

    error = Acore::StringFormat("{} is level {}, a match needs level {}", name, level, LevelsText(wanted));
    return false;
}
}  // namespace

bool CheckBot(ObjectGuid const& guid, PvpTestLevels const& levels, std::string& error)
{
    CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(guid);
    if (!entry)
    {
        error = Acore::StringFormat("Character {} is unknown", guid.ToString());
        return false;
    }

    if (!sPlayerbotAIConfig.IsInRandomAccountList(entry->AccountId))
    {
        error = Acore::StringFormat("{} is not a random bot", entry->Name);
        return false;
    }

    return CheckLevel(entry->Name, entry->Level, levels, error);
}

Player* FindTestPlayer(ObjectGuid const& guid)
{
    Player* player = ObjectAccessor::FindConnectedPlayer(guid);
    return player && TestPlayerMgr::Instance().IsTestPlayer(player) ? player : nullptr;
}

bool CheckMember(ObjectGuid const& guid, PvpTestLevels const& levels, std::string& error)
{
    if (Player const* person = FindTestPlayer(guid))
        return CheckLevel(person->GetName(), person->GetLevel(), levels, error);

    return CheckBot(guid, levels, error);
}
}  // namespace PvpTestUtil
