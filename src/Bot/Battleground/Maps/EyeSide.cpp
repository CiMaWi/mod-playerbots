/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>

#include "BattlegroundEY.h"
#include "GameObject.h"
#include "MapSide.h"
#include "MatchWatch.h"
#include "ObjectAccessor.h"
#include "Player.h"

namespace
{
using namespace BgSide;

static_assert(NO_TEAM == TEAM_NEUTRAL && TEAMS == PVP_TEAMS_COUNT);

// Where the bridges from the starting platforms reach the field
constexpr std::array<Point, PVP_TEAMS_COUNT> STARTS = {Point{2452.253f, 1602.356f}, Point{1885.529f, 1532.157f}};
constexpr Point STAND = {2174.782f, 1569.055f};
// Where a flag is brought in, in the order of BG_EY_Points
constexpr std::array<Point, EY_POINTS_MAX> TOWERS = {Point{2044.173f, 1727.503f}, Point{2048.277f, 1395.093f},
                                                     Point{2286.245f, 1404.683f}, Point{2284.720f, 1728.457f}};
// Points a second from 0 to 4 towers (BG_EY_TickPoints every two seconds)
constexpr std::array<float, EY_POINTS_MAX + 1> INCOME = {0.0f, 0.5f, 1.0f, 2.5f, 5.0f};
// A flag a minute is worth as much as a tower or two
constexpr float FLAGS_COUNT = 1.6f;
// In the opening the group for a third tower takes the road past the northern ones: the other leads through the middle,
// where it is drawn into the fight for the flag and arrives late
constexpr float NORTH_FIRST = 1.1f;
// A tower is worth this much of a detour for each enemy known there less than at another
constexpr float YARDS_PER_FOE = 60.0f;

MapRules EyeRules()
{
    MapRules rules;
    rules.Middle = STAND;
    rules.AssaultSeconds = 0.0f;  // heads turn a tower
    rules.PlacesForFlag = 2;
    rules.MiddleHands = 5;
    rules.QuietGuards = 1;
    rules.Reliefs = 0;
    rules.Yields = 2;
    rules.GoesOn = true;
    rules.Groups = 3;
    rules.RideOn = 1;
    return rules;
}

class EyeSide : public BattlegroundSide
{
public:
    EyeSide() : BattlegroundSide(EyeRules()) {}

    bool Watch(Battleground const& bg, uint32 nowMs) override
    {
        BattlegroundEY const& match = *bg.ToBattlegroundEY();
        bool isNew = _flag.See(match.GetFlagState(), nowMs);
        for (uint32 tower = 0; tower < EY_POINTS_MAX; ++tower)
            isNew |= _towers[tower].See(match.GetCapturePointInfo(tower)._ownerTeamId, NO_TEAM, nowMs, 0);
        return isNew;
    }

    Aim Read(Battleground& bg, TeamId team, SideState& state) const override
    {
        BattlegroundEY const& match = *bg.ToBattlegroundEY();
        state.Home = STARTS[team];
        size_t held = 0;
        for (uint32 tower = 0; tower < EY_POINTS_MAX; ++tower)
        {
            Place place;
            place.Id = static_cast<PlaceId>(tower);
            place.At = TOWERS[tower];
            place.Owner = SideOf(_towers[tower].Owner(), team);
            held += place.Owner == Side::Us;
            state.Places.push_back(place);
        }
        state.Flags.push_back(ReadFlag(match, team));
        return AimForPlaces(static_cast<float>(bg.GetTeamScore(team)),
                            static_cast<float>(bg.GetTeamScore(Battleground::GetOtherTeamId(team))),
                            static_cast<float>(BG_EY_MAX_TEAM_SCORE), INCOME, held, FLAGS_COUNT);
    }

    MapRules Decide(TeamId team, Aim const& /*aim*/, SideState& state) override
    {
        Flag& flag = state.Flags.front();
        if (flag.CarriedBy == Side::Us)
            flag.CarryTo = SafestTower(state, flag.At);
        if (_rules[team].Variant == 1 &&
            std::ranges::all_of(state.Places, [](Place const& place) { return place.Owner == Side::Nobody; }))
            for (PlaceId const tower : {POINT_FEL_REAVER, POINT_MAGE_TOWER})
                state.Places[tower].Worth = NORTH_FIRST;
        return _rules[team];
    }

    std::vector<Landmark> Landmarks(TeamId /*team*/) const override
    {
        return {{"bg_place_fel_reaver", "Fel Reaver", TOWERS[POINT_FEL_REAVER]},
                {"bg_place_blood_elf", "Blood Elf", TOWERS[POINT_BLOOD_ELF]},
                {"bg_place_draenei_ruins", "Draenei Ruins", TOWERS[POINT_DRAENEI_RUINS]},
                {"bg_place_mage_tower", "Mage Tower", TOWERS[POINT_MAGE_TOWER]},
                {"bg_place_middle", "middle", STAND}};
    }

private:
    // A held tower, near and with few enemies known at it; without one the way home until there is
    static Point SafestTower(SideState const& state, Point const& carrier)
    {
        Point best = state.Home;
        float least = std::numeric_limits<float>::max();
        for (Place const& place : state.Places)
        {
            if (place.Owner != Side::Us)
                continue;
            float const cost = Straight(carrier, place.At) + YARDS_PER_FOE * state.Enemies(place.At).Number;
            if (cost < least)
            {
                least = cost;
                best = place.At;
            }
        }
        return best;
    }

    Flag ReadFlag(BattlegroundEY const& match, TeamId team) const
    {
        Flag flag;
        flag.At = STAND;
        switch (match.GetFlagState())
        {
            case BG_EY_FLAG_STATE_ON_BASE:
                flag.State = FlagState::Home;
                break;
            case BG_EY_FLAG_STATE_ON_PLAYER:
                flag.State = FlagState::Away;  // unless its carrier is found
                if (Player const* carrier = ObjectAccessor::GetPlayer(match.FindBgMap(), match.GetFlagPickerGUID()))
                {
                    flag.State = FlagState::Carried;
                    flag.CarriedBy = SideOf(carrier->GetBgTeamId(), team);
                    flag.At = {carrier->GetPositionX(), carrier->GetPositionY()};
                    if (flag.CarriedBy == Side::Us)
                        flag.Carrier = carrier->GetGUID().GetCounter();
                }
                break;
            case BG_EY_FLAG_STATE_ON_GROUND:
                flag.State = FlagState::Dropped;
                flag.ReturnsAtMs =
                    _flag.SinceMs() + static_cast<uint32>(Milliseconds(BG_EY_FLAG_ON_GROUND_TIME).count());
                if (GameObject const* dropped = match.FindBgMap()->GetGameObject(match.GetDroppedFlagGUID()))
                    flag.At = {dropped->GetPositionX(), dropped->GetPositionY()};
                break;
            default:
                flag.State = FlagState::Away;
                break;
        }
        return flag;
    }

    std::array<PlaceWatch, EY_POINTS_MAX> _towers;
    FlagWatch _flag;
};
}  // namespace

std::unique_ptr<MapSide> MakeEyeSide() { return std::make_unique<EyeSide>(); }
