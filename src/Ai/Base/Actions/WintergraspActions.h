/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#ifndef PLAYERBOTS_WINTERGRASPACTIONS_H
#define PLAYERBOTS_WINTERGRASPACTIONS_H

#include "SideTypes.h"
#include "SiegeTaskAction.h"
#include "WintergraspWays.h"

// Wintergrasp's war: carries out what the side's plan asks of the bot (WintergraspRules.h). The plan names the spot;
// the ways there, the engines, the guns and the relic are here.
class WarTaskAction : public SiegeTaskAction
{
public:
    WarTaskAction(PlayerbotAI* botAI) : SiegeTaskAction(botAI, "war task") {}

    bool Execute(Event event) override;
    bool isUseful() override;

private:
    bool Drive(BgSide::Task const* task);
    bool LeavesPlatform(Unit& engine);
    bool FireGun(BgSide::Task const* task);
    bool Build();
    bool BoardLeft();
    bool Man(BgSide::Point const& guns);
    bool Hunt(BgSide::Task const& task);
    bool GoTo(BgSide::Point const& at, float within);
    bool SwimTo(BgSide::Wintergrasp::Stop const& stop);
    bool Hop(Position const& edge, Position const& down);
    bool IsGateWhole(Unit const& mover);
    // Over or through the fortress's walls while they stand. Empty: no wall is in the way
    std::optional<bool> PassWall(Unit const& mover, BgSide::Point const& at);

    uint32 _gateSeenMs = 0;
    uint32 _searchFailedMs = 0;
    BgSide::Wintergrasp::FarWalk _farWalk;
    bool _isGateWhole = false;
};

#endif
