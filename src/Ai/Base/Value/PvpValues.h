/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PVPVALUES_H
#define PLAYERBOTS_PVPVALUES_H

#include <map>
#include <optional>
#include <vector>

#include "NamedObjectContext.h"
#include "SharedDefines.h"
#include "Value.h"

namespace BgSide
{
struct TaskKey;
}

class Player;
class PlayerbotAI;
class Unit;

bool IsUnavailableCombatTarget(Player const* player, Unit const* target);
// ReachRule::Hidden by the engine's sight; false for a unit out of the world or on another map
bool IsHiddenEnemyPlayer(Player const* player, Unit const* unit);
bool IsValidWsgCarrier(Player const* player, Unit const* carrier, bool friendly);
bool CanRespondToWsgCarrier(PlayerbotAI* botAI, Unit* carrier);
bool IsWsgEscortTargetAllowed(PlayerbotAI* botAI, Unit const* target);
bool ShouldRegroupWsgEscort(PlayerbotAI* botAI);
bool IsWsgSupportTarget(PlayerbotAI* botAI, Unit const* target);
// What the side gives this bot to do in a running match of Warsong Gulch; nothing while it is dead, or elsewhere
std::optional<BgSide::TaskKey> WsgTaskOf(PlayerbotAI* botAI);
// It goes with the carrier of the flag, not with a person who asked for company
bool IsWsgEscort(PlayerbotAI* botAI);
// How many of its side, by their ids, come before this one
uint32 WsgRank(Player const* bot);
// The same among the living who escort the carrier: each follows at its own angle
uint32 WsgEscortRank(Player const* bot);

class BgTypeValue : public ManualSetValue<uint32>
{
public:
    BgTypeValue(PlayerbotAI* botAI) : ManualSetValue<uint32>(botAI, 0, "bg type") {}
};

class WsgSupportTargetValue : public CalculatedValue<ObjectGuid>
{
public:
    WsgSupportTargetValue(PlayerbotAI* botAI) : CalculatedValue<ObjectGuid>(botAI, "wsg support target", 250) {}
    ObjectGuid Calculate() override;
};

class BgMastersValue : public SingleCalculatedValue<std::vector<CreatureData const*>>, public Qualified
{
public:
    BgMastersValue(PlayerbotAI* botAI) : SingleCalculatedValue<std::vector<CreatureData const*>>(botAI, "bg masters") {}

    std::vector<CreatureData const*> Calculate() override;
};

class BgMasterValue : public CDPairCalculatedValue, public Qualified
{
public:
    BgMasterValue(PlayerbotAI* botAI) : CDPairCalculatedValue(botAI, "bg master", 60) {}

    CreatureData const* Calculate() override;
    CreatureData const* NearestBm(bool allowDead = true);
};

class RpgBgTypeValue : public CalculatedValue<BattlegroundTypeId>
{
public:
    RpgBgTypeValue(PlayerbotAI* botAI) : CalculatedValue(botAI, "rpg bg type") {}

    BattlegroundTypeId Calculate() override;
};

class FlagCarrierValue : public UnitCalculatedValue
{
public:
    FlagCarrierValue(PlayerbotAI* botAI, bool sameTeam = false, bool ignoreRange = false)
        : UnitCalculatedValue(botAI), sameTeam(sameTeam), ignoreRange(ignoreRange)
    {
    }

    Unit* Calculate() override;

private:
    bool sameTeam;
    bool ignoreRange;
};

#endif
