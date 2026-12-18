/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CCTARGETVALUE_H
#define PLAYERBOTS_CCTARGETVALUE_H

#include "NamedObjectContext.h"
#include "ObjectGuid.h"
#include "TargetValue.h"

class PlayerbotAI;
class SpecTableStrategy;
class Unit;

// One pick per world update and target (CF.150 (2)): the first ask of an update picks, every later ask in it gets that
// pick, keyed on the update's stamp (GameTime::GetGameTimeMS) and the bot's current target (a target switch within the
// update picks again). No time interval
class UpdatePickValue : public TargetValue
{
public:
    UpdatePickValue(PlayerbotAI* botAI, std::string const name) : TargetValue(botAI, name) {}

    Unit* Get() override;

private:
    bool picked = false;
    uint32 stampMs = 0;
    ObjectGuid targetGuid;
    ObjectGuid pickGuid;
};

// The crowd-control hold's pick for a tool (CF14b, CF.139 to CF.142)
class CcTargetValue : public UpdatePickValue, public Qualified
{
public:
    CcTargetValue(PlayerbotAI* botAI, std::string const name = "cc target") : UpdatePickValue(botAI, name) {}

    Unit* Calculate() override;
};

// Relieve's pick for a tool (CF14d, CF.151, CF.152): an attacker of the bot or of a group player who is no tank, the
// healer's first; in a flight the flight's aim. A tool that puts no stun, root or slow damage does not break gets none
class RelieveTargetValue : public UpdatePickValue, public Qualified
{
public:
    RelieveTargetValue(PlayerbotAI* botAI, std::string const name = "relieve target") : UpdatePickValue(botAI, name) {}

    Unit* Calculate() override;
};

// The time a hold buys is used (CF14d, CF.154): the bot has a heal to give (a standing Heal row of its table and its
// patient, `party member to heal`, below the bar of the highest tier among them) or item use offers a bandage now.
// Read by the control clause only where it needs it (ControlRules::NeedsTimeUse), at most once per update
class UsesTimeValue : public CalculatedValue<bool>
{
public:
    UsesTimeValue(PlayerbotAI* botAI) : CalculatedValue<bool>(botAI, "uses time") {}

    bool Get() override;
    bool Calculate() override;

private:
    bool read = false;
    uint32 stampMs = 0;
    bool tableKnown = false;
    uint32 tableBuild = 0;
    SpecTableStrategy* table = nullptr;
    Value<uint8>* patientHealth = nullptr;
};

#endif
