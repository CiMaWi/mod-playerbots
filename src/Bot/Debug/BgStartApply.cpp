/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BgStartApply.h"

#include <cmath>
#include <fstream>

#include "BattlegroundAB.h"
#include "BattlegroundEY.h"
#include "BattlegroundWS.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PvpTestRecord.h"
#include "StringFormat.h"
#include "WorldStateDefines.h"

namespace
{
constexpr float LANDED_YARDS = 15.0f;
constexpr float GROUND_YARDS = 12.0f;

static_assert(BgStart::ARATHI_NODES.size() == BG_AB_DYNAMIC_NODES_COUNT);
static_assert(BgStart::EYE_NODES.size() == EY_POINTS_MAX);

Player* Member(BgStart::Rosters const& rosters, size_t side, size_t index)
{
    return index < rosters[side].size() ? ObjectAccessor::FindPlayer(rosters[side][index]) : nullptr;
}

// The three maps' AddPoints is not one of Battleground
template <class Bg>
void SetScore(BgStart::State const& state, Bg* bg, uint32 allianceField, uint32 hordeField)
{
    for (TeamId team : {TEAM_ALLIANCE, TEAM_HORDE})
    {
        if (!state.Score[team])
            continue;

        bg->AddPoints(team, *state.Score[team] - bg->GetTeamScore(team));
        bg->UpdateWorldState(team == TEAM_ALLIANCE ? allianceField : hordeField, bg->GetTeamScore(team));
    }
}

void GiveFlag(Battleground* bg, Player* carrier, uint32 flagObject, TeamId flagSide)
{
    GameObject* const flag = bg->GetBGObject(flagObject);
    if (!carrier || !flag)
        return;

    carrier->RemoveAurasByType(SPELL_AURA_MOUNTED);
    bg->EventPlayerClickedOnFlag(carrier, flag);
    // It refuses a bot that is not of the side's own faction
    if (bg->GetFlagPickerGUID(flagSide) != carrier->GetGUID())
        LOG_ERROR("playerbots", "PVPTEST state: {} did not get the flag it is to carry", carrier->GetName());
}

void SetWarsong(BgStart::State const& state, BgStart::Rosters const& rosters, BattlegroundWS* bg)
{
    if (state.LeftSeconds)
        bg->SetTimeLeft(Seconds(*state.LeftSeconds));

    SetScore(state, bg, WORLD_STATE_BATTLEGROUND_WS_FLAG_CAPTURES_ALLIANCE,
             WORLD_STATE_BATTLEGROUND_WS_FLAG_CAPTURES_HORDE);
    if (state.Carrier[TEAM_ALLIANCE])
        GiveFlag(bg, Member(rosters, TEAM_ALLIANCE, *state.Carrier[TEAM_ALLIANCE]), BG_WS_OBJECT_H_FLAG, TEAM_HORDE);

    if (state.Carrier[TEAM_HORDE])
        GiveFlag(bg, Member(rosters, TEAM_HORDE, *state.Carrier[TEAM_HORDE]), BG_WS_OBJECT_A_FLAG, TEAM_ALLIANCE);
}

void SetArathi(BgStart::State const& state, BattlegroundAB* bg)
{
    SetScore(state, bg, WORLD_STATE_BATTLEGROUND_AB_RESOURCES_ALLIANCE, WORLD_STATE_BATTLEGROUND_AB_RESOURCES_HORDE);
    for (uint8 node = 0; node < BG_AB_DYNAMIC_NODES_COUNT; ++node)
    {
        if (state.NodeSide[node] && bg->GetCapturePointInfo(node)._state == BG_AB_NODE_STATE_NEUTRAL)
            bg->OccupyNode(node, static_cast<TeamId>(*state.NodeSide[node]));
    }
}

void SetEye(BgStart::State const& state, BgStart::Rosters const& rosters, BattlegroundEY* bg)
{
    SetScore(state, bg, WORLD_STATE_BATTLEGROUND_EY_ALLIANCE_RESOURCES, WORLD_STATE_BATTLEGROUND_EY_HORDE_RESOURCES);
    for (uint32 point = 0; point < EY_POINTS_MAX; ++point)
    {
        if (state.NodeSide[point] && bg->GetCapturePointInfo(point).IsUncontrolled())
            bg->OccupyPoint(point, static_cast<TeamId>(*state.NodeSide[point]));
    }

    for (TeamId team : {TEAM_ALLIANCE, TEAM_HORDE})
    {
        if (state.Carrier[team])
            GiveFlag(bg, Member(rosters, team, *state.Carrier[team]), BG_EY_OBJECT_FLAG_NETHERSTORM, TEAM_NEUTRAL);
    }
}

std::string DescribeNode(char const* name, TeamId owner)
{
    char const* const side = owner == TEAM_NEUTRAL ? "null" : (owner == TEAM_ALLIANCE ? "\"A\"" : "\"B\"");
    return Acore::StringFormat("\"{}\":{}", name, side);
}
}  // namespace

bool BgStart::Load(std::string const& name, State& state, std::string& error)
{
    if (!IsName(name))
    {
        error = Acore::StringFormat("'{}' is no state name (a-z, 0-9, -)", name);
        return false;
    }

    std::string const file = PvpTestRecordWriter::Directory() + "states/" + name + ".txt";
    std::ifstream in(file);
    if (!in)
    {
        error = Acore::StringFormat("no state file {}", file);
        return false;
    }

    state = Parse(in);
    if (state.Faults.empty())
        return true;

    error = Acore::StringFormat("{}: {}", file, state.Faults.front());
    return false;
}

void BgStart::SendBots(State const& state, Rosters const& rosters)
{
    for (Place const& place : state.Places)
    {
        Player* const bot = Member(rosters, place.Side, place.Index);
        if (!bot)
            continue;

        // The file's height is where to look for the ground
        float const ground = bot->GetMapHeight(place.X, place.Y, place.Z + GROUND_YARDS);
        float const z = std::abs(ground - place.Z) < GROUND_YARDS ? ground : place.Z;
        bot->TeleportTo(bot->GetMapId(), place.X, place.Y, z, place.O);
    }
}

bool BgStart::HaveLanded(State const& state, Rosters const& rosters)
{
    for (Place const& place : state.Places)
    {
        Player* const bot = Member(rosters, place.Side, place.Index);
        if (bot && (bot->IsBeingTeleported() || bot->GetExactDist2d(place.X, place.Y) > LANDED_YARDS))
            return false;
    }

    return true;
}

void BgStart::SetMatch(State const& state, Rosters const& rosters, Battleground* bg)
{
    if (BattlegroundWS* const warsong = bg->ToBattlegroundWS())
        SetWarsong(state, rosters, warsong);
    else if (BattlegroundAB* const arathi = bg->ToBattlegroundAB())
        SetArathi(state, arathi);
    else if (BattlegroundEY* const eye = bg->ToBattlegroundEY())
        SetEye(state, rosters, eye);
}

std::string BgStart::Describe(Battleground* bg)
{
    std::string left = "null";
    std::string nodes;
    std::string carriers;
    if (BattlegroundWS* const warsong = bg->ToBattlegroundWS())
    {
        left = std::to_string(BG_WS_TOTAL_GAME_TIME - warsong->GetStartTime());
        // Whoever has the alliance's flag comes first
        for (TeamId team : {TEAM_ALLIANCE, TEAM_HORDE})
            carriers += Acore::StringFormat("{}{}", team == TEAM_ALLIANCE ? "" : ",",
                                            warsong->GetFlagPickerGUID(team).GetCounter());
    }
    else if (BattlegroundAB* const arathi = bg->ToBattlegroundAB())
    {
        for (uint8 node = 0; node < BG_AB_DYNAMIC_NODES_COUNT; ++node)
            nodes +=
                (node ? "," : "") + DescribeNode(ARATHI_NODES[node], arathi->GetCapturePointInfo(node)._ownerTeamId);
    }
    else if (BattlegroundEY* const eye = bg->ToBattlegroundEY())
    {
        carriers = std::to_string(eye->GetFlagPickerGUID().GetCounter());
        for (uint32 point = 0; point < EY_POINTS_MAX; ++point)
            nodes += (point ? "," : "") + DescribeNode(EYE_NODES[point], eye->GetCapturePointInfo(point)._ownerTeamId);
    }

    return Acore::StringFormat("{{\"left\":{},\"score\":[{},{}],\"nodes\":{{{}}},\"carriers\":[{}]}}", left,
                               bg->GetTeamScore(TEAM_ALLIANCE), bg->GetTeamScore(TEAM_HORDE), nodes, carriers);
}
