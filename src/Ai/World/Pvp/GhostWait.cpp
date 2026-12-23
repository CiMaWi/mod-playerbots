/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GhostWait.h"

#include <algorithm>
#include <ctime>
#include <memory>
#include <vector>

#include "Awareness.h"
#include "AwarenessRules.h"
#include "CellImpl.h"
#include "Corpse.h"
#include "EventLog.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ScriptMgr.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "WorldPvp.h"

namespace WorldPvp
{
namespace
{
PvpMemory& MemoryOf(PlayerbotAI* botAI)
{
    std::unique_ptr<PvpMemory>& memory = botAI->pvpMemory;
    if (!memory)
        memory = std::make_unique<PvpMemory>();
    return *memory;
}

// The yards from the corpse to the nearest alive enemy player within range that the ghost is shown, FAR_YARDS when
// there is none (VW4). The picture is centred on the ghost: it answers while it reaches over the whole ring around the
// corpse
float NearestEnemyYards(PlayerbotAI* botAI, Player* bot, Corpse const* corpse, float range)
{
    std::vector<Player*> players;
    Acore::AnyPlayerInObjectRangeCheck check(corpse, range, true, true);
    AwarenessRules::Picture const* const picture = Awareness::OpenWorldPicture(botAI);
    if (picture && AwarenessRules::HoldsEveryone(*picture) &&
        bot->GetExactDist2d(corpse) + range <= AwarenessRules::PICTURE_YARDS)
    {
        for (std::size_t i = 0; i < picture->count; ++i)
        {
            AwarenessRules::Seen const& seen = picture->units[i];
            Player* const player = seen.type == AwarenessRules::UnitType::Player
                                       ? ObjectAccessor::GetPlayer(*bot, ObjectGuid(seen.guid))
                                       : nullptr;
            if (player && check(player))
                players.push_back(player);
        }
    }
    else
    {
        Acore::PlayerListSearcher<Acore::AnyPlayerInObjectRangeCheck> searcher(corpse, players, check);
        Cell::VisitObjects(corpse, searcher, range);
    }
    float nearest = FAR_YARDS;
    for (Player* const player : players)
    {
        // The engine's question for what a dead player's client is shown (Awareness' fill asks the same)
        if (player->GetTeamId() != bot->GetTeamId() && bot->CanSeeOrDetect(player, false, true))
            nearest = std::min(nearest, corpse->GetExactDist(player));
    }
    return nearest;
}

class GhostWaitPlayerScript : public PlayerScript
{
public:
    GhostWaitPlayerScript() : PlayerScript("GhostWaitPlayerScript", {PLAYERHOOK_ON_PLAYER_RESURRECT}) {}

    // Any player's resurrection by any path (its corpse, a spirit healer, a spell, the console): the player's map
    // thread, or the world thread (a console command, an accepted spell), which never overlaps that map's update. A
    // bot's ghost wait ends with it
    void OnPlayerResurrect(Player* player, float /*restorePercent*/, bool& /*applySickness*/) override
    {
        PlayerbotAI* const botAI = player ? GET_PLAYERBOT_AI(player) : nullptr;
        if (botAI && botAI->pvpMemory)
            GhostRevived(*botAI->pvpMemory);
    }
};
}  // namespace

RealMasterFacts RealMasterOf(PlayerbotAI* botAI)
{
    if (!botAI)
        return RealMasterFacts();
    if (botAI->HasGameClientMaster())
        return {true, botAI->GetMaster()};
    if (!TestConstraints::HasRealMaster(botAI->testConstraints))
        return RealMasterFacts();
    Player* const bot = botAI->GetBot();
    Player* master = botAI->GetMaster();
    if (!master || master == bot)
        master = botAI->GetGroupLeader();
    return {true, master != bot ? master : nullptr};
}

GhostPlan PlanGhostFor(PlayerbotAI* botAI, Corpse const* corpse)
{
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    Map const* const map = bot ? bot->GetMap() : nullptr;
    if (!bot || !corpse || !map || map->Instanceable() || bot->InBattleground() || !botAI->IsPersistentBot() ||
        RealMasterOf(botAI).has || corpse->GetMapId() != bot->GetMapId())
        return GhostPlan();
    uint32 const nowMs = getMSTime();
    PvpMemory& memory = MemoryOf(botAI);
    if (!GhostCheckDue(memory, nowMs))
        return GhostHeld(memory, nowMs);

    PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "WorldPvp ghost") : nullptr);
    GhostValues const& values = GhostConfigValues();
    time_t const now = GetEpochTime().count();
    time_t const released = corpse->GetGhostTime();
    uint32 const ghostMs =
        now > released ? static_cast<uint32>(std::min<time_t>(now - released, DAY)) * IN_MILLISECONDS : 0;
    GhostTurn const turn =
        GhostChecked(memory, NearestEnemyYards(botAI, bot, corpse, values.enemyYards), ghostMs, nowMs, values);
    if (turn.row)
        EventLog::Emit(bot, EventLog::EventType::GhostWait, turn.row, 0, turn.amount);
    return turn.plan;
}
}  // namespace WorldPvp

void AddGhostWaitScripts() { new WorldPvp::GhostWaitPlayerScript(); }
