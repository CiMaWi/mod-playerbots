/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_COMBATRECORD_H
#define _PLAYERBOT_COMBATRECORD_H

#include <array>
#include <atomic>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <mutex>

#include "CombatKinds.h"
#include "CombatRecordRules.h"
#include "CombatTallyState.h"

class Player;
class PlayerbotAI;
class Spell;
class SpellInfo;
class Unit;

namespace CastBreak
{
enum class Reason : std::uint8_t;
}

namespace CombatTally
{
enum class Share : std::uint8_t;
}

// The combat record of a casttrace bot (combat-foundation, MEASURES §1-§3): its per-bot block, kept on PlayerbotAI
// (combatRecord) and, while the bot carries the constraint, in the record's registry, which the hooks of
// CombatRecord.cpp (any map thread) search by the bot's guid. Every hook returns after one relaxed load (Any) while
// no traced bot is online.
namespace CombatRecord
{
constexpr std::size_t REJECT_MARKS = 256;
constexpr std::uint32_t REJECT_REPEAT_MS = 10000;
constexpr std::uint64_t DECIDED = std::uint64_t{1} << 32;

// Online bots carrying casttrace (the registry's size)
inline std::atomic<std::uint32_t> Traced{0};
inline bool Any() { return Traced.load(std::memory_order_relaxed) != 0; }

struct State
{
    // combat_reject: when a pair of action and reason last wrote its row in this fight, by hash; two pairs on one
    // mark share a row. The bot's own thread only.
    std::array<std::uint32_t, REJECT_MARKS> rejectMs{};
    std::bitset<REJECT_MARKS> rejectSeen;
    // in the registry (the bot's own thread only)
    bool tracked = false;
    // the rows' bot (its guid's counter, WorldLog::Decision by key): set before the registry holds the block, so a
    // hook on another map thread never reads a Player that may be logging out
    std::uint32_t key = 0;

    // a hook on another map thread fills the table, the bot's fight end writes and clears it
    std::mutex lock;
    CombatRecordRules::DealtTable dealt;
    // CF.237: the bot's latest trap lays (its cast hook writes, a damage hook on any map thread reads; under lock)
    CombatRecordRules::Lays lays{};

    // combat_sample: the self rows' clock and the damage table's taken at the last self row (the bot's own thread)
    CombatKinds::SampleClock sample;
    std::uint64_t takenAtSample = 0;
    // the share of the bot's last combat tick (the engine does not tick during a cast; the self row reads this)
    CombatTally::Share lastShare{};
    // an idle last tick's automatic attack ran at the target ("idle, swinging", CF.80)
    bool lastSwinging = false;
    // why the action's cast waits, in PlayerbotAI::CastSpell before the core is asked (combat_reject's `failed` rows
    // name it: facing, walk_first, moving); null when it did not wait. The bot's own thread only
    char const* castWait = nullptr;
    // the combat engine's last traced tick, or the fight's open before it (combat_offengine's unit and return rows)
    std::uint32_t combatTickMs = 0;
    // CF.248: the end of the bot's last decision (DECIDED | getMSTime(), 0 none): its update writes, a damage hook on
    // any map thread reads
    std::atomic<std::uint64_t> decision{0};

    void NewFight() { rejectSeen.reset(); }

    // The first time a pair meets in a fight, then once every REJECT_REPEAT_MS while it keeps meeting
    bool RejectDue(std::size_t hash, std::uint32_t nowMs)
    {
        std::size_t const mark = hash % REJECT_MARKS;
        if (rejectSeen[mark] && nowMs - rejectMs[mark] < REJECT_REPEAT_MS)
            return false;

        rejectSeen[mark] = true;
        rejectMs[mark] = nowMs;
        return true;
    }
};

// The bot's block, made on first use (traced bots only)
State& StateOf(PlayerbotAI* botAI);
// A cast of the bot waits (State::castWait), or an action is about to run (null); a bot with no block keeps nothing
void NoteCastWait(PlayerbotAI* botAI, char const* why);
// casttrace's apply (repeated every tick, so a no-op once tracked) and undo; a logout drops the bot too
void Track(Player* bot);
void Untrack(Player* bot);
// A logout: the open fight's end (Fight pair, then the damage rows), then Untrack
void OnLogout(Player* bot);
// The fight's end (CombatTally::OnLeave, after the Fight pair): the combat_dealt rows (written: it lasted 0.1 s,
// CF.30), then the table is cleared
void WriteDealt(Player* bot, State& state, bool written = true);
// A traced bot's combat tick (Engine::DoNextAction): keeps the tick's share and idle split for the self row
void OnTick(PlayerbotAI* botAI, CombatTally::Share share, bool swinging);
// A traced bot's update while its fight is open (PlayerbotAI::UpdateAI, also through its casts, when the engine does
// not tick): the sample rows once a second (self, enemy, stack, pet; MEASURES §1), and combat_offengine's still row
// while the bot's state is not the combat engine's
void OnUpdate(PlayerbotAI* botAI, std::uint32_t nowMs);
// A traced bot's fight opens (CombatTally::OnEnter): the state at the pull (pull, has, weapon); the clock starts
void OnEnter(PlayerbotAI* botAI, std::uint32_t nowMs);

// combat_known's numbers of a spell for the bot: kinds (CombatKinds::Classify of its spell data), cd (seconds),
// cost (points)
struct Known
{
    std::uint32_t kinds = 0;
    float cd = 0.0f;
    std::uint32_t cost = 0;
};
Known KnownOf(Player* bot, SpellInfo const* info);
// A unit's power as a player reads it (CombatKinds::Points of its own power kind)
std::uint32_t PowerOf(Unit const* unit);

// The game's answer whether an interrupt can stop the caster's cast of the spell (CombatRecordRules::CanStop; a
// channelled spell by its channel flag)
bool CanStop(Unit const* caster, SpellInfo const* info);
// The unit casts (in its cast time) or channels now a spell an interrupt can stop
bool CastStoppable(Unit const* unit);
// A big cooldown (CFD1, CombatTally::BigByRecovery) a fight can use: not passive, not barred from combat, not a trade
// skill, an item's creation or a teleport
bool BigCooldown(SpellInfo const* info);
// The bot knows a big cooldown that is ready: a walk over its spells, once at a fight's open
bool BigCooldownReady(Player* bot);
// A unit's rank as awareness reads it (AwarenessRules::Rank's value); a player or no unit is Normal (0)
std::uint32_t RankOf(Unit const* unit);

// CF.247, CF.246 (2): a traced bot's press through PlayerbotAI::CastSpell, read before the Spell's prepare (the gate's
// reading, before an instant spell's hits) and written after SPELL_CAST_OK: the trap's lay stamp (CF.237), the `area`
// row (CF.239) and, at a unit target under a control damage breaks, the `held_press` row
struct Press
{
    bool due = false;
    std::uint32_t spell = 0;
    std::uint32_t trap = 0;
    // the gate's stored bits (AttackersValue::StoredBits)
    bool held = false;
    bool freeBit = false;
    // the area the gate places, the held attacker nearest its centre, the gate's verdict (the free bit and a held unit
    // its search found, CF.300 (4))
    bool area = false;
    bool refuses = false;
    std::uint32_t nearest = 0;
    float dist = 0.0f;
    float radius = 0.0f;
    float leeway = 0.0f;
    float size = 0.0f;
    // the unit target under a control damage breaks, and the rule's facts about it now
    std::uint32_t heldUnit = 0;
    bool usesTime = false;
    bool ordered = false;
    bool refused = false;
    std::uint8_t engine = 0;
    // CF.300 (4): the held units the cast gate's own search of the area finds (the `area_unit` rows)
    struct AreaUnit
    {
        std::uint32_t unit = 0;
        float dist = 0.0f;
        float reach = 0.0f;
        std::uint8_t refusal = 0;
        std::uint8_t in = 0;
        std::uint8_t victim = 0;
    };
    std::array<AreaUnit, 4> areaUnits{};
    std::uint8_t areaUnitCount = 0;
};
// point: the press's place (x, y, z) when it has no unit target
Press PressBefore(PlayerbotAI* botAI, SpellInfo const* info, Unit* target, float const* point);
void PressDone(PlayerbotAI* botAI, Press const& press);
// CF.246 (2) ii: a traced bot's attack start (AttackAction::Attack) at a unit under a control damage breaks
void AttackTrace(PlayerbotAI* botAI, Unit* unit);
// CF.246 (2) i: beside the engine rule's `wait` row of a traced bot, one row per unit of its facts and one of the bot
void WaitUnitRow(PlayerbotAI* botAI, Unit* unit, char const* refusal, float distance);
void WaitBotRow(PlayerbotAI* botAI);
// CF.248: a traced bot's decision ended (after the current engine's DoNextAction)
void NoteDecision(PlayerbotAI* botAI);

// The bot stops its own cast (CF11, I-C6): its stopped row has by_self 1 and the reason (CastBreakRules.h). Every stop
// the code names goes through here; any other stop of its own cast inside its own update (OwnUpdate) is `other`. A
// spell in flight is never stopped
void StopOwnCast(Player* bot, Spell* spell, CastBreak::Reason why);
// The generic and the channelled spell (a reaction's break; the automatic attack runs on)
void StopOwnCasts(Player* bot, CastBreak::Reason why);

// The bot's own update on this thread (PlayerbotAI::UpdateAI): a stop of its own cast inside it is its own
class OwnUpdate
{
public:
    explicit OwnUpdate(Unit const* bot);
    ~OwnUpdate();
    OwnUpdate(OwnUpdate const&) = delete;
    OwnUpdate& operator=(OwnUpdate const&) = delete;

private:
    Unit const* previous;
};
}  // namespace CombatRecord

#endif
