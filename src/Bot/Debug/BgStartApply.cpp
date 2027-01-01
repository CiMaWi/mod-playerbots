/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BgStartApply.h"

#include <cmath>
#include <fstream>
#include <functional>

#include "BattlegroundAB.h"
#include "BattlegroundAV.h"
#include "BattlegroundEY.h"
#include "BattlegroundIC.h"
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
static_assert(BgStart::ALTERAC_NODES.size() == BG_AV_NODES_MAX);
static_assert(BgStart::ISLE_NODES.size() == MAX_NODE_TYPES);

constexpr std::array<uint32, BgStart::ISLE_GATES.size()> ISLE_GATE_OBJECTS = {
    BG_IC_GO_ALLIANCE_GATE_1, BG_IC_GO_ALLIANCE_GATE_2, BG_IC_GO_ALLIANCE_GATE_3,
    BG_IC_GO_HORDE_GATE_1,    BG_IC_GO_HORDE_GATE_2,    BG_IC_GO_HORDE_GATE_3};
// Turns a taken place with the next update, after the match has cleared its graveyard
constexpr Milliseconds TURNS_SOON = 1s;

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

// The match's own ways: somebody of the side clicks the banner, then its time is cut short
template <class Bg>
void TakeNodes(BgStart::State const& state, BgStart::Rosters const& rosters, Bg* bg, uint32 count,
               std::function<GameObject*(uint32)> const& banner)
{
    for (uint32 node = 0; node < count; ++node)
    {
        if (!state.NodeSide[node])
            continue;

        Player* const taker = Member(rosters, *state.NodeSide[node], 0);
        GameObject* const flag = banner(node);
        if (!taker || !flag)
            continue;

        bg->EventPlayerClickedOnFlag(taker, flag);
        uint32 const seconds = state.NodeSeconds[node];
        bg->SetCaptureTime(node, seconds ? Milliseconds(Seconds(seconds)) : TURNS_SOON);
    }
}

GameObject* AlteracBanner(BattlegroundAV* bg, uint32 node)
{
    constexpr uint32 hordeGraveyards = BG_AV_OBJECT_FLAG_H_FIRSTAID_STATION;
    constexpr uint32 hordeTowers =
        static_cast<uint32>(BG_AV_OBJECT_FLAG_H_ICEBLOOD_TOWER) - static_cast<uint32>(BG_AV_NODES_ICEBLOOD_TOWER);
    BG_AV_NodeInfo const& info = bg->GetAVNodeInfo(node);
    if (info.State != POINT_CONTROLLED)
        return nullptr;

    if (info.OwnerId == TEAM_NEUTRAL)
        return bg->GetBGObject(BG_AV_OBJECT_FLAG_N_SNOWFALL_GRAVE);

    return bg->GetBGObject(info.OwnerId == TEAM_ALLIANCE ? node : node + (info.Tower ? hordeTowers : hordeGraveyards));
}

void SetAlterac(BgStart::State const& state, BgStart::Rosters const& rosters, BattlegroundAV* bg)
{
    TakeNodes(state, rosters, bg, BG_AV_NODES_MAX, [bg](uint32 node) { return AlteracBanner(bg, node); });
}

void SetIsle(BgStart::State const& state, BgStart::Rosters const& rosters, BattlegroundIC* bg)
{
    for (size_t const gate : state.Gates)
    {
        if (GameObject* const object = bg->GetBGObject(ISLE_GATE_OBJECTS[gate]))
            object->SetDestructibleState(GO_DESTRUCTIBLE_DESTROYED, nullptr, true);
    }

    TakeNodes(state, rosters, bg, MAX_NODE_TYPES,
              [bg](uint32 node) { return bg->GetBGObject(bg->GetICNodePoint(node).gameobject_type); });
}

template <class Bg>
void SetReinforcements(BgStart::State const& state, Bg* bg)
{
    for (TeamId team : {TEAM_ALLIANCE, TEAM_HORDE})
    {
        if (state.Score[team])
            bg->SetReinforcements(team, *state.Score[team]);
    }
}

// A place whose time still runs has its seconds behind the side: "A 120"
std::string DescribeNode(char const* name, TeamId owner, uint32 leftMs = 0)
{
    if (owner == TEAM_NEUTRAL)
        return Acore::StringFormat("\"{}\":null", name);

    std::string const left = leftMs ? Acore::StringFormat(" {}", leftMs / IN_MILLISECONDS) : "";
    return Acore::StringFormat("\"{}\":\"{}{}\"", name, owner == TEAM_ALLIANCE ? "A" : "B", left);
}

void SendTo(Player* bot, BgStart::Place const& place)
{
    // The file's height is where to look for the ground
    float const ground = bot->GetMapHeight(place.X, place.Y, place.Z + GROUND_YARDS);
    float const z = std::abs(ground - place.Z) < GROUND_YARDS ? ground : place.Z;
    bot->TeleportTo(bot->GetMapId(), place.X, place.Y, z, place.O);
}

// Dies and releases as the client does (WorldSession::HandleRepopRequestOpcode), but the ghost goes to its place
void MakeGhosts(BgStart::State const& state, BgStart::Rosters const& rosters)
{
    for (BgStart::Place const& place : state.Places)
    {
        Player* const bot = Member(rosters, place.Side, place.Index);
        if (!place.Ghost || !bot || !bot->IsAlive())
            continue;

        bot->Kill(bot, bot);
        bot->KillPlayer();
        bot->BuildPlayerRepop();
        SendTo(bot, place);
    }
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
        if (Player* const bot = Member(rosters, place.Side, place.Index))
            SendTo(bot, place);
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

bool BgStart::CanBeSet(State const& state, Battleground* bg)
{
    if (state.Gates.empty())
        return true;

    GameObject const* const gate = bg->GetBGObject(ISLE_GATE_OBJECTS[state.Gates.front()]);
    return !gate || gate->GetDestructibleState() != GO_DESTRUCTIBLE_INTACT;
}

bool BgStart::HasSettled(State const& state, Battleground* bg)
{
    BattlegroundAV* const alterac = bg->ToBattlegroundAV();
    BattlegroundIC* const isle = bg->ToBattlegroundIC();
    for (uint32 node = 0; node < state.NodeSide.size(); ++node)
    {
        if (!state.NodeSide[node] || state.NodeSeconds[node])
            continue;

        if ((alterac && alterac->GetAVNodeInfo(node).State == POINT_ASSAULTED) ||
            (isle && isle->GetICNodePoint(node).needChange))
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
    else if (BattlegroundAV* const alterac = bg->ToBattlegroundAV())
        SetAlterac(state, rosters, alterac);
    else if (BattlegroundIC* const isle = bg->ToBattlegroundIC())
        SetIsle(state, rosters, isle);
}

void BgStart::Finish(State const& state, Rosters const& rosters, Battleground* bg)
{
    // Before the reinforcements: each death takes one of them
    MakeGhosts(state, rosters);

    if (BattlegroundAV* const alterac = bg->ToBattlegroundAV())
        SetReinforcements(state, alterac);
    else if (BattlegroundIC* const isle = bg->ToBattlegroundIC())
        SetReinforcements(state, isle);
}

std::string BgStart::Describe(Battleground* bg)
{
    std::string left = "null";
    std::string nodes;
    std::string carriers;
    std::string gates;
    std::array<int32, SIDE_COUNT> score = {static_cast<int32>(bg->GetTeamScore(TEAM_ALLIANCE)),
                                           static_cast<int32>(bg->GetTeamScore(TEAM_HORDE))};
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

    else if (BattlegroundAV* const alterac = bg->ToBattlegroundAV())
    {
        score = {alterac->GetReinforcements(TEAM_ALLIANCE), alterac->GetReinforcements(TEAM_HORDE)};
        for (uint32 node = 0; node < BG_AV_NODES_MAX; ++node)
        {
            BG_AV_NodeInfo const& info = alterac->GetAVNodeInfo(node);
            nodes += (node ? "," : "") +
                     DescribeNode(ALTERAC_NODES[node], info.OwnerId, info.State == POINT_ASSAULTED ? info.Timer : 0);
        }
    }
    else if (BattlegroundIC* const isle = bg->ToBattlegroundIC())
    {
        score = {static_cast<int32>(isle->GetReinforcements(TEAM_ALLIANCE)),
                 static_cast<int32>(isle->GetReinforcements(TEAM_HORDE))};
        for (uint32 node = 0; node < MAX_NODE_TYPES; ++node)
        {
            ICNodePoint const& point = isle->GetICNodePoint(node);
            nodes +=
                (node ? "," : "") + DescribeNode(ISLE_NODES[node], point.faction, point.needChange ? point.timer : 0);
        }

        for (size_t gate = 0; gate < ISLE_GATES.size(); ++gate)
        {
            GameObject const* const object = isle->GetBGObject(ISLE_GATE_OBJECTS[gate]);
            if (object && object->GetDestructibleState() == GO_DESTRUCTIBLE_DESTROYED)
                gates += Acore::StringFormat("{}\"{}\"", gates.empty() ? "" : ",", ISLE_GATES[gate]);
        }
    }

    return Acore::StringFormat("{{\"left\":{},\"score\":[{},{}],\"nodes\":{{{}}},\"carriers\":[{}],\"gates\":[{}]}}",
                               left, score[0], score[1], nodes, carriers, gates);
}
