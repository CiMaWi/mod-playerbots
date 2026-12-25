/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <ranges>

#include "AlteracRules.h"
#include "BattlegroundAV.h"
#include "Creature.h"
#include "MapSide.h"
#include "MatchWatch.h"
#include "Player.h"
#include "WorldLog.h"

namespace
{
using namespace BgSide;

static_assert(NO_TEAM == TEAM_NEUTRAL && TEAMS == PVP_TEAMS_COUNT);
static_assert(Alterac::NODES == BG_AV_NODES_MAX);

constexpr std::array<Point, PVP_TEAMS_COUNT> STARTS = {Point{793.6f, -493.8f}, Point{-1381.9f, -544.9f}};
// Before the other side's boss
constexpr std::array<Point, PVP_TEAMS_COUNT> RALLIES = {Point{-1361.8f, -249.0f}, Point{689.2f, -20.2f}};
// Before the way into the other side's captain's house
constexpr std::array<Point, PVP_TEAMS_COUNT> CAPTAIN_RALLIES = {Point{-462.0f, -240.0f}, Point{-30.0f, -339.0f}};
constexpr std::array<Point, PVP_TEAMS_COUNT> MINES = {Point{822.5f, -456.8f}, Point{-860.2f, -12.8f}};
constexpr std::array<uint32, PVP_TEAMS_COUNT> MINE_CAPTAINS = {AV_CPLACE_MINE_N_3, AV_CPLACE_MINE_S_3};
constexpr std::array<uint8, PVP_TEAMS_COUNT> MINE_NUMBERS = {AV_NORTH_MINE, AV_SOUTH_MINE};
constexpr std::array<uint32, PVP_TEAMS_COUNT> CAPTAINS = {AV_CPLACE_TRIGGER16, AV_CPLACE_TRIGGER18};
constexpr std::array<uint32, PVP_TEAMS_COUNT> BOSSES = {AV_CPLACE_A_BOSS, AV_CPLACE_H_BOSS};

// Built by each side, in the order the other one comes by them
constexpr std::array<std::array<BG_AV_Nodes, 7>, PVP_TEAMS_COUNT> BUILT = {
    {{BG_AV_NODES_STONEHEART_GRAVE, BG_AV_NODES_STONEHEART_BUNKER, BG_AV_NODES_ICEWING_BUNKER,
      BG_AV_NODES_STORMPIKE_GRAVE, BG_AV_NODES_DUNBALDAR_SOUTH, BG_AV_NODES_DUNBALDAR_NORTH,
      BG_AV_NODES_FIRSTAID_STATION},
     {BG_AV_NODES_ICEBLOOD_GRAVE, BG_AV_NODES_ICEBLOOD_TOWER, BG_AV_NODES_TOWER_POINT, BG_AV_NODES_FROSTWOLF_GRAVE,
      BG_AV_NODES_FROSTWOLF_ETOWER, BG_AV_NODES_FROSTWOLF_WTOWER, BG_AV_NODES_FROSTWOLF_HUT}}};

MapRules AlteracRules()
{
    MapRules rules;
    rules.Company = 10;
    return rules;
}

class AlteracSide : public BattlegroundSide
{
public:
    AlteracSide() : BattlegroundSide(AlteracRules()) {}

    bool HasOldPlay() const override { return false; }

    bool Watch(Battleground const& bg, uint32 nowMs) override
    {
        BattlegroundAV const& match = *bg.ToBattlegroundAV();
        bool isNew = false;
        for (uint32 number = 0; number < BG_AV_NODES_MAX; ++number)
        {
            BG_AV_NodeInfo const& node = match.GetAVNodeInfo(number);
            bool const isAssaulted = node.State == POINT_ASSAULTED;
            if (!_nodes[number].See(node.TotalOwnerId, isAssaulted ? node.OwnerId : TEAM_NEUTRAL, nowMs, node.Timer))
                continue;

            isNew = true;
            Note(match, number, {BG_AV_ObjectPos[number][0], BG_AV_ObjectPos[number][1]},
                 node.State == POINT_DESTROYED);
        }

        for (uint8 team = 0; team < PVP_TEAMS_COUNT; ++team)
        {
            if (_captainLives[team] == match.IsCaptainAlive(TeamId(team)))
                continue;

            _captainLives[team] = !_captainLives[team];
            Point const at = {BG_AV_CreaturePos[CAPTAINS[team]][0], BG_AV_CreaturePos[CAPTAINS[team]][1]};
            Note(match, Alterac::CAPTAIN, at, !_captainLives[team], TeamId(team));
        }

        return isNew;
    }

    Aim Read(Battleground& bg, TeamId team, SideState& state) const override
    {
        BattlegroundAV const& match = *bg.ToBattlegroundAV();
        TeamId const other = Battleground::GetOtherTeamId(team);
        state.Home = STARTS[team];

        Alterac::Field field;
        for (BG_AV_Nodes const number : BUILT[team])
            field.Ours.push_back(NodeOf(match, number, team));

        for (BG_AV_Nodes const number : BUILT[other])
            field.Theirs.push_back(NodeOf(match, number, team));

        for (Alterac::Node const& node : field.Ours)
        {
            if (!node.Burnt)
                state.Named.push_back({.Id = node.Id, .At = node.At, .Owner = node.Owner, .Assault = node.Assault});
        }

        field.Middle = NodeOf(match, BG_AV_NODES_SNOWFALL_GRAVE, team);
        if (match.IsCaptainAlive(other))
            field.Captain = PointOf(bg, CAPTAINS[other]);

        if (match.IsCaptainAlive(team))
        {
            field.OurCaptain = PointOf(bg, CAPTAINS[team]);
            Creature const* const captain =
                bg.GetBGCreature(team == TEAM_ALLIANCE ? AV_CPLACE_A_CAPTAIN : AV_CPLACE_H_CAPTAIN);
            field.CaptainCalls = captain && captain->IsInCombat();
        }

        field.Boss = PointOf(bg, BOSSES[other]);
        field.Rally = RALLIES[team];
        field.CaptainRally = CAPTAIN_RALLIES[team];
        // Its captain stands deep inside
        field.Mine = PointOf(bg, MINE_CAPTAINS[team]).value_or(MINES[team]);
        field.MineIsOurs = match.GetMineOwner(MINE_NUMBERS[team]) == team;
        field.Left = match.GetReinforcements(team);
        state.Extra = Alterac::Tasks(state, field, NumbersOf(_rules[team].Variant), _gatherings[team]);
        return {};
    }

    MapRules Decide(TeamId team, Aim const& aim, SideState& state) override
    {
        MapRules rules = MapSide::Decide(team, aim, state);
        rules.Middle = {BG_AV_ObjectPos[BG_AV_NODES_SNOWFALL_GRAVE][0], BG_AV_ObjectPos[BG_AV_NODES_SNOWFALL_GRAVE][1]};
        return rules;
    }

    std::vector<Landmark> Landmarks(TeamId /*team*/) const override
    {
        std::vector<Landmark> marks = {{"bg_place_aid_station", "aid station", {}},
                                       {"bg_place_stormpike_graveyard", "Stormpike graveyard", {}},
                                       {"bg_place_stonehearth_graveyard", "Stonehearth graveyard", {}},
                                       {"bg_place_snowfall_graveyard", "Snowfall graveyard", {}},
                                       {"bg_place_iceblood_graveyard", "Iceblood graveyard", {}},
                                       {"bg_place_frostwolf_graveyard", "Frostwolf graveyard", {}},
                                       {"bg_place_relief_hut", "relief hut", {}},
                                       {"bg_place_dun_baldar_south", "south bunker", {}},
                                       {"bg_place_dun_baldar_north", "north bunker", {}},
                                       {"bg_place_icewing_bunker", "Icewing bunker", {}},
                                       {"bg_place_stonehearth_bunker", "Stonehearth bunker", {}},
                                       {"bg_place_iceblood_tower", "Iceblood tower", {}},
                                       {"bg_place_tower_point", "Tower Point", {}},
                                       {"bg_place_frostwolf_east", "east tower", {}},
                                       {"bg_place_frostwolf_west", "west tower", {}}};
        for (size_t node = 0; node < marks.size(); ++node)
            marks[node].At = {BG_AV_ObjectPos[node][0], BG_AV_ObjectPos[node][1]};

        return marks;
    }

private:
    // The world log's story of the match: who has a place now, how many living members of the alliance are near, as
    // SidePlan::NotePlaces counts them, and both sides' reinforcements
    void Note(BattlegroundAV const& match, uint32 place, Point const& at, bool isGone, TeamId of = TEAM_NEUTRAL) const
    {
        static constexpr std::array<char const*, 3> SIDES = {"alliance", "horde", "nobody"};
        TeamId const owner = place < Alterac::NODES ? TeamId(_nodes[place].Owner()) : of;
        TeamId const assault = place < Alterac::NODES ? TeamId(_nodes[place].Assault()) : TEAM_NEUTRAL;
        auto const isNear = [&](Player const* player)
        {
            return player->GetBgTeamId() == TEAM_ALLIANCE && player->IsAlive() &&
                   Straight({player->GetPositionX(), player->GetPositionY()}, at) <= AT_PLACE;
        };
        auto const members = std::ranges::count_if(match.GetPlayers() | std::views::values, isNear);
        WorldLog::ServerDecision(WorldLogFormat::DecisionKind::SidePlace, SIDES[owner],
                                 isGone ? "gone" : SIDES[assault], static_cast<float>(members),
                                 {{"place", static_cast<float>(place)},
                                  {"alliance", static_cast<float>(match.GetReinforcements(TEAM_ALLIANCE))},
                                  {"horde", static_cast<float>(match.GetReinforcements(TEAM_HORDE))}},
                                 match.GetInstanceID());
    }

    static Alterac::Rules NumbersOf(uint8 variant)
    {
        Alterac::Rules rules;
        switch (variant)
        {
            case 1:  // whoever has nothing better goes for their captain first
                rules.CaptainHands = 40;
                break;
            case 2:  // their boss while two of their towers still strengthen him
                rules.TowersForBoss = 2;
                break;
            case 5:  // the former numbers, with company:0
                rules.MiddleHands = 5;
                rules.CaptainHands = 13;
                rules.CaptainGuards = 0;
                break;
            case 6:  // with few reinforcements left a tower of ours gets no more hands than before
                rules.LastAll = false;
                break;
            default:
                break;
        }

        return rules;
    }

    Alterac::Node NodeOf(BattlegroundAV const& match, BG_AV_Nodes number, TeamId team) const
    {
        PlaceWatch const& watch = _nodes[number];
        BG_AV_NodeInfo const& info = match.GetAVNodeInfo(number);
        Alterac::Node node;
        node.Id = static_cast<PlaceId>(number);
        node.At = {BG_AV_ObjectPos[number][0], BG_AV_ObjectPos[number][1]};
        node.Tower = info.Tower;
        node.Burnt = info.State == POINT_DESTROYED;
        node.Owner = SideOf(watch.Owner(), team);
        node.Assault = SideOf(watch.Assault(), team);
        node.TurnsAtMs = watch.TurnsAtMs();
        return node;
    }

    static std::optional<Point> PointOf(Battleground& bg, uint32 number)
    {
        Creature const* const creature = bg.GetBGCreature(number);
        if (!creature || !creature->IsAlive())
            return std::nullopt;

        Position const& at = creature->GetHomePosition();
        return Point{at.GetPositionX(), at.GetPositionY()};
    }

    std::array<PlaceWatch, BG_AV_NODES_MAX> _nodes;
    mutable std::array<Alterac::Gathering, PVP_TEAMS_COUNT> _gatherings;
    std::array<bool, PVP_TEAMS_COUNT> _captainLives = {true, true};
};
}  // namespace

std::unique_ptr<MapSide> MakeAlteracSide() { return std::make_unique<AlteracSide>(); }
