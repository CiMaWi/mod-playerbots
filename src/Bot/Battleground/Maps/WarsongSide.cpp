/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BattlegroundWS.h"
#include "GameObject.h"
#include "Map.h"
#include "MapSide.h"
#include "MatchWatch.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "Random.h"
#include "WarsongRules.h"

namespace
{
using namespace BgSide;

static_assert(NO_TEAM == TEAM_NEUTRAL && TEAMS == PVP_TEAMS_COUNT);

constexpr std::array<Point, PVP_TEAMS_COUNT> STANDS = {Point{1539.219f, 1481.747f}, Point{915.958f, 1433.925f}};
constexpr Point MIDDLE = {1227.446f, 1476.235f};
// One room, one floor, and far enough apart to be told apart
constexpr std::array<std::array<Point, 2>, PVP_TEAMS_COUNT> HIDING = {
    std::array{Point{1529.249f, 1456.470f}, Point{1495.807f, 1466.774f}},
    std::array{Point{926.142f, 1460.641f}, Point{924.922f, 1423.672f}}};
// On open ground before the own lanes
constexpr std::array<Point, PVP_TEAMS_COUNT> MUSTER = {Point{1329.33f, 1411.13f}, Point{1129.30f, 1461.03f}};
// Variant 1: the Alliance's, too, lies before the tunnel, as the Horde's does. Their carriers come out there
constexpr Point MUSTER_BEFORE_TUNNEL = {1326.0f, 1455.0f};
// As far from the own room as from the own graveyard, above the field
constexpr std::array<Point, PVP_TEAMS_COUNT> TERRACE = {Point{1405.0f, 1435.0f}, Point{1041.7f, 1440.0f}};
// Where the three ways across the field pass the middle, as BGTactics::UpdateWsgRouteLane numbers them
constexpr std::array<Point, 3> LANES = {Point{1245.06f, 1346.12f}, Point{1267.06f, 1463.40f},
                                        Point{1246.25f, 1533.86f}};
constexpr uint32 LANE_MS = 40000;  // the same way for a group that sets out together
// From the opening of the doors
constexpr uint32 LIMIT_MS = BG_WS_TOTAL_GAME_TIME - 2 * MINUTE * IN_MILLISECONDS;
constexpr uint32 LATE_MS = 6 * MINUTE * IN_MILLISECONDS;

MapRules WarsongRules()
{
    MapRules rules;
    rules.Middle = MIDDLE;
    // One strong group that stays together. Found in live matches against the old play (2026-12-23): fifteen won and
    // two lost of nineteen, where the numbers of the model lost as often as they won. Hunters gather with their flag at
    // home, too: alone they die one by one.
    rules.Runners = 7;
    rules.Muster = 5;
    rules.MusterHunt = 1;
    rules.OneLane = true;
    rules.TakeSpare = 1;
    rules.RestEscorts = true;
    rules.QuietLane = true;
    rules.EscortsBothOut = 4;
    // Against four: 21 won, ten lost of 34 matches (2026-12-23); all nine lost
    rules.Hunters = 7;
    return rules;
}

class WarsongSide : public BattlegroundSide
{
public:
    WarsongSide() : BattlegroundSide(WarsongRules()) {}

    bool Watch(Battleground const& bg, uint32 nowMs) override
    {
        BattlegroundWS const& match = *bg.ToBattlegroundWS();
        bool isNew = _captures.See({bg.GetTeamScore(TEAM_ALLIANCE), bg.GetTeamScore(TEAM_HORDE)});
        for (TeamId const owner : {TEAM_ALLIANCE, TEAM_HORDE})
            isNew |= _flags[owner].See(match.GetFlagState(owner), nowMs);
        // After a capture both stands are empty for a while
        for (TeamId const owner : {TEAM_ALLIANCE, TEAM_HORDE})
        {
            uint32 const object = owner == TEAM_ALLIANCE ? BG_WS_OBJECT_A_FLAG : BG_WS_OBJECT_H_FLAG;
            GameObject const* const flag = bg.FindBgMap()->GetGameObject(bg.BgObjects[object]);
            bool const away = !flag || flag->GetRespawnTime() != 0;
            isNew |= away != _away[owner];
            _away[owner] = away;
        }

        bool const bothOut = match.GetFlagState(TEAM_ALLIANCE) == BG_WS_FLAG_STATE_ON_PLAYER &&
                             match.GetFlagState(TEAM_HORDE) == BG_WS_FLAG_STATE_ON_PLAYER;
        // One flag on the ground does not end it, one at home does
        bool const oneHome = match.GetFlagState(TEAM_ALLIANCE) == BG_WS_FLAG_STATE_ON_BASE ||
                             match.GetFlagState(TEAM_HORDE) == BG_WS_FLAG_STATE_ON_BASE;
        if (oneHome)
            _bothOutSinceMs.reset();
        else if (bothOut && !_bothOutSinceMs)
            _bothOutSinceMs = nowMs;
        return isNew;
    }

    Aim Read(Battleground& bg, TeamId team, SideState& state) const override
    {
        BattlegroundWS const& match = *bg.ToBattlegroundWS();
        state.Home = STANDS[team];
        for (TeamId const owner : {TEAM_ALLIANCE, TEAM_HORDE})
            state.Flags.push_back(ReadFlag(match, owner, team));

        uint32 const played = std::min<uint32>(match.GetStartTime(), BG_WS_TOTAL_GAME_TIME);
        uint32 const left = std::min(BG_WS_TOTAL_GAME_TIME - played, LIMIT_MS);
        return AimForCaptures(bg.GetTeamScore(team), bg.GetTeamScore(Battleground::GetOtherTeamId(team)),
                              SideOf(_captures.Last(), team), left, LATE_MS);
    }

    MapRules Decide(TeamId team, Aim const& aim, SideState& state) override
    {
        Flag const& ours = state.Flags[team];
        Flag& theirs = state.Flags[Battleground::GetOtherTeamId(team)];
        if (theirs.CarriedBy == Side::Us)
            theirs.CarryTo = CarryTo(state, ours, theirs, HIDING[team], _spots[team]);
        else
            _spots[team] = {};
        MapRules rules = _rules[team];
        rules.MusterAt = rules.MusterHome ? TERRACE[team] : MUSTER[team];
        if (rules.Variant == 1 && team == TEAM_ALLIANCE && !rules.MusterHome)
            rules.MusterAt = MUSTER_BEFORE_TUNNEL;
        if (rules.OneLane)
            rules.Lane = LaneFor(team, state);
        if (rules.QuietLane)
            rules.CarryLane = QuietLane(state);
        return WarsongRulesFor(rules, _bothOutSinceMs ? std::optional(state.NowMs - *_bothOutSinceMs) : std::nullopt,
                               aim, state.Members.size());
    }

    std::vector<Landmark> Landmarks(TeamId team) const override
    {
        return {{"bg_place_our_base", "our base", STANDS[team]},
                {"bg_place_their_base", "their base", STANDS[Battleground::GetOtherTeamId(team)]},
                {"bg_place_middle", "middle", MIDDLE}};
    }

private:
    // The way with the fewest known enemies; dice among equals
    static uint8 QuietLane(SideState const& state)
    {
        std::array<int, LANES.size()> foes{};
        for (size_t i = 0; i < LANES.size(); ++i)
            foes[i] = state.Enemies(LANES[i]).Number;
        int const fewest = *std::min_element(foes.begin(), foes.end());
        uint8 lane = 0;
        uint32 equal = 0;
        for (size_t i = 0; i < LANES.size(); ++i)
            if (foes[i] == fewest && urand(1, ++equal) == 1)
                lane = static_cast<uint8>(i);
        return lane;
    }

    // One for a while, so that a group which sets out together takes the same
    uint8 LaneFor(TeamId team, SideState const& state)
    {
        auto& [lane, sinceMs] = _lanes[team];
        if (lane == ANY_LANE || state.NowMs - sinceMs >= LANE_MS)
        {
            lane = QuietLane(state);
            sinceMs = state.NowMs;
        }
        return lane;
    }

    Flag ReadFlag(BattlegroundWS const& match, TeamId owner, TeamId team) const
    {
        Flag flag;
        flag.Owner = SideOf(owner, team);
        flag.At = STANDS[owner];
        switch (match.GetFlagState(owner))
        {
            case BG_WS_FLAG_STATE_ON_PLAYER:
                flag.State = FlagState::Away;  // unless its carrier is found
                if (Player const* carrier =
                        ObjectAccessor::GetPlayer(match.FindBgMap(), match.GetFlagPickerGUID(owner)))
                {
                    flag.State = FlagState::Carried;
                    flag.CarriedBy = SideOf(carrier->GetBgTeamId(), team);
                    flag.At = {carrier->GetPositionX(), carrier->GetPositionY()};
                    if (flag.CarriedBy == Side::Us)
                        flag.Carrier = carrier->GetGUID().GetCounter();
                }
                break;
            case BG_WS_FLAG_STATE_ON_GROUND:
                flag.State = FlagState::Dropped;
                flag.ReturnsAtMs = _flags[owner].SinceMs() + static_cast<uint32>(BG_WS_FLAG_DROP_TIME.count());
                if (GameObject const* dropped = match.FindBgMap()->GetGameObject(match.GetDroppedFlagGUID(owner)))
                    flag.At = {dropped->GetPositionX(), dropped->GetPositionY()};
                break;
            default:
                flag.State = _away[owner] ? FlagState::Away : FlagState::Home;
                break;
        }
        return flag;
    }

    std::array<FlagWatch, PVP_TEAMS_COUNT> _flags;
    CaptureWatch _captures;
    std::array<CarrierSpot, PVP_TEAMS_COUNT> _spots;
    std::array<std::pair<uint8, uint32>, PVP_TEAMS_COUNT> _lanes{std::pair(ANY_LANE, 0u), std::pair(ANY_LANE, 0u)};
    std::optional<uint32> _bothOutSinceMs;
    std::array<bool, PVP_TEAMS_COUNT> _away{};
};
}  // namespace

std::unique_ptr<MapSide> MakeWarsongSide() { return std::make_unique<WarsongSide>(); }
