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
// From the opening of the doors
constexpr uint32 LIMIT_MS = BG_WS_TOTAL_GAME_TIME - 2 * MINUTE * IN_MILLISECONDS;
constexpr uint32 LATE_MS = 6 * MINUTE * IN_MILLISECONDS;

MapRules WarsongRules()
{
    MapRules rules;
    rules.Middle = MIDDLE;
    return rules;
}

class WarsongSide : public MapSide
{
public:
    WarsongSide() : MapSide(WarsongRules()) {}

    bool Watch(Battleground const& bg, uint32 nowMs) override
    {
        BattlegroundWS const& match = *bg.ToBattlegroundWS();
        if (!_startedMs && bg.GetStatus() == STATUS_IN_PROGRESS)
            _startedMs = nowMs;
        bool isNew = _captures.See({bg.GetTeamScore(TEAM_ALLIANCE), bg.GetTeamScore(TEAM_HORDE)}, nowMs);
        for (TeamId const owner : {TEAM_ALLIANCE, TEAM_HORDE})
            isNew |= _flags[owner].See(match.GetFlagState(owner), nowMs);
        // The flags are back at their stands
        bool const away = _captures.Within(nowMs, BG_WS_FLAG_RESPAWN_TIME);
        isNew |= away != _away;
        _away = away;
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

        uint32 const played = _startedMs ? std::min(state.NowMs - *_startedMs, LIMIT_MS) : 0;
        return AimForCaptures(bg.GetTeamScore(team), bg.GetTeamScore(Battleground::GetOtherTeamId(team)),
                              SideOf(_captures.Last(), team), LIMIT_MS - played, LATE_MS);
    }

    MapRules Decide(TeamId team, Aim const& aim, SideState& state) override
    {
        Flag const& ours = state.Flags[team];
        Flag& theirs = state.Flags[Battleground::GetOtherTeamId(team)];
        if (theirs.CarriedBy == Side::Us)
            theirs.CarryTo = CarryTo(state, ours, theirs, HIDING[team], _spots[team]);
        else
            _spots[team] = {};
        return WarsongRulesFor(_rules[team], _bothOutSinceMs ? std::optional(state.NowMs - *_bothOutSinceMs) : std::nullopt,
                               aim, state.Members.size());
    }

private:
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
                flag.State = _away ? FlagState::Away : FlagState::Home;
                break;
        }
        return flag;
    }

    std::array<FlagWatch, PVP_TEAMS_COUNT> _flags;
    CaptureWatch _captures;
    std::optional<uint32> _startedMs;
    std::array<CarrierSpot, PVP_TEAMS_COUNT> _spots;
    std::optional<uint32> _bothOutSinceMs;
    bool _away = false;
};
}  // namespace

std::unique_ptr<MapSide> MakeWarsongSide() { return std::make_unique<WarsongSide>(); }
