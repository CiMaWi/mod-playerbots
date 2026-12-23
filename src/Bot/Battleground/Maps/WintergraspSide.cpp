/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "WintergraspSide.h"

#include <unordered_map>

#include "MapSide.h"
#include "ObjectAccessor.h"
#include "WintergraspWays.h"
#include "WorldStatePackets.h"

namespace
{
using namespace BgSide;

constexpr std::array<uint32, Wintergrasp::WORKSHOPS> WORKSHOP_STATES = {
    WORLD_STATE_BATTLEFIELD_WG_WORKSHOP_NE, WORLD_STATE_BATTLEFIELD_WG_WORKSHOP_NW,
    WORLD_STATE_BATTLEFIELD_WG_WORKSHOP_SE, WORLD_STATE_BATTLEFIELD_WG_WORKSHOP_SW};
constexpr std::array<Wintergrasp::Workshop, Wintergrasp::WORKSHOPS> WORKSHOPS = {
    {{{4949.3f, 2432.6f}, {4940.0f, 2389.0f}, Side::Nobody},
     {{4948.5f, 3342.3f}, {4965.0f, 3383.0f}, Side::Nobody},
     {{4398.1f, 2356.5f}, {4358.0f, 2358.0f}, Side::Nobody},
     {{4390.8f, 3304.1f}, {4354.0f, 3313.0f}, Side::Nobody}}};
constexpr Point KEEP_BUILDER = {5392.0f, 2708.0f};
constexpr std::array<Point, PVP_TEAMS_COUNT> STARTS = {{{5101.3f, 2186.6f}, {5025.9f, 3674.6f}}};

constexpr WintergraspBuildingSpawnData const& Building(uint32 entry)
{
    return *std::ranges::find(WGGameObjectBuilding, entry, &WintergraspBuildingSpawnData::entry);
}

Point PointOf(WintergraspBuildingSpawnData const& building) { return {building.x, building.y}; }

// The values of the map's signs: three for nobody, three for the Horde, three for the Alliance, whole, damaged and
// destroyed
bool IsDestroyed(int32 value) { return value && value % 3 == 0; }

bool IsDamaged(int32 value) { return value % 3 == 2; }

TeamId OwnerOf(int32 value)
{
    if (value >= BATTLEFIELD_WG_OBJECTSTATE_ALLIANCE_INTACT)
        return TEAM_ALLIANCE;

    return value >= BATTLEFIELD_WG_OBJECTSTATE_HORDE_INTACT ? TEAM_HORDE : TEAM_NEUTRAL;
}

class WintergraspSide : public MapSide
{
public:
    explicit WintergraspSide(Battlefield& war) : MapSide(MapRules()), _war(war) {}

    bool Watch(SideMatch const& /*match*/, uint32 /*nowMs*/) override
    {
        WorldPackets::WorldState::InitWorldStates signs;
        _war.FillInitialWorldStates(signs);
        for (auto const& sign : signs.Worldstates)
            _signs[sign.VariableID] = sign.Value;

        std::vector<int32> now;
        for (uint32 const state : WORKSHOP_STATES)
            now.push_back(OwnerOf(_signs[state]));

        for (WintergraspBuildingSpawnData const& building : WGGameObjectBuilding)
            now.push_back(IsDestroyed(_signs[building.WorldState]));

        bool const isNew = now != _shown;
        _shown = std::move(now);
        return isNew;
    }

    Aim Read(SideMatch const& match, TeamId team, SideState& state) const override
    {
        Wintergrasp::Field field;
        field.Attack = _war.GetAttackerTeam() == team;
        state.Home = field.Attack ? STARTS[team] : Wintergrasp::FORTRESS;
        field.KeepBuilder = KEEP_BUILDER;
        field.Relic = Wintergrasp::RELIC_AT;
        field.Workshops = WORKSHOPS;
        for (int number = 0; number < Wintergrasp::WORKSHOPS; ++number)
            field.Workshops[number].Owner = SideOf(OwnerOf(Sign(WORKSHOP_STATES[number])), team);

        for (int number = 0; number < Wintergrasp::LINES; ++number)
            field.Lines[number] = LineOf(number);

        for (int number = 0; number < Wintergrasp::TOWERS; ++number)
        {
            WintergraspBuildingSpawnData const& tower = Building(Wintergrasp::TOWER_OBJECTS[number]);
            int32 const sign = Sign(tower.WorldState);
            field.Towers[number] = {PointOf(tower), IsDestroyed(sign), IsDamaged(sign)};
        }

        field.EnginesLeft = Sign(MaxVehNumWorldState[team]) - Sign(VehNumWorldState[team]);
        LookAtPlayers(match, team, state, field);
        state.Extra = Wintergrasp::Tasks(state, field, _musters[team]);
        for (int number = 0; number < Wintergrasp::WORKSHOPS; ++number)
            state.Named.push_back({static_cast<PlaceId>(number), WORKSHOPS[number].At, field.Workshops[number].Owner});

        return {};
    }

    std::vector<Landmark> Landmarks(TeamId /*team*/) const override
    {
        return {{"wg_place_ne_workshop", "north-east workshop", WORKSHOPS[0].At},
                {"wg_place_nw_workshop", "north-west workshop", WORKSHOPS[1].At},
                {"wg_place_se_workshop", "south-east workshop", WORKSHOPS[2].At},
                {"wg_place_sw_workshop", "south-west workshop", WORKSHOPS[3].At},
                {"wg_place_front_gate", "front gate", PointOf(Building(Wintergrasp::LINE_OBJECTS[0]))},
                {"wg_place_fortress", "fortress", Wintergrasp::FORTRESS},
                {"bg_place_relic", "relic", Wintergrasp::RELIC_AT}};
    }

private:
    int32 Sign(uint32 state) const
    {
        auto const it = _signs.find(static_cast<int32>(state));
        return it == _signs.end() ? 0 : it->second;
    }

    // The attackers come from the west, along the fortress's middle
    Wintergrasp::Line LineOf(int number) const
    {
        constexpr float enginesStand = 62.0f;  // the shots reach 70
        constexpr float defendersWait = 25.0f;
        constexpr std::array<Point, Wintergrasp::LINES> guns = {{{5148.2f, 2820.5f}, {5264.6f, 2820.0f}, {}}};
        WintergraspBuildingSpawnData const& building = Building(Wintergrasp::LINE_OBJECTS[number]);
        Wintergrasp::Line line;
        line.At = PointOf(building);
        line.Before = {line.At.X - enginesStand, line.At.Y};
        // On the ridge before the fortress, which every way to its gate passes; later before the gate that is broken
        line.Muster = number ? LineOf(0).Before : Wintergrasp::WAY_STOPS[Wintergrasp::RIDGE].At;
        line.Behind = {line.At.X + defendersWait, line.At.Y};
        line.Guns = guns[number];
        line.GunsLeft = number + 1 < Wintergrasp::LINES ? 2 : 0;
        line.Broken = IsDestroyed(Sign(building.WorldState));
        return line;
    }

    // Ranks and engines show on whoever stands near enough
    static void LookAtPlayers(SideMatch const& match, TeamId team, SideState& state, Wintergrasp::Field& field)
    {
        constexpr float sight = 150.0f;
        std::unordered_map<MemberId, bool> builds;
        for (Player const* const player : match.Players())
        {
            bool const isOurs = player->GetTeamId() == team;
            if (isOurs)
                builds[player->GetGUID().GetCounter()] =
                    player->HasAura(SPELL_CORPORAL) || player->HasAura(SPELL_LIEUTENANT);

            Unit const* const engine = player->GetVehicleBase();
            if (!Wintergrasp::IsEngine(engine) || Wintergrasp::DriverOf(engine) != player)
                continue;

            Point const at = {engine->GetPositionX(), engine->GetPositionY()};
            if (isOurs && (!field.Lead || Straight(at, field.Relic) < Straight(*field.Lead, field.Relic)))
                field.Lead = at;
            else if (!isOurs && std::ranges::any_of(state.Members, [&](Member const& member)
                                                    { return member.Alive && Straight(member.At, at) < sight; }))
                field.TheirEngines.push_back(at);
        }

        for (Member& member : state.Members)
            if (builds[member.Id])
                member.Abilities |= ABILITY_BUILDS;
    }

    Battlefield& _war;
    mutable std::array<Wintergrasp::Muster, PVP_TEAMS_COUNT> _musters;
    std::unordered_map<int32, int32> _signs;
    std::vector<int32> _shown;
};
}  // namespace

std::unique_ptr<MapSide> MakeWintergraspSide(Battlefield& war) { return std::make_unique<WintergraspSide>(war); }
