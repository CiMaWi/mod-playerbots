/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#include "ObjectiveBoard.h"

#include <algorithm>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Chat.h"
#include "GameEventMgr.h"
#include "ObjectMgr.h"
#include "ObjectiveCatalog.h"
#include "ObjectiveMemory.h"
#include "OutdoorPvP.h"
#include "OutdoorPvPMgr.h"
#include "PerfMonitor.h"
#include "PlannerIndexes.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "StringFormat.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "WorldStatePackets.h"

namespace
{
using namespace Objectives;

constexpr std::uint32_t REFRESH_MS = 1000;
// The game events of Venture Bay's last owner (the core's OutdoorPvPGH.h)
constexpr std::uint16_t VENTURE_BAY_ALLIANCE_EVENT = 65;
constexpr std::uint16_t VENTURE_BAY_HORDE_EVENT = 66;

Planner::SharedSlot<ObjectiveBoard::Board> _slot;
std::uint32_t _sinceRefresh = REFRESH_MS;  // world thread only

char const* SideWord(std::optional<std::uint8_t> side)
{
    if (!side)
        return "unknown";
    return *side == SIDE_ALLIANCE ? "alliance" : *side == SIDE_HORDE ? "horde" : "neutral";
}

std::optional<AreaState> StateOf(AreaRow const& row)
{
    OutdoorPvP* const script = sOutdoorPvPMgr->GetOutdoorPvPToZoneId(row.zone);
    if (!script)
        return std::nullopt;
    WorldPackets::WorldState::InitWorldStates packet;
    {
        std::lock_guard<std::recursive_mutex> const lock(*script->GetScriptLock());
        script->FillInitialWorldStates(packet);
    }
    std::vector<WorldStatePair> pairs;
    pairs.reserve(packet.Worldstates.size());
    for (auto const& shown : packet.Worldstates)
        pairs.push_back({shown.VariableID, shown.Value});
    AreaState state = Decode(row, pairs);
    // Its packet shows nothing; the shops and guards that a player sees there follow these events
    if (row.area == Area::VentureBay)
        state.points[0].owner = sGameEventMgr->IsActiveEvent(VENTURE_BAY_ALLIANCE_EVENT) ? SIDE_ALLIANCE
                                : sGameEventMgr->IsActiveEvent(VENTURE_BAY_HORDE_EVENT)  ? SIDE_HORDE
                                                                                         : SIDE_NEUTRAL;
    return state;
}

std::string StateText(AreaRow const& row, AreaState const& state)
{
    std::string text;
    for (std::size_t at = 0; at < row.points.size() && at < MAX_POINTS; ++at)
    {
        PointState const& point = state.points[at];
        text += Acore::StringFormat(" {} {}", row.points[at].word, SideWord(point.owner));
        if (point.takenBy)
            text += Acore::StringFormat(" (taken by {})", SideWord(point.takenBy));
    }
    if (state.locked)
        text += Acore::StringFormat(" locked {} min", state.lockMinutes);
    if (state.scoreTarget)
        text += Acore::StringFormat(" alliance {} horde {} of {}", state.scores[SIDE_ALLIANCE],
                                    state.scores[SIDE_HORDE], state.scoreTarget);
    if (state.guardsLeft)
        text += Acore::StringFormat(" guards {}", *state.guardsLeft);
    if (row.area == Area::Halaa)
    {
        constexpr char const* SIGNS[] = {"none", "neutral_horde", "neutral_alliance", "horde", "alliance"};
        text += Acore::StringFormat(" roosts {} {} {} {}", SIGNS[static_cast<std::size_t>(state.roosts[0])],
                                    SIGNS[static_cast<std::size_t>(state.roosts[1])],
                                    SIGNS[static_cast<std::size_t>(state.roosts[2])],
                                    SIGNS[static_cast<std::size_t>(state.roosts[3])]);
    }
    if (state.graveyard)
        text += Acore::StringFormat(" graveyard {}", SideWord(state.graveyard));
    if (state.holdsBoth)
        text += Acore::StringFormat(" both held by {}", SideWord(state.holdsBoth));
    return text;
}
}  // namespace

void ObjectiveBoard::Update(std::uint32_t diff)
{
    _sinceRefresh += diff;
    if (_sinceRefresh < REFRESH_MS)
        return;
    _sinceRefresh = 0;
    PLAYERBOT_CHECK_WORLD_THREAD("ObjectiveBoard::Update");
    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_TOTAL, "objective board");
    auto next = std::make_shared<Board>();
    for (AreaRow const& row : AREAS)
        if (ObjectiveCatalog::Usable(row.area))
            (*next)[static_cast<std::size_t>(row.area)] = StateOf(row);
    _slot.Publish(std::move(next));
    if (pmo)
        pmo->finish();
}

std::shared_ptr<ObjectiveBoard::Board const> ObjectiveBoard::Current() { return _slot.Current(); }

std::optional<AreaState> ObjectiveBoard::See(PlayerbotAI* botAI, Area area)
{
    AreaMemory& memory = botAI->objectiveMemory.Of(area);
    if (botAI->GetBot()->GetZoneId() == RowOf(area).zone)
        if (std::shared_ptr<Board const> const board = Current())
            if (std::optional<AreaState> const& state = (*board)[static_cast<std::size_t>(area)])
            {
                memory.seen = state;
                memory.seenMs = std::max<std::uint32_t>(getMSTime(), 1);
            }
    return memory.seen;
}

std::optional<ObjectiveBoard::Reading> ObjectiveBoard::ReadPoint(Area area, std::size_t point)
{
    AreaRow const& row = RowOf(area);
    OutdoorPvP* const script = sOutdoorPvPMgr->GetOutdoorPvPToZoneId(row.zone);
    if (!script || point >= row.points.size())
        return std::nullopt;
    std::lock_guard<std::recursive_mutex> const lock(*script->GetScriptLock());
    for (auto const& [spawnId, capturePoint] : script->GetCapturePoints())
    {
        // Only the point's values and its spawn's data, never its game object: the script sets and clears that
        // pointer on the object's own map update (map chunks MC24)
        GameObjectData const* const spawn = capturePoint ? sObjectMgr->GetGameObjectData(spawnId) : nullptr;
        if (!spawn || spawn->id != row.points[point].entry)
            continue;
        return Reading{BarOf(capturePoint->GetSlider(), capturePoint->GetMaxValue()),
                       row.work == Work::Town ? TownOwnerOf(capturePoint->GetSlider(), capturePoint->GetMaxValue())
                                              : OwnerOf(capturePoint->GetSlider(), capturePoint->GetMinValue())};
    }
    return std::nullopt;
}

bool ObjectiveBoard::HandleCommand(ChatHandler* handler, char const* /*args*/)
{
    std::shared_ptr<Board const> const board = Current();
    for (AreaRow const& row : AREAS)
    {
        std::optional<AreaState> const state =
            board ? (*board)[static_cast<std::size_t>(row.area)] : std::optional<AreaState>();
        handler->PSendSysMessage("OBJECTIVE {}:{}", ObjectiveCatalog::Text(row.area),
                                 state ? StateText(row, *state) : std::string(" no running script"));
    }
    return true;
}
