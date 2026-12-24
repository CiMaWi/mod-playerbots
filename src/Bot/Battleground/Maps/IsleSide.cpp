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
#include "Vehicle.h"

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
// Before the workshop, and on the quay. Nobody drives a catapult: it only throws its driver over the wall
constexpr Point WORKSHOP_PARK = {772.6f, -856.0f};
constexpr Point DOCKS_PARK = {784.7f, -343.0f};
constexpr std::array<std::array<uint32, 5>, PVP_TEAMS_COUNT> WORKSHOP_ENGINES = {
    {{BG_IC_NPC_SIEGE_ENGINE_A, BG_IC_NPC_DEMOLISHER_1_A, BG_IC_NPC_DEMOLISHER_2_A, BG_IC_NPC_DEMOLISHER_3_A,
      BG_IC_NPC_DEMOLISHER_4_A},
     {BG_IC_NPC_SIEGE_ENGINE_H, BG_IC_NPC_DEMOLISHER_1_H, BG_IC_NPC_DEMOLISHER_2_H, BG_IC_NPC_DEMOLISHER_3_H,
      BG_IC_NPC_DEMOLISHER_4_H}}};
constexpr std::array<std::array<uint32, 2>, PVP_TEAMS_COUNT> DOCKS_ENGINES = {
    {{BG_IC_NPC_GLAIVE_THROWER_1_A, BG_IC_NPC_GLAIVE_THROWER_2_A},
     {BG_IC_NPC_GLAIVE_THROWER_1_H, BG_IC_NPC_GLAIVE_THROWER_2_H}}};
constexpr std::array<uint32, PVP_TEAMS_COUNT> BOSSES = {BG_IC_NPC_HIGH_COMMANDER_HALFORD_WYRMBANE,
                                                        BG_IC_NPC_OVERLORD_AGMAR};
constexpr std::array<std::array<uint32, 3>, PVP_TEAMS_COUNT> GATES = {
    {{BG_IC_GO_ALLIANCE_GATE_1, BG_IC_GO_ALLIANCE_GATE_2, BG_IC_GO_ALLIANCE_GATE_3},
     {BG_IC_GO_HORDE_GATE_1, BG_IC_GO_HORDE_GATE_2, BG_IC_GO_HORDE_GATE_3}}};

// Two groups of guns look at each side's front gate
constexpr std::array<std::array<Point, 2>, PVP_TEAMS_COUNT> WALLS = {
    {{Point{425.3f, -779.2f}, Point{423.6f, -886.4f}}, {Point{1140.1f, -686.0f}, Point{1140.9f, -839.2f}}}};

MapRules IsleRules()
{
    MapRules rules;
    rules.Company = 8;
    return rules;
}

class IsleSide : public BattlegroundSide
{
public:
    IsleSide() : BattlegroundSide(IsleRules()) {}

    bool HasOldPlay() const override { return false; }

    bool Watch(Battleground const& bg, uint32 nowMs) override
    {
        BattlegroundIC const& match = *bg.ToBattlegroundIC();
        bool isNew = false;
        for (uint8 number = 0; number < MAX_NODE_TYPES; ++number)
        {
            ICNodePoint const& node = match.GetICNodePoint(number);
            isNew |= _nodes[number].See(node.needChange ? TEAM_NEUTRAL : node.faction,
                                        node.needChange ? node.faction : TEAM_NEUTRAL, nowMs, node.timer);
        }

        return isNew;
    }

    Aim Read(Battleground& bg, TeamId team, SideState& state) const override
    {
        TeamId const other = Battleground::GetOtherTeamId(team);
        state.Home = STARTS[team];

        Isle::Field field;
        field.Engines = {NodeOf(NODE_TYPE_WORKSHOP, team), NodeOf(NODE_TYPE_DOCKS, team)};
        field.Engines[0].Park = WORKSHOP_PARK;
        field.Engines[0].Waiting = Waiting(bg, WORKSHOP_ENGINES[team], WORKSHOP_PARK);
        field.Engines[1].Park = DOCKS_PARK;
        field.Engines[1].Waiting = Waiting(bg, DOCKS_ENGINES[team], DOCKS_PARK);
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

        if (!field.TheirsIsOpen)
            _openSinceMs[team] = 0;
        else if (!_openSinceMs[team])
            _openSinceMs[team] = state.NowMs;
        else
            field.TheirsOpenForMs = state.NowMs - _openSinceMs[team];

        for (uint32 const number : GATES[team])
            field.OursIsOpen |= IsBroken(bg, number);

        field.Lead = LeadEngine(bg, team);
        field.Guns = GunsWanted(bg, team);
        field.TheirLead = LeadEngine(bg, other);
        state.Extra = Isle::Tasks(state, field, NumbersOf(_rules[team].Variant));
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
        return {{"bg_place_refinery", "refinery", NODES[NODE_TYPE_REFINERY]},
                {"bg_place_quarry", "quarry", NODES[NODE_TYPE_QUARRY]},
                {"bg_place_docks", "docks", NODES[NODE_TYPE_DOCKS]},
                {"bg_place_hangar", "hangar", NODES[NODE_TYPE_HANGAR]},
                {"bg_place_workshop", "workshop", NODES[NODE_TYPE_WORKSHOP]},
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

    static Isle::Rules NumbersOf(uint8 variant)
    {
        Isle::Rules rules;
        // Nearly everybody together at the first place with engines
        if (variant == 1)
        {
            rules.SecondHands = 3;
            rules.AirHands = 0;
        }
        else if (variant == 2)
        {
            rules.SecondHands = 6;
            rules.SecondFoes = 1.0f;
        }
        else if (variant == 3)
            rules.PlaceOnTheWay = false;
        else if (variant == 4)
            rules.Hunters = 0;

        return rules;
    }

    // One that was left on the way is lost for the plan
    static int Waiting(Battleground& bg, std::span<uint32 const> engines, Point const& park)
    {
        constexpr float stillThere = 80.0f;
        return static_cast<int>(std::count_if(
            engines.begin(), engines.end(),
            [&](uint32 number)
            {
                // GetBGCreature reports every engine that is not built yet as an error
                Creature const* const engine = bg.GetBgMap()->GetCreature(bg.BgCreatures[number]);
                return engine && engine->IsAlive() && engine->GetVehicleKit() &&
                       !engine->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE) && !engine->GetVehicleKit()->IsVehicleInUse() &&
                       Straight({engine->GetPositionX(), engine->GetPositionY()}, park) < stillThere;
            }));
    }

    static std::optional<Point> LeadEngine(Battleground& bg, TeamId team)
    {
        std::optional<Point> lead;
        auto const look = [&](std::span<uint32 const> engines)
        {
            for (uint32 const number : engines)
            {
                Creature const* const engine = bg.GetBgMap()->GetCreature(bg.BgCreatures[number]);
                if (!engine || !engine->IsAlive() || !engine->GetVehicleKit() ||
                    !engine->GetVehicleKit()->IsVehicleInUse())
                    continue;

                Point const at = {engine->GetPositionX(), engine->GetPositionY()};
                if (!lead || Straight(at, BEFORE_GATE[team]) < Straight(*lead, BEFORE_GATE[team]))
                    lead = at;
            }
        };
        look(WORKSHOP_ENGINES[team]);
        look(DOCKS_ENGINES[team]);
        return lead;
    }

    // Our guns nearest to an enemy engine with a driver before our gate: who stands there sees it
    static std::optional<Point> GunsWanted(Battleground& bg, TeamId team)
    {
        constexpr float beforeGate = 90.0f;
        TeamId const other = Battleground::GetOtherTeamId(team);
        auto const guns = [&](std::span<uint32 const> engines) -> std::optional<Point>
        {
            for (uint32 const number : engines)
            {
                Creature const* const engine = bg.GetBgMap()->GetCreature(bg.BgCreatures[number]);
                if (!engine || !engine->IsAlive() || !engine->GetVehicleKit() ||
                    !engine->GetVehicleKit()->IsVehicleInUse())
                    continue;

                Point const at = {engine->GetPositionX(), engine->GetPositionY()};
                if (Straight(at, BEFORE_GATE[other]) > beforeGate)
                    continue;

                bool const isFirst = Straight(at, WALLS[team][0]) < Straight(at, WALLS[team][1]);
                return WALLS[team][isFirst ? 0 : 1];
            }

            return std::nullopt;
        };
        std::optional<Point> const wall = guns(WORKSHOP_ENGINES[other]);
        return wall ? wall : guns(DOCKS_ENGINES[other]);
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
    mutable std::array<uint32, PVP_TEAMS_COUNT> _openSinceMs = {};  // by whose way in it is
};
}  // namespace

std::unique_ptr<MapSide> MakeIsleSide() { return std::make_unique<IsleSide>(); }
