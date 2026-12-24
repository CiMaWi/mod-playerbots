/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PVPTRIGGERS_H
#define PLAYERBOTS_PVPTRIGGERS_H

#include "CarrierTurnValue.h"
#include "ObjectGuid.h"
#include "Trigger.h"

class PlayerbotAI;

class WsgSupportThreat : public Trigger
{
public:
    WsgSupportThreat(PlayerbotAI* botAI) : Trigger(botAI, "wsg support threat", 250) {}
    bool IsActive() override;
};

class EnemyPlayerNear : public Trigger
{
public:
    EnemyPlayerNear(PlayerbotAI* botAI) : Trigger(botAI, "enemy player near", 3) {}

    bool IsActive() override;
};

class PlayerHasNoFlag : public Trigger
{
public:
    PlayerHasNoFlag(PlayerbotAI* botAI) : Trigger(botAI, "player has no flag") {}

    bool IsActive() override;
};

// NOTE this trigger is only active when bot is actively returning flag
// (not when hiding in base because enemy has flag too)
class PlayerHasFlag : public Trigger
{
public:
    PlayerHasFlag(PlayerbotAI* botAI) : Trigger(botAI, "player has flag") {}

    bool IsActive() override;
    static bool IsCapturingFlag(Player* bot);
    // Has the enemy's flag in Warsong, wherever it stands
    static bool Carries(Player* bot);
    // Has it and stays for now, to fight or for its people (CarrierTurnValue)
    static bool Stays(PlayerbotAI* botAI);
    static CarrierStay Stay(PlayerbotAI* botAI);
    // Has it and is to go on, fight or not
    static bool IsUnderWay(PlayerbotAI* botAI);
};

class EnemyFlagCarrierNear : public Trigger
{
public:
    EnemyFlagCarrierNear(PlayerbotAI* botAI) : Trigger(botAI, "enemy flagcarrier near") {}

    bool IsActive() override;
};

class WsgEscortSeparated : public Trigger
{
public:
    WsgEscortSeparated(PlayerbotAI* botAI) : Trigger(botAI, "wsg escort separated", 250) {}
    bool IsActive() override;
};

class WsgFlagStateChanged : public Trigger
{
public:
    WsgFlagStateChanged(PlayerbotAI* botAI) : Trigger(botAI, "wsg flag state changed", 250) {}

    bool IsActive() override;

private:
    bool _initialized = false;
    uint32 _instanceId = 0;
    uint8 _allianceFlagState = 0;
    uint8 _hordeFlagState = 0;
    ObjectGuid _alliancePicker;
    ObjectGuid _hordePicker;
    ObjectGuid _allianceDropped;
    ObjectGuid _hordeDropped;
    bool _allianceBaseReady = false;
    bool _hordeBaseReady = false;
    uint32 _role = 0;
    uint8 _defenders = 0;
    uint8 _escorts = 0;
    uint8 _escortIndex = 0;
    bool _escort = false;
    bool _baseDefender = false;
    bool _defender = false;
    bool _attacker = false;
    bool _returner = false;
    bool _committedAttack = false;
    bool _assignmentValid = false;
    uint8 _taskKind = 0;
    float _taskX = 0.0f;  // of a goal that stands still, else 0
    float _taskY = 0.0f;
    uint32 _lastMarkerSampleMs = 0;
    ObjectGuid _markerGuid;
    float _markerX = 0.0f;
    float _markerY = 0.0f;
    bool _markerValid = false;
};

class TeamHasFlag : public Trigger
{
public:
    TeamHasFlag(PlayerbotAI* botAI) : Trigger(botAI, "team has flag") {}

    bool IsActive() override;
};

class EnemyTeamHasFlag : public Trigger
{
public:
    EnemyTeamHasFlag(PlayerbotAI* botAI) : Trigger(botAI, "enemy team has flag") {}

    bool IsActive() override;
};

class PlayerIsInBattleground : public Trigger
{
public:
    PlayerIsInBattleground(PlayerbotAI* botAI) : Trigger(botAI, "in Battleground") {}

    bool IsActive() override;
};

class BgWaitingTrigger : public Trigger
{
public:
    BgWaitingTrigger(PlayerbotAI* botAI) : Trigger(botAI, "bg waiting", 30) {}

    bool IsActive() override;
};

class BgActiveTrigger : public Trigger
{
public:
    BgActiveTrigger(PlayerbotAI* botAI) : Trigger(botAI, "bg active", 1) {}

    bool IsActive() override;
};

// A match outside the battlegrounds: Wintergrasp's war
class WarActiveTrigger : public Trigger
{
public:
    WarActiveTrigger(PlayerbotAI* botAI) : Trigger(botAI, "war active", 1) {}

    bool IsActive() override;
};

class BgInviteActiveTrigger : public Trigger
{
public:
    BgInviteActiveTrigger(PlayerbotAI* botAI);

    bool IsActive() override;
};

class InsideBGTrigger : public Trigger
{
public:
    InsideBGTrigger(PlayerbotAI* botAI) : Trigger(botAI, "inside bg", 1) {}

    bool IsActive() override;
};
class PlayerIsInBattlegroundWithoutFlag : public Trigger
{
public:
    PlayerIsInBattlegroundWithoutFlag(PlayerbotAI* botAI) : Trigger(botAI, "in Battleground without flag") {}

    bool IsActive() override;
};

class PlayerWantsInBattlegroundTrigger : public Trigger
{
public:
    PlayerWantsInBattlegroundTrigger(PlayerbotAI* botAI) : Trigger(botAI, "wants in bg") {}

    bool IsActive() override;
};

class VehicleNearTrigger : public Trigger
{
public:
    VehicleNearTrigger(PlayerbotAI* botAI) : Trigger(botAI, "vehicle near", 10) {}

    bool IsActive() override;
};

class InVehicleTrigger : public Trigger
{
public:
    InVehicleTrigger(PlayerbotAI* botAI) : Trigger(botAI, "in vehicle") {}

    bool IsActive() override;
};

// PvP class matchups VM11, for who opens from stealth: the opening stun still holds the enemy player
class OpeningStunTrigger : public Trigger
{
public:
    OpeningStunTrigger(PlayerbotAI* botAI) : Trigger(botAI, "opening stun") {}
    bool IsActive() override;
};

// An arena's gates open in a moment and the bot is not stealthed yet
class GatesOpenSoonTrigger : public Trigger
{
public:
    GatesOpenSoonTrigger(PlayerbotAI* botAI, std::string const& name = "gates open soon") : Trigger(botAI, name) {}
    bool IsActive() override;
};

#endif
