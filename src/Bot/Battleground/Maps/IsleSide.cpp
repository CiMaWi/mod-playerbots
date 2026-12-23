/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BattlegroundIC.h"
#include "Creature.h"
#include "GameObject.h"
#include "IsleRules.h"
#include "MapSide.h"
#include "MatchWatch.h"

namespace
{
using namespace BgSide;

static_assert(NO_TEAM == TEAM_NEUTRAL && TEAMS == PVP_TEAMS_COUNT);
static_assert(Isle::NODES == MAX_NODE_TYPES);

constexpr std::array<Point, PVP_TEAMS_COUNT> STARTS = {Point{351.0f, -834.0f}, Point{1220.0f, -764.0f}};
// Where our engines and their company stand before the other side's front gate
constexpr std::array<Point, PVP_TEAMS_COUNT> BEFORE_GATE = {Point{1091.3f, -763.6f}, Point{478.3f, -830.2f}};
// In the order of ICNodePointType
constexpr std::array<Point, MAX_NODE_TYPES> NODES = {
    Point{1269.5f, -400.8f}, Point{251.0f, -1159.3f}, Point{726.4f, -360.2f}, Point{807.8f, -1000.1f},
    Point{776.2f, -804.3f},  Point{299.2f, -784.6f},  Point{1284.8f, -705.7f}};
constexpr std::array<ICNodePointType, PVP_TEAMS_COUNT> KEEPS = {NODE_TYPE_GRAVEYARD_A, NODE_TYPE_GRAVEYARD_H};
constexpr std::array<ICNodePointType, PVP_TEAMS_COUNT> SUPPLIES = {NODE_TYPE_QUARRY, NODE_TYPE_REFINERY};
constexpr std::array<uint32, PVP_TEAMS_COUNT> BOSSES = {BG_IC_NPC_HIGH_COMMANDER_HALFORD_WYRMBANE,
                                                        BG_IC_NPC_OVERLORD_AGMAR};
constexpr std::array<std::array<uint32, 3>, PVP_TEAMS_COUNT> GATES = {
    {{BG_IC_GO_ALLIANCE_GATE_1, BG_IC_GO_ALLIANCE_GATE_2, BG_IC_GO_ALLIANCE_GATE_3},
     {BG_IC_GO_HORDE_GATE_1, BG_IC_GO_HORDE_GATE_2, BG_IC_GO_HORDE_GATE_3}}};

class IsleSide : public MapSide
{
public:
    IsleSide() : MapSide(MapRules()) {}

    bool Watch(Battleground const& bg, uint32 nowMs) override
    {
        BattlegroundIC const& match = *bg.ToBattlegroundIC();
        bool isNew = false;
        for (uint8 number = 0; number < MAX_NODE_TYPES; ++number)
        {
            ICNodePoint const& node = match.GetICNodePoint(number);
            isNew |= _nodes[number].See(node.needChange ? TEAM_NEUTRAL : node.faction,
                                        node.needChange ? node.faction : TEAM_NEUTRAL, nowMs, BANNER_STATE_CHANGE_TIME);
        }

        return isNew;
    }

    Aim Read(Battleground& bg, TeamId team, SideState& state) const override
    {
        TeamId const other = Battleground::GetOtherTeamId(team);
        state.Home = STARTS[team];

        Isle::Field field;
        field.Engines = {NodeOf(NODE_TYPE_WORKSHOP, team), NodeOf(NODE_TYPE_DOCKS, team)};
        field.Supply = NodeOf(SUPPLIES[team], team);
        field.Air = NodeOf(NODE_TYPE_HANGAR, team);
        for (uint8 number = 0; number < MAX_NODE_TYPES; ++number)
        {
            Isle::Node const node = NodeOf(static_cast<ICNodePointType>(number), team);
            state.Named.push_back({.Id = node.Id, .At = node.At, .Owner = node.Owner, .Assault = node.Assault});
        }

        field.OurKeep = NodeOf(KEEPS[team], team);
        field.TheirKeep = NodeOf(KEEPS[other], team);
        field.OurBoss = BossOf(bg, team);
        field.TheirBoss = BossOf(bg, other);
        field.BeforeTheirGate = BEFORE_GATE[team];
        for (uint32 const number : GATES[other])
            field.TheirsIsOpen |= IsBroken(bg, number);

        constexpr int attack = 3;
        for (uint32 const number : GATES[team])
        {
            field.OursIsOpen |= IsBroken(bg, number);
            if (GameObject const* const gate = bg.GetBGObject(number))
                field.OursIsPressed |= state.Enemies({gate->GetPositionX(), gate->GetPositionY()}).Number >= attack;
        }

        state.Extra = Isle::Tasks(state, field);
        return {};
    }

    MapRules Decide(TeamId team, Aim const& aim, SideState& state) override
    {
        MapRules rules = MapSide::Decide(team, aim, state);
        rules.Middle = NODES[NODE_TYPE_WORKSHOP];
        return rules;
    }

    std::vector<Landmark> Landmarks(TeamId team) const override
    {
        bool const isAlliance = team == TEAM_ALLIANCE;
        return {{"bg_place_refinery", "the refinery", NODES[NODE_TYPE_REFINERY]},
                {"bg_place_quarry", "the quarry", NODES[NODE_TYPE_QUARRY]},
                {"bg_place_docks", "the docks", NODES[NODE_TYPE_DOCKS]},
                {"bg_place_hangar", "the hangar", NODES[NODE_TYPE_HANGAR]},
                {"bg_place_workshop", "the workshop", NODES[NODE_TYPE_WORKSHOP]},
                {isAlliance ? "bg_place_our_keep" : "bg_place_their_keep", isAlliance ? "our keep" : "their keep",
                 NODES[NODE_TYPE_GRAVEYARD_A]},
                {isAlliance ? "bg_place_their_keep" : "bg_place_our_keep", isAlliance ? "their keep" : "our keep",
                 NODES[NODE_TYPE_GRAVEYARD_H]}};
    }

private:
    Isle::Node NodeOf(ICNodePointType number, TeamId team) const
    {
        PlaceWatch const& watch = _nodes[number];
        Isle::Node node;
        node.Id = static_cast<PlaceId>(number);
        node.At = NODES[number];
        node.Owner = SideOf(watch.Owner(), team);
        node.Assault = SideOf(watch.Assault(), team);
        node.TurnsAtMs = watch.TurnsAtMs();
        return node;
    }

    // The map shows every player which gates are down
    static bool IsBroken(Battleground& bg, uint32 number)
    {
        GameObject const* const gate = bg.GetBGObject(number);
        return gate && gate->GetDestructibleState() == GO_DESTRUCTIBLE_DESTROYED;
    }

    static std::optional<Point> BossOf(Battleground& bg, TeamId team)
    {
        Creature const* const boss = bg.GetBGCreature(BOSSES[team]);
        if (!boss || !boss->IsAlive())
            return std::nullopt;

        Position const& at = boss->GetHomePosition();
        return Point{at.GetPositionX(), at.GetPositionY()};
    }

    std::array<PlaceWatch, MAX_NODE_TYPES> _nodes;
};
}  // namespace

std::unique_ptr<MapSide> MakeIsleSide() { return std::make_unique<IsleSide>(); }
