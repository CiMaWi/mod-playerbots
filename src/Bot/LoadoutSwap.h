/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LOADOUTSWAP_H
#define _PLAYERBOT_LOADOUTSWAP_H

#include <cstdint>
#include <string>

#include "LoadoutRules.h"

class Aura;
class Player;

namespace LoadoutRules
{
struct SwapPlan;
}

// Loadouts WLO3, the context swap (R1: the one switcher of talent groups for persistent play): a random bot that no
// real player leads plays its PvP build (talent group 2) while it is on a battleground or arena map or fights
// Wintergrasp's war, its PvE build (group 1) everywhere else. The rule is LoadoutRules::SwapStepOf; its moments are the
// arrival and the leave (Playerbots.cpp's battleground hooks), the login (RandomPlayerbotMgr::OnBotLoginInternal) and
// every map arrival (the carrier of the leave's teleport and of any deferral); no timer. Each row is a Loadout event.
namespace Loadout
{
// World thread: decides and, when the bot is able, applies the swap at once (no activation cast, WLO.14): the group's
// trained ranks and, for group 2, its empty glyph slots follow; health and mana are kept. want -1: the bot's context;
// 0 or 1 forces that group (the test verb, its rows id 1). check: a swap back to group 1 runs the login's reset check
// (WLO2's rule waits while group 2 is active). WLO5b: the gear moves in the same swap (the PvP set by the plan at the
// arrival, the PvE items back by identity at the leave; LoadoutSwapSteps.h), and a gear that does not match the place
// makes the swap due on its own
LoadoutRules::SwapStep Converge(Player* bot, int8_t want = -1, uint32_t id = 0, bool check = true,
                                LoadoutRules::DisplayCause cause = LoadoutRules::DisplayCause::Context);

// Any thread (the battleground hooks run on the map's): queues one world-thread Converge for a bot
void QueueConverge(Player* bot);

// World thread: queues the swap to a group once the bot's place wants that group and the bot is able. False while that
// still has to be waited for
bool ConvergeWhenAble(Player* bot, uint8_t group);

// The bot's own map thread, at each map arrival: queues Converge only when the active group is not the wanted one
// (two reads, O(1)); this ends every deferral and the leave's teleport
void OnMapChanged(Player* bot);

// The bot's map thread, at the end of each of its auras (BotEvents): one that stunned or disarmed it runs the map
// arrival's check, so a swap that waited for its equipment (SwapStep::Wait) runs now (loadouts WLOL3)
void OnAuraEnded(Player* bot, Aura const* aura);

// The group the bot's place wants: 1 on a battleground or arena map, else 0
uint8_t WantedGroup(Player* bot);

// A random bot no real player leads: its build is the server's choice (`talents switch` and `spec` answer no)
bool OwnsBuild(Player* bot);

// World thread (WLO5b, test verb): the PvP plan the bot's last swap executed: `moves=<n> <wear>:<from>:<pvpGuid>:
// <pveGuid>,..` (from `-`: the slot ended empty)
std::string PlanText(Player* bot);

// World thread: that plan, nullptr before the bot's first swap to PvP
LoadoutRules::SwapPlan const* ExecutedPlan(Player* bot);

// Any thread (WLO5b): the bot wears its PvP set, from a swap's first take-off until the way back's last restore (the
// store's rows of set 2 or 3; LoadoutStore::WearsPvpSet)
bool WearsPvpSet(Player const* bot);

// Any thread: the gear upkeep holds (the equip pass, vendor and auction gear buying, the factory's InitEquipment, bis):
// a PvP set is worn, the loadout store's or (until WLO8) PvP gear's ladder loadout, so nothing refills a slot the PvP
// set left empty or replaces a worn item
bool GearUpkeepHeld(Player const* bot);

// Loadouts WLO9, the display interface (WLO.10: no trigger of this plan puts the PvP set on outside a battleground or
// arena; a socializing plan may, through this one call). Any thread. on: the bot wears its PvP set (the gear only, its
// talent group stays the PvE one); off: its PvE items are back. Returns "" when accepted (the world thread does the
// swap at its next tick), else the reason it did not show (not_owned, pvp_map, dead, combat, no_set, busy), also
// written as a `display refused <word>` Loadout row: no deferral, the caller asks again. A show ends at `off`, at the
// bot's next RpgStatus::Start (EndDisplay), at login and at its arrival on a battleground or arena map. An end that
// cannot swap now (dead, in combat, a teleport) writes `display deferred <word>` and keeps the show, ending, until a
// later moment swaps it back (the next status start, map arrival or off); the end row is written then. Not for every
// tick: each call that is accepted queues one world-thread operation
std::string ShowPvpSet(Player* bot, bool on);

// World thread: ShowPvpSet's body, run at once (rows carry `id`; the test verb passes 1). off answers "" when the PvE
// items are back (or none was to put back), else the deferral's word (dead, combat, busy)
std::string DisplayNow(Player* bot, bool on, uint32_t id);

// Any thread (a map thread's RpgStatus::Start): ends the bot's show, if it has one (in force, or an end deferred):
// O(1), a locked read of the shown map and nothing else when the bot has none; else it queues the swap back
void EndDisplay(Player* bot);

// Any thread: forgets a show without a swap (the login's: the request lives in memory only)
void ForgetDisplay(Player const* bot);

// Any thread: a caller holds the bot's display (its end not asked yet)
bool IsShown(Player const* bot);
}  // namespace Loadout

#endif
