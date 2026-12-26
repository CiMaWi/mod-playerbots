/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_COMBATTRACE_H
#define _PLAYERBOT_COMBATTRACE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "CombatTallyState.h"
#include "Define.h"

class Action;
class Player;
class PlayerbotAI;
class Unit;

// The fight tally's edges (combat-foundation CF1, CFM2): the core's combat edges in WorldLogHooks.cpp, beside the
// bots' record. Bots only; a fight opens only while the world log is on, and its close writes the Fight pair.
namespace CombatTally
{
// enemy: the unit the core's enter edge names (combat_offengine's open row reads its entry)
void OnEnter(Player* player, Unit* enemy = nullptr);
void OnLeave(Player* player, bool logout);
// The bot's update while its fight is open (PlayerbotAI::UpdateAI, CF.32): once the part has lasted SPLIT_MS, the
// running pair, and the next part starts unticked with this update's health and power as its pull
void OnUpdate(PlayerbotAI* botAI);
// The pair Fight (version 1) + FightMore of a closed fight or a running part (outcome "running"); FightMore's bit 30
// marks a part the combat engine never ticked in
void Write(Player* player, Summary const& fight, char const* outcome);
// The executed action is a spell cast (any CastSpellAction; melee and attack are not)
bool IsCast(Action* action);
// The executed action is a move (any MovementAction)
bool IsMove(Action* action);
}  // namespace CombatTally

// The detail trace of a casttrace bot (TestConstraints::CombatTraced; tests only): world-log decision rows
// combat_action, combat_reject and combat_known, and for a spec table combat_table and combat_rows
namespace CombatTrace
{
// The words of combat_reject's reason, in this order (MEASURES §2.3)
enum class RejectReason : uint8
{
    Unknown,  // no action object for the node
    Useless,
    Vetoed,    // a multiplier took the relevance to 0 or below
    NotKnown,  // the cast test: the spell is not known
    Cooldown,
    Range,
    Sight,
    Target,
    Impossible,  // any other failed test
    Failed,
    NoPower,    // the execute failed with SPELL_FAILED_NO_POWER (the cast gate's invariant I-C1 broken)
    PowerGate,  // a table row's power term was unmet (choice = the row's action, relevance 0), or the cast gate found
                // the bot cannot pay the power or runes (relevance > 0)
    Reagents,   // the cast gate: a reagent or ammunition is missing
    Held,       // the cast gate: an area on a held enemy while one is free (CF.169 (1))
    Overlooked  // a due table row the bot does not see (Overlook.h; relevance 0): no candidate of the tick at all,
                // while one it sees and passes over has another reason or none
};

// The cast test's refusal as a reject reason (no refusal: impossible)
RejectReason ReasonOf(CombatTally::CastRefusal refusal);

// an idle, waiting or out-of-reach tick; 12 reaches a melee table's builders and final filler under the moves and
// renewals that fail above them on every tick (CFK11)
constexpr std::size_t REJECTS_PER_TICK = 12;
constexpr std::size_t REJECTS_BEFORE_ACTION = 3;  // a tick that acted: the abilities passed over
// combat_offengine's unit rows (CFM13b): a combat engine this long without a tick counts as stopped; at most this many
// units per sample
constexpr uint32 ENGINE_STALL_MS = 3000;
constexpr std::size_t UNITS_PER_SAMPLE = 8;

struct Reject
{
    std::string name;
    std::string veto;  // vetoed: the multiplier's name
    float relevance = 0.0f;
    float vetoValue = 0.0f;
    uint32 spell = 0;
    RejectReason reason = RejectReason::Unknown;
};

// The first REJECTS_PER_TICK rejected candidates of one tick, in queue order (names copied: the node goes)
struct Rejects
{
    std::array<Reject, REJECTS_PER_TICK> rows;
    std::size_t count = 0;

    void Add(PlayerbotAI* botAI, Action* action, std::string const& name, RejectReason reason, float relevance,
             std::string const& veto = {}, float vetoValue = 0.0f);
};

// Why the last cast attempt of a failed action was refused, for its reject row: `facing`, `walk_first` or `moving` with
// the value 1, or `prepare` with the core's SpellCastResult; empty when no cast was refused there
std::string FailedCause(PlayerbotAI* botAI, float& value);
// The spell id of a CastSpellAction ("spell id" of its spell), else 0
uint32 SpellOf(PlayerbotAI* botAI, Action* action);
// combat_action: an executed action, its target's kind after the execute; a cast at another unit names the unit the
// press cast at (`last spell cast`, CF.150 (1)), not a new read of the action's value
void Executed(PlayerbotAI* botAI, Action* action, float relevance, int16 row);
// The tick's unmet table power gate as a power_gate reject (before the candidates)
void AddPowerGate(PlayerbotAI* botAI, Rejects& rejects);
// combat_reject: the first limit rejects of a tick, each pair of action and reason the first time in a fight and then
// once every CombatRecord::REJECT_REPEAT_MS while it keeps meeting; swinging: the tick is "idle, swinging" (CF.80), the
// rows without a veto carry it as alt1 "swinging" = 1; skipImpossible (a controlled tick, CF.199): `impossible` rows
// are not written and do not count against the limit
void Rejected(PlayerbotAI* botAI, Rejects const& rejects, std::size_t limit, uint32 nowMs, bool swinging = false,
              bool skipImpossible = false);
// combat_reject for a due table row the bot overlooks, as often as Rejected writes a pair
void Overlooked(PlayerbotAI* botAI, std::string const& action, uint32 nowMs);
// combat_known: the bot's active class abilities, highest ranks only, each row's value the bot's level; sets the bot's
// combatKnownTraced
void Known(PlayerbotAI* botAI);
// A learned or forgotten spell or a new level: a bot's combat_known (and combat_table) is written again at its next
// traced combat tick. O(1), for any player
void KnownChanged(Player* player);
// combat_table: the table's rows and standing state, at the first traced tick (first) and after a change
void Table(PlayerbotAI* botAI, bool first);
// combat_rows: at a fight's end, per table row its ticks live and times executed, and the ticks it was due but
// overlooked where there were any (write: the part lasted 0.1 s, CF.30); clears the counts
void Rows(PlayerbotAI* botAI, bool write = true);
// combat_offengine (CF.31, MEASURES §1): a casttrace bot's open fight while its state is not BOT_STATE_COMBAT.
// open: the enter edge when the tally newly opens (fields only, no AI value: the edge can run in the core's damage
// call); still: the record's sample clock, also the size of the attackers value (Get()). choice: the state's word,
// value: the core's combat references, numbers: attackers (still), mounted, moving; ref (open): the entering enemy's
// entry (0 for a player or none).
void OffEngineOpen(PlayerbotAI* botAI, Unit* enemy);
void OffEngineStill(PlayerbotAI* botAI);
// unit (CFM13b): at the record's sample while the state is not the combat engine's or the combat engine has not ticked
// for ENGINE_STALL_MS, a row per unit the core holds the bot in a fight with (its combat references' other units, then
// the owners on its threatened-by-me list; 8 at most): the attackers value's first filter that drops it
// (CombatRecordRules::FirstDrop), each unit the first time in the fight, then once every REJECT_REPEAT_MS
void OffEngineUnits(PlayerbotAI* botAI, uint32 nowMs);
// return (CFM13b): an update of a casttrace bot with an open fight that returns before the current engine runs, any
// state; word: the return's site. Each word the first time in the fight, then once every REJECT_REPEAT_MS
void OffEngineReturn(PlayerbotAI* botAI, std::string_view word);
// cast_wait (CFM13b): the cast wait's return with the fight open; branch: yield, watch, sleep; target: the spell's
// unit target. Each spell the first time in the fight, then once every REJECT_REPEAT_MS
void OffEngineCastWait(PlayerbotAI* botAI, std::string_view branch, uint32 spellId, Unit* target, uint32 ownLeftMs);
// A tick of the current engine (Engine::DoNextAction, the flag read before its actions run): ran, an action that ran
// (ref: the spell of a cast); a candidate rejected before it with combat_reject's words. Each pair of action and reason
// the first time in the fight, then once every CombatRecord::REJECT_REPEAT_MS. Tests nothing a second time.
void OffEngineRan(PlayerbotAI* botAI, Action* action, float relevance);
// A cast the non-combat engine ran with no fight open (no other row shows it, KC.69): the same kind, reason `rest`
void OffEngineRest(PlayerbotAI* botAI, Action* action, float relevance);
void OffEngineRejected(PlayerbotAI* botAI, Action* action, std::string const& name, RejectReason reason,
                       float relevance, std::string const& veto = {}, float vetoValue = 0.0f);
// combat_hold (CF14b, CF.142): the crowd-control pick passed a unit over. choice: the first failing test's word
// (ControlRules::WordName), reason: the tool (the pick's spell name), value: the fight's danger, alternatives: spell
// (the tool's id), guid (the unit's counter, 0 for none), and beside `cast` the cast test's combat_reject word = 1
// where the test named a refusal; ref: the unit's entry as the off-engine unit row writes it (0 for a player or none;
// the `danger` row names no unit). Each tool, unit and word the first time in the fight, then once every
// REJECT_REPEAT_MS. combat_relieve (CF14d, CF.152 (2)): relieve's pick passed a unit over, the same layout and cadence
// (value 0: relieve reads no danger)
enum class PassRow : std::uint8_t
{
    Hold,
    Relieve
};
void Hold(PlayerbotAI* botAI, std::string_view word, std::string_view tool, uint32 spellId, Unit* unit, float danger,
          CombatTally::CastRefusal refusal, PassRow row = PassRow::Hold);
}  // namespace CombatTrace

#endif
