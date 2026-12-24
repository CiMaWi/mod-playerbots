/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WORLDPVP_H
#define _PLAYERBOT_WORLDPVP_H

#include <cstdint>
#include <functional>
#include <string_view>

#include "OpenedOnRules.h"
#include "WorldPvpConfig.h"

class ChatHandler;
class Player;
class PlayerbotAI;
class Unit;

namespace WorldPvp
{
struct BotEnthusiasm;
struct EnthusiasmValues;
}  // namespace WorldPvp

// World PvP (WP.19, WP23, WP24): persistent bots in the open world enter and leave fights by their enthusiasm
// (FightEnthusiasm.cpp, its rules in FightEnthusiasm.h and Enthusiasm.h); there is no fight object. Battlegrounds,
// arenas, dungeons, other bots and PvpTest's forced fighters keep today's attack on sight
namespace WorldPvp
{
// A bot's real master (WP.6): `has` for a game client's player or a selfbot as master (HasGameClientMaster), and
// `master` that player. Under the test constraint realmaster any master counts, in a bot group its leader: `has`
// then holds also for a lone bot, whose `master` is null (it may join no one's fight)
struct RealMasterFacts
{
    bool has = false;
    Player* master = nullptr;
};
// The bot's map thread, read uncached (two pointer checks, the group leader's lookup only under the constraint);
// nothing for no AI. Not to be kept past the call
RealMasterFacts RealMasterOf(PlayerbotAI* botAI);

// The bot's map thread (cheap, cached): whether this bot starts fights by the rules: a persistent bot on an
// open-world map outside battlegrounds and arenas that PvpTest does not force. Such a bot attacks another player only
// in PvP combat it is in or as the enemy it entered on by enthusiasm
bool StartsByRules(PlayerbotAI* botAI);
// The bot's map thread: whether the bot may take `unit` as its target by the realm's rule and its own choice
// (MayTakePlayer, Chosen). A unit of no player's side (a creature) always passes. Asked where a bot takes a player:
// NearestEnemyPlayersValue (a rule bot's scan), PossibleTargetsValue (the target lists) and
// AttackEnemyPlayerAction::NoteStart (the pick)
bool MayTake(PlayerbotAI* botAI, Unit* unit);
// EnemyPlayerValue: whether `bot` can attack `enemy` from where it is (InReach: the height between them, then the
// sight its role needs, Steering::SeesToAct)
bool Reaches(Player* bot, Unit const* enemy);

// ScanSkipped, MayEnter and NoteEntering are a rule bot's reads of its enthusiasm and refresh it first: made on first
// use from the saved value (PvpKeep.h) or at random, the engaged edge, the traits and, at the scan's cadence while the
// bot could enter or is engaged, the local balance (PerfMonitor "WorldPvp balance")
// EnemyPlayerValue::Calculate: true while the value can enter nothing (SkipsScan), so the bot skips the enemy-player
// scan; attackers still reach it by its combat references
bool ScanSkipped(PlayerbotAI* botAI);
// NearestEnemyPlayersValue::AcceptUnit for a bot that starts by the rules: its pick, or an alive enemy player within
// ScanYards it does not leave alone, not banned (Banned), whose join threshold and flee floor the value passes
// (Enters). `refusal`: today's target check that failed on the enemy, nullptr when it is attackable, PvP-flagged and
// seen. A read: no pick, no row, no cost (WP39)
bool MayEnter(PlayerbotAI* botAI, Unit* unit, char const* refusal);
// AttackEnemyPlayerAction, after every refusal of the attack, on an enemy the bot is not in combat with: a new pick
// writes its fight_start or fight_join row, a start charges its cost, and the pick holds for
// PICK_MS; false when the bot may not enter on it (any more): no attack. `findsWay` searches the approach's path; it is
// asked once, when a new pick is about to open and the bot has to walk to the enemy (NoWay::AsksWay): without a way the
// bot leaves him alone for a while (NoWay::ALONE_MS)
bool NoteEntering(PlayerbotAI* botAI, Player* enemy, std::function<bool()> const& findsWay);
// ReachTargetAction, when the approach to `target` found no way (rare; O(1)): an enemy player a bot by the rules finds
// no way to for NoWay::GIVE_UP_MS and who does not attack it is left alone for a while. A ranged bot in its range and
// in sight asks for no way
void NoteNoWay(PlayerbotAI* botAI, Unit* target);
// PossibleTargetsValue::AcceptUnit: whether `unit` is the enemy this bot entered on (its pick)
bool IsEnteredTarget(PlayerbotAI* botAI, Unit* unit);
// PlayerbotAI::UpdateAI, every bot tick while in PvP combat or engaged: the engaged edge (a PvpEnthusiasm engaged
// row on the rising one), while engaged the balance, the group hold and who attacks the bot (at the balance's
// cadence), then the leave check (WP24, WP38a): an engaged bot below its flee threshold that gets away from who attacks
// it (or waited LEAVE_WAIT_MS for that) drops its target, sets its pet passive until the disengaged edge, dismisses its
// guardians and writes its fight_leave row, once per engaged episode
void NoteEngaged(PlayerbotAI* botAI, Player* bot, uint32_t nowMs);
// PlayerbotAI::UpdateAI, every bot tick: NoteEngaged while in PvP combat or engaged, then the fight episode's end
// (WP38b): the flight's stand is over
void NoteEpisode(PlayerbotAI* botAI, Player* bot, uint32_t nowMs);
// The moment a bot is opened on by an enemy player (open-world fights VW12, VW15; OpenedOnRules.h), for whoever weighs
// a fight; O(1). The health lost is in per cent since the moment began. NoteAnswered: the bot pressed its first answer
OpenedOnRules::Phase OpenedOn(PlayerbotAI* botAI);
uint32_t SinceOpened(PlayerbotAI* botAI, uint32_t nowMs);
float LostSinceOpened(PlayerbotAI* botAI);
void NoteAnswered(PlayerbotAI* botAI);
// When the bot last held off an attacker at hand (VW13, HoldOffAction.h), in milliseconds ago; the largest number: never
uint32_t SinceHeldOff(PlayerbotAI* botAI, uint32_t nowMs);
void NoteHeldOff(PlayerbotAI* botAI, uint32_t nowMs);
// `playerbots fight enthusiasm <bot> [set|rise <0..max>]` (world thread, between map updates): the value, the
// thresholds and the cached terms, one line each; `set` writes the value as if it had been so before any enemy came in
// view, `rise` only the value now, as recovery would
bool HandleEnthusiasmCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest);
// Where a player target comes from, PossibleTargetsValue::AcceptUnit (the target list) and EnemyPlayerValue (the PvP
// combat references), and where it is kept, InvalidTargetValue ("current target"): whether this bot, starting by the
// rules, leaves `unit` alone (neither picks nor keeps it as its target): it left its fight by its enthusiasm (WP24) and
// neither `unit` nor `unit`'s owner player attacks it (victim or selected target: the bot or its pet) from nearer than
// a flight goes (`Flee.EscapeYards`) or shoots at it from there; it answers whoever does. The same for an enemy it has
// no way to (NoteEntering, NoteNoWay), unless the bot has a real master. O(1) for a bot that leaves nobody alone
bool LeftAlone(PlayerbotAI* botAI, Unit* unit);
// PetsAction, before a stance is set on the bot's pet that nobody ordered: true while the bot has left its fight, the
// pet then stays passive and gets `react` (a ReactStates value) when the fight is over (PetStaysBack)
bool PetStaysBack(PlayerbotAI* botAI, uint8_t react);
// The "world pvp retreat" trigger (O(1), cached): the bot left its fight by its enthusiasm and an enemy player attacks
// it, so it flees (FleeAttackersAction runs from its attackers)
bool LeavesFlee(PlayerbotAI* botAI);

// --- The bot's choice (WP59; rules in PvpFlagRules.h, RaisesWilling and DropsWilling) ---

// RpgStatus::Start, on the bot's map thread: a rule bot that sets out on work or a trip (`setsOut`) while its
// enthusiasm lies above its fight line by the margin raises its flag, with no enemy player in view and not after a
// status given up for danger (`afterDanger`). One look around it at most, when all else holds
void NoteSetOut(PlayerbotAI* botAI, bool setsOut, bool afterDanger);
// UpdateFlag, every tick of a persistent bot with the switch on: a new awareness picture says whether an enemy player
// is in view (what a start counts with, StartValueAt), and once a second a grouped bot mirrors the flag of the person
// it plays with. A few compares otherwise
void NoteChoice(PlayerbotAI* botAI, Player* bot, uint32_t nowMs);
// The bot's enthusiasm and fight line, made and seeded on first use; `restored`: the value came back at login (WP60)
struct ChoiceNumbers
{
    double value = 0.0;
    double line = 0.0;
    bool restored = false;
};
ChoiceNumbers ReadChoice(PlayerbotAI* botAI);
// The whole of it (FightEnthusiasm.h), made on first use, its traits and zone as fresh as their cadence. UpdateFlag
// keeps the group fresh; only a bot whose group was never read gets it here. For PvpThreat.cpp (WP66)
BotEnthusiasm const& ReadEnthusiasm(PlayerbotAI* botAI, uint32_t nowMs);
// The bot is at an outdoor PvP objective it wants to hold, on its way to one or carries for it (true), or no longer: it
// weighs a fight lower there (JoinObjective), and with FlagReason::Objective raised it may start one. The bot's map
// thread; cheap to call every tick
void NoteObjective(PlayerbotAI* botAI, bool atObjective);
// Whether `enemy` attacks a player of the bot's side and the bot would join against it now (the entering check at any
// distance; no pick, no row, no cost). For PvpThreat.cpp (WP67a)
bool WouldJoin(PlayerbotAI* botAI, Player* enemy);

// The enthusiasm values, built once from the config at each config load (LoadConfigTables:
// startup and `.reload config`, the world thread) and swapped in whole; a map thread reads the
// ones published last. PvpTest's fighters are not here: they carry the constraint row onsight (WP.6)
void PublishConfigValues(WorldPvpConfig const& config);
EnthusiasmValues const& EnthusiasmConfigValues();
}  // namespace WorldPvp

// The PvP-kill hooks (the killed player's map thread): the death edit of a bot victim (and its memory of the killer)
// and the group death edit of the victim's bot group members on its map; a PvpEnthusiasm row each
void AddWorldPvpScripts();

#endif
