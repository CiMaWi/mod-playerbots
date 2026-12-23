/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GATHERPASSBY_H
#define _PLAYERBOT_GATHERPASSBY_H

#include <cstdint>

#include "Define.h"
#include "ObjectGuid.h"

class Creature;
class LootObject;
class Player;
class PlayerbotAI;

namespace Gather
{
struct PushOut;
enum class WayStep : std::uint8_t;
}  // namespace Gather

// Passing by (professions plan WR13c, DECISIONS WR.14): the gather rules (GatherRules.h JudgeNode, JudgeHide) in front
// of the loot stack, for a persistent bot whose newest plan brought gather rates (in every status, a trip's too);
// every other bot adds as before. A planned circuit's stop (do_gather) passes ungated
namespace GatherPassBy
{
// Settle's judge, on the bot's map thread: false when the target stays off the loot stack; reach: the yards it may be
// fetched from beyond the loot distance (0: none). known: the caller's loot object of the guid, refreshed and found
// possible just now with nothing run since; one that rolled its loot table is not used (LG8)
bool Admit(PlayerbotAI* botAI, ObjectGuid guid, float& reach, LootObject const* known = nullptr);

// AddAllLootAction::AddLoot and AddLootAction (the event path), on the bot's map thread: the target on the loot stack
// with its reach when Admit lets it through; refused, it leaves the stack an earlier look put it on, unless its loot
// window is open (planner-4 PW17). True when it was added; known: Admit's
bool Settle(PlayerbotAI* botAI, ObjectGuid guid, LootObject const* known = nullptr);

// OpenLootAction::RequestLoot, at a harvest or a skin cast: the take row of a target the gate let through
void NoteTake(PlayerbotAI* botAI, ObjectGuid guid, bool skin);

// LootObjectStack, as a loot window closed: an emptied corpse whose hide was let through is a loot target again at
// once, before the bot turns to its next fight (economy EC57)
void OfferHide(PlayerbotAI* botAI, ObjectGuid corpse);

// StoreLootAction: true when the bot takes every item of the corpse, so that it can be skinned (the hide pays); a
// hide that does not pay is a pass
bool LootsEmpty(PlayerbotAI* botAI, ObjectGuid corpse);

// OpenLootAction::RequestLoot, before a skin cast: false when the hide does not pay (a pass)
bool Skins(PlayerbotAI* botAI, ObjectGuid corpse);

// Every status change (NewRpgStatusEnd.cpp Change): the ended status's passes as one row, by cause
void NoteStatusEnd(PlayerbotAI* botAI, std::uint32_t oldStatus);

// LootObject::IsLootPossible, for a gathering target (herbalism, mining, skinning, engineering) of a bot without a
// player master: room for its single take (economy EC5, DECISIONS EC.11, Gather::TakeRoom), no bag fill limit. A bot
// that keeps no possessions keeps the bag fill limit its loot is stored by (StoreLootAction)
bool HasRoom(PlayerbotAI* botAI, ObjectGuid guid);
// Whether a held stack takes the main yield of a gather status's stop (its spawn key); false for a creature stop
// (economy EC56)
bool StacksStop(Player* bot, uint32 stop);

// Kills on the way (economy EC9b, WayKillRules.h), on the bot's map thread
// AddAllLootAction's look, at most every WAY_LOOK_MS: the best creature in sight that gives a material the skill path
// lacks (Gather::KillOnTheWay) becomes the bot's one named pick. No creature search while the path lacks nothing here
void LookForKill(PlayerbotAI* botAI);

// The bot holds a pick (the trigger). O(1)
bool HoldsKill(PlayerbotAI* botAI);

// The pick's next step and its creature; writes the pick's end row and clears it at an end
Gather::WayStep NextWayStep(PlayerbotAI* botAI, Creature*& creature);

// A walk or an attack of the pick failed
void NoteWayRefusal(PlayerbotAI* botAI);

// "new rpg attack quest target" on the pick; WayTarget names it to the attack while the call runs (else empty)
bool AttackWayTarget(PlayerbotAI* botAI);
ObjectGuid WayTarget(PlayerbotAI* botAI);

// BotEvents' OnDamage: the bot itself damaged the unit; at the pick its pet is free again. O(1)
void NoteWayHit(PlayerbotAI* botAI, ObjectGuid victim);

// Every update of the bot, in combat too: the pet is held passive while Gather::HoldsPet says so, and gets its own
// react state back when it no longer does. Two pointer reads without a pick
void KeepWayPet(PlayerbotAI* botAI);

// The pet's own react state back at once, before a save that ends the bot's AI (a logout)
void FreeWayPet(PlayerbotAI* botAI);
}  // namespace GatherPassBy

// LootAction.cpp: what the bot's full bags may push out for a take (DestroyForLoot's rule without its destroy, EC5)
namespace LootRoom
{
void PushOutOf(PlayerbotAI* botAI, Gather::PushOut& out);
}  // namespace LootRoom

#endif
