/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PLACEHOLDVALUE_H
#define PLAYERBOTS_PLACEHOLDVALUE_H

#include <optional>

#include "FlagRules.h"
#include "Value.h"

class GameObject;
class PlayerbotAI;
class Unit;

// The battleground place this bot has just assaulted, or guards for the one who does
class PlaceHoldValue : public ManualSetValue<FlagRules::Hold>
{
public:
    PlaceHoldValue(PlayerbotAI* botAI) : ManualSetValue<FlagRules::Hold>(botAI, {}, "place hold") {}
};

namespace PlaceHold
{
// The flag whose capture this unit is casting
GameObject* CapturedBy(Unit const* unit);

// The bot or the friend it guards begins to capture this flag (Arathi, Alterac, Isle; nothing elsewhere)
void Take(PlayerbotAI* botAI, GameObject const* flag);
// Whether the bot stays with its place instead of looking for another goal; ends the hold when it does not
bool Keeps(PlayerbotAI* botAI);
// The enemy the bot attacks at the flag it stands at (none: only a capture in reach counts)
Unit* EnemyAtFlag(PlayerbotAI* botAI, GameObject const* flag, float around);
// False for an enemy who would draw a guard away from its place
bool MayFollow(PlayerbotAI* botAI, Unit const* enemy);
// Whether the bot rides past enemies: its side sent it to a place, and the fight there counts. With `isJoining` for
// those that its friends fight already. Asked before the enemy is searched
bool RidesOn(PlayerbotAI* botAI, bool isJoining = false);
// Whether the enemy is one on the way, for a bot that rides on
bool IsOnTheWay(PlayerbotAI* botAI, Unit const* enemy);
// The place itself, for a guard that has been drawn away from it
std::optional<Position> WayBack(PlayerbotAI* botAI);
// An instant that lands now and so breaks the capture
bool HitNow(PlayerbotAI* botAI, Unit* enemy);
}  // namespace PlaceHold

#endif
