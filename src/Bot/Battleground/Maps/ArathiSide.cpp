/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BattlegroundAB.h"
#include "MapSide.h"
#include "MatchWatch.h"

namespace
{
using namespace BgSide;

static_assert(NO_TEAM == TEAM_NEUTRAL && TEAMS == PVP_TEAMS_COUNT);

constexpr std::array<Point, PVP_TEAMS_COUNT> STARTS = {Point{1285.0f, 1281.0f}, Point{708.0f, 708.0f}};
// Points a second from 0 to 5 places
constexpr std::array<float, BG_AB_DYNAMIC_NODES_COUNT + 1> INCOME = {0.0f,         10.0f / 12.0f, 10.0f / 9.0f,
                                                                     10.0f / 6.0f, 10.0f / 3.0f,  30.0f};

MapRules ArathiRules()
{
    MapRules rules;
    rules.AssaultSeconds = std::chrono::duration<float>(BG_AB_FLAG_CAPTURING_TIME).count();
    // Tuned against the old play: many groups that go on attacking win, help for places under assault comes too late
    rules.GoesOn = true;
    rules.Groups = 3;
    rules.QuietGuards = 1;
    rules.Reliefs = 0;
    rules.RideOn = 1;
    rules.Yields = 1;
    return rules;
}

BgSide::Team HolderOf(uint8 state)
{
    return state == BG_AB_NODE_STATE_ALLY_OCCUPIED    ? TEAM_ALLIANCE
           : state == BG_AB_NODE_STATE_HORDE_OCCUPIED ? TEAM_HORDE
                                                      : TEAM_NEUTRAL;
}

BgSide::Team AssaultOf(uint8 state)
{
    return state == BG_AB_NODE_STATE_ALLY_CONTESTED    ? TEAM_ALLIANCE
           : state == BG_AB_NODE_STATE_HORDE_CONTESTED ? TEAM_HORDE
                                                       : TEAM_NEUTRAL;
}

class ArathiSide : public BattlegroundSide
{
public:
    ArathiSide() : BattlegroundSide(ArathiRules()) {}

    bool Watch(Battleground const& bg, uint32 nowMs) override
    {
        BattlegroundAB const& match = *bg.ToBattlegroundAB();
        bool isNew = false;
        for (uint32 node = 0; node < BG_AB_DYNAMIC_NODES_COUNT; ++node)
        {
            uint8 const state = match.GetCapturePointInfo(node)._state;
            isNew |= _places[node].See(HolderOf(state), AssaultOf(state), nowMs,
                                       static_cast<uint32>(Milliseconds(BG_AB_FLAG_CAPTURING_TIME).count()));
        }
        return isNew;
    }

    Aim Read(Battleground& bg, TeamId team, SideState& state) const override
    {
        state.Home = STARTS[team];
        size_t held = 0;
        for (uint32 node = 0; node < BG_AB_DYNAMIC_NODES_COUNT; ++node)
        {
            Place place;
            place.Id = static_cast<PlaceId>(node);
            place.At = {BG_AB_NodePositions[node][0], BG_AB_NodePositions[node][1]};
            place.Owner = SideOf(_places[node].Owner(), team);
            place.Assault = SideOf(_places[node].Assault(), team);
            place.TurnsAtMs = _places[node].TurnsAtMs();
            held += place.Owner == Side::Us && place.Assault == Side::Nobody;
            state.Places.push_back(place);
        }
        return AimForPlaces(static_cast<float>(bg.GetTeamScore(team)),
                            static_cast<float>(bg.GetTeamScore(Battleground::GetOtherTeamId(team))),
                            static_cast<float>(BG_AB_MAX_TEAM_SCORE), INCOME, held);
    }

    std::vector<Landmark> Landmarks(TeamId /*team*/) const override
    {
        std::vector<Landmark> marks = {{"bg_place_stables", "stables", {}},
                                       {"bg_place_blacksmith", "blacksmith", {}},
                                       {"bg_place_farm", "farm", {}},
                                       {"bg_place_lumber_mill", "lumber mill", {}},
                                       {"bg_place_gold_mine", "mine", {}}};
        for (size_t node = 0; node < marks.size(); ++node)
            marks[node].At = {BG_AB_NodePositions[node][0], BG_AB_NodePositions[node][1]};

        return marks;
    }

private:
    std::array<PlaceWatch, BG_AB_DYNAMIC_NODES_COUNT> _places;
};
}  // namespace

std::unique_ptr<MapSide> MakeArathiSide() { return std::make_unique<ArathiSide>(); }
