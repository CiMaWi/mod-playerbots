/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_STRANDACTIONS_H
#define PLAYERBOTS_STRANDACTIONS_H

#include "SideTypes.h"
#include "SiegeTaskAction.h"

class BattlegroundSA;

// Strand of the Ancients: carries out what the side's plan asks of the bot (StrandRules.h). The plan names the spot;
// the ways there, the engines, the guns, the banners and the relic are here.
class StrandTaskAction : public SiegeTaskAction
{
public:
    StrandTaskAction(PlayerbotAI* botAI) : SiegeTaskAction(botAI, "strand task") {}

    bool Execute(Event event) override;
    bool isUseful() override;

private:
    bool LeaveShip(BattlegroundSA& strand);
    bool Drive(BattlegroundSA& strand, BgSide::Task const* task);
    bool FireGun(BattlegroundSA& strand);
    bool Man(BattlegroundSA& strand, uint32 first, uint32 last);
    bool Hunt(BattlegroundSA& strand, BgSide::Task const& task);
    bool CarryBomb(BattlegroundSA& strand, BgSide::Task const& task);
    GameObject* LaidCharge(BattlegroundSA& strand);
    bool GoTo(BattlegroundSA& strand, BgSide::Point const& at, float within);
    BgSide::Point ThroughGates(BattlegroundSA& strand, Unit const& mover, BgSide::Point const& at);

    // The last answer of ThroughGates: a search for a way is too dear for every tick
    BgSide::Point _wayTo;
    BgSide::Point _wayBy;
    uint32 _wayUntilMs = 0;

    // The laid charge the bot sees, and since when
    ObjectGuid _charge;
    uint32 _chargeSinceMs = 0;
    uint32 _nextLookMs = 0;
};

#endif
