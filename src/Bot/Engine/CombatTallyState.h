/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_COMBATTALLYSTATE_H
#define _PLAYERBOT_COMBATTALLYSTATE_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

// The fight tally's state (combat-foundation CF1, CFM10): the types PlayerbotAI holds per bot. The rules (the
// classification, the packing) are in CombatTally.h, the bodies of Fight and PowerGate in CombatTally.cpp, so an edit
// of either does not recompile what includes PlayerbotAI.h.
namespace CombatTally
{
// Why PlayerbotAI::CanCastSpell said no, one byte on the bot (MEASURES §2.3); None: not asked since the engine cleared
// it, or it said yes. PowerGate and Reagents are the cast gate's (CF.77): the bot cannot pay the power or runes, or
// lacks a reagent or ammunition
enum class CastRefusal : std::uint8_t
{
    None,
    NotKnown,
    Cooldown,
    Range,
    Sight,
    Target,
    Impossible,
    PowerGate,
    Reagents,
    Held  // CF.169 (1): an area at its own centre holds a unit under a control damage breaks, a free enemy alive; or an
          // attack's area holds an idle creature (KD.7)
};

// What a gate waits for or a cast lacks (CF.77; INTERFACE §3.1, Recover names one): the core's Powers values first
// (CombatTally.h's PowerKind), then the bot's health (a spell paid with health), a reagent and ammunition
enum class Resource : std::uint8_t
{
    Mana = 0,
    Rage = 1,
    Focus = 2,
    Energy = 3,
    Happiness = 4,
    Runes = 5,
    RunicPower = 6,
    Health = 7,
    Reagent = 8,
    Ammo = 9
};

constexpr std::size_t RESOURCE_COUNT = 10;
// The resources a power gate notes: the powers and health, not a reagent or ammunition (no evidence of waiting)
constexpr std::size_t GATED_RESOURCES = 8;

// The five shares of a fight's time, in the order the rule tests them last to first
enum class Share : std::uint8_t
{
    Idle,
    Waiting,
    Reach,
    Controlled,
    Acting
};

constexpr std::size_t SHARE_COUNT = 5;

// What a stopped cast would have done (FightStops, class-combat-3 KE4a); the row's order of counts
enum class CastKind : std::uint8_t
{
    Heal,
    Summon,
    Control,
    Area,
    Bolt
};

constexpr std::size_t CAST_KIND_COUNT = 5;

constexpr std::uint32_t PERCENT = 100;

constexpr std::uint16_t NO_ROW = 0xFFFF;

// A closed fight (or a running part of one): its length and the time of each share, which sum to the length
struct Summary
{
    std::uint32_t lengthMs = 0;
    std::array<std::uint32_t, SHARE_COUNT> shareMs{};
    std::uint32_t capMs = 0;
    std::uint32_t casts = 0;
    std::uint32_t maxEnemies = 0;
    std::uint32_t groupSize = 1;
    std::uint32_t lowestHealthPct = PERCENT;
    std::uint32_t pullHealthPct = 0;
    std::uint32_t pullPowerPct = 0;
    // the combat engine ticked in the part; false is FightMore's mark (CF.31)
    bool ticked = false;
    // FightActs (CFD1, MEASURES §6.3): the idle time with the automatic attack running (a part of idle); the interrupts
    // the bot pressed and those at a target with no cast they could stop; its own casts the core cut for its own move;
    // its area hits on an enemy under a crowd control that damage breaks; its big cooldowns used; the landed and the
    // over of its heals and its pets'; the highest rank among its enemies; a big cooldown known and ready at the open
    std::uint32_t swingMs = 0;
    std::uint32_t interrupts = 0;
    std::uint32_t interruptsVain = 0;
    std::uint32_t ownMoveCuts = 0;
    std::uint32_t areaOnControlled = 0;
    std::uint32_t bigCooldowns = 0;
    std::uint64_t healLanded = 0;
    std::uint64_t healOver = 0;
    std::uint32_t topRank = 0;
    bool bigReady = false;
    // FightStops (class-combat-3 KE4a): the creatures' casts the bot's and its pet's presses stopped, by kind; of these
    // the ones by a tool of a long cooldown, and the bolts among those
    std::array<std::uint32_t, CAST_KIND_COUNT> stops{};
    std::uint32_t stopsLong = 0;
    std::uint32_t stopsLongBolt = 0;

    std::uint32_t Of(Share share) const { return shareMs[static_cast<std::size_t>(share)]; }
};

// The reads of every combat tick: health, power and the cap
struct TickReading
{
    std::uint32_t healthPct = PERCENT;
    std::uint32_t powerPct = 0;
    bool atCap = false;
    // an idle tick's automatic attack runs at the target (CF.80); the victim's rank (AwarenessRules::Rank's value)
    bool swinging = false;
    std::uint32_t rank = 0;
};

// An unmet power gate (a table row's PowerAtLeast term, the base's rage and energy triggers, the cast gate's power or
// runes): per resource, the lowest amount of a tick wins; evidence of waiting while it is recent and that resource
// still below it. Amounts are in PowerPoints' units (mana and health in percent, rage and runic power in points), a
// rune note is 1 (recency alone). Also the cast gate's last refusal per resource, for Recover (CF9f).
class PowerGate
{
public:
    // The engine's tick begins (before its triggers)
    void NewTick() { ++_tick; }

    // resource: a gated one (below GATED_RESOURCES); row: the table row whose term was unmet, NO_ROW for a base
    // trigger or the cast gate (a note without a row never erases the tick's row)
    void Note(Resource resource, std::uint32_t amount, std::uint32_t nowMs, std::uint16_t row = NO_ROW);

    // A gate of the resource noted within GATE_WINDOW_MS and points, its current value, still below the amount
    bool Unmet(Resource resource, std::uint32_t nowMs, std::uint32_t points) const;
    // The resources noted within GATE_WINDOW_MS (bit 1 << resource): the ones Unmet needs a current value for
    std::uint32_t Recent(std::uint32_t nowMs) const;

    bool NotedThisTick(Resource resource) const;
    // The amount the tick's gate of the resource asked for (the scheduler's wait for the bot's energy)
    std::uint32_t Amount(Resource resource) const;
    // The table row of this tick's lowest row note, NO_ROW without one
    std::uint16_t Row() const { return _rowTick == _tick ? _row : NO_ROW; }

    // The cast gate refused a cast for the resource (power_gate or reagents)
    void Refused(Resource resource, std::uint32_t nowMs);
    bool RefusedWithin(Resource resource, std::uint32_t nowMs, std::uint32_t windowMs) const;

private:
    struct Noted
    {
        std::uint32_t amount = 0;
        std::uint32_t atMs = 0;
        std::uint32_t tick = 0;
    };

    std::array<Noted, GATED_RESOURCES> _noted{};
    std::array<std::uint32_t, RESOURCE_COUNT> _refusedMs{};
    std::uint32_t _tick = 1;
    std::uint32_t _rowTick = 0;
    std::uint32_t _rowAmount = 0;
    std::uint16_t _refused = 0;  // bit 1 << resource: refused at least once
    std::uint16_t _row = NO_ROW;
};

// The open fight of one bot. The time from a tick to the next tick, or to the close, belongs to the earlier tick's
// share (and to the cap when that tick saw the power at its cap); the time before the first tick to the first tick's.
class Fight
{
public:
    bool IsOpen() const { return _open; }
    // Read at the enter edge: a ranged bot's reach is the spell distance, a melee bot's its melee reach
    bool Ranged() const { return _ranged; }

    // The enter edge; ignored while a fight is open
    void Open(std::uint32_t nowMs, std::uint32_t groupSize, TickReading const& pull, bool ranged);

    // A combat-engine tick of the open fight; cast: the action that ran was a spell cast. It never splits.
    void Tick(std::uint32_t nowMs, Share share, std::uint32_t enemies, bool cast, TickReading const& reading);

    // The part has lasted SPLIT_MS (one comparison; the bot's update tests it before it reads anything)
    bool SplitDue(std::uint32_t nowMs) const;

    // The bot's update (CF.32): once SplitDue, the running part returned (as Close attributes it) and the sums start
    // again, unticked, with pull as the next part's pull; else nothing
    std::optional<Summary> Split(std::uint32_t nowMs, TickReading const& pull);

    // The leave edge: the last stretch attributed (a fight without a tick is all idle), the summary returned and the
    // fight reset. The core can repeat the leave edge, so a close without an open fight returns nothing.
    std::optional<Summary> Close(std::uint32_t nowMs);

    // FightActs' acts of the open fight (CFD1), each from the bot's own map thread; ignored while no fight is open
    void NoteInterrupt(bool vain);
    void NoteStop(CastKind kind, bool longTool);
    void NoteOwnMoveCut();
    void NoteAreaOnControlled();
    void NoteBigCooldown();
    void NoteHeal(std::uint32_t landed, std::uint32_t over);
    void NoteRank(std::uint32_t rank);
    void NoteBigReady();

private:
    // The part up to nowMs: the time since the last tick to its share, a part without a tick all idle; the mark
    Summary Part(std::uint32_t nowMs);
    void Restart(std::uint32_t nowMs, std::uint32_t groupSize, TickReading const& pull);
    void Attribute(std::uint32_t nowMs);

    Summary _sums;
    std::uint32_t _startMs = 0;
    std::uint32_t _lastTickMs = 0;
    Share _lastShare = Share::Idle;
    bool _open = false;
    bool _ticked = false;
    bool _lastAtCap = false;
    bool _lastSwinging = false;
    bool _ranged = false;
};
}  // namespace CombatTally

#endif
