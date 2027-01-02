/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GROUPCLAIMS_H
#define _PLAYERBOT_GROUPCLAIMS_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "CombatRecordRules.h"
#include "CombatTallyState.h"
#include "SplitMix64.h"

// The group's claims (combat-foundation CF15, CF.125), free of core objects so tests/group-claims-selftest.cpp proves
// them offline: a press's claim by its effect, a bot's claims and goals, a reader's stable miss, which cast a tool
// stops and which cast it takes first.
namespace GroupClaims
{
// The core's numbers (SPELL_EFFECT_*, SPELL_AURA_*; the wiring static_asserts them where the core is included)
constexpr std::uint32_t EFFECT_APPLY_AURA = 6;
constexpr std::uint32_t EFFECT_DISPEL = 38;
constexpr std::uint32_t EFFECT_INTERRUPT_CAST = 68;
constexpr std::uint32_t EFFECT_ATTACK_ME = 114;
constexpr std::uint32_t AURA_MOD_CONFUSE = 5;
constexpr std::uint32_t AURA_MOD_CHARM = 6;
constexpr std::uint32_t AURA_MOD_FEAR = 7;
constexpr std::uint32_t AURA_MOD_TAUNT = 11;
constexpr std::uint32_t AURA_MOD_STUN = 12;
constexpr std::uint32_t AURA_MOD_ROOT = 26;
constexpr std::uint32_t AURA_MOD_SILENCE = 27;

// Six: a control's claim may last as long as the control (PvP targets VG6), beside an interrupt, a dispel and a taunt
constexpr std::size_t SLOTS = 6;
// A goal not confirmed for this long is no longer one
constexpr std::uint32_t INTENT_KEEP_MS = 3000;
// The same goal taken up again so soon after it ran out is the old one: a long cast confirms nothing
constexpr std::uint32_t INTENT_GAP_MS = 5000;
// A claim lasts the press's cast time and this
constexpr std::uint32_t CLAIM_MARGIN_MS = 1000;
// A cast this long, or a channel, ranks as long
constexpr std::uint32_t LONG_CAST_MS = 2000;
// Tuning: what a cast must have left beyond the press's own cast time for the press to land in it
constexpr std::uint32_t LAND_MARGIN_MS = 250;
// Tuning: a heal's target below this health % is hurt
constexpr std::uint32_t HURT_PCT = 80;
constexpr std::uint64_t MISS_SALT = 0x6A09E667F3BCC909ULL;

enum class Kind : std::uint8_t
{
    None = 0,
    Interrupt,
    Control,
    Dispel,
    Taunt
};

// What a claim is about: Interrupt a cast (its unit, spell and start), Control and Taunt a unit, Dispel a unit's
// dispel type. A reader asks by the current key, so a claim on a cast that ended matches nothing.
struct Key
{
    Kind kind = Kind::None;
    std::uint64_t unit = 0;
    std::uint32_t spell = 0;  // the cast's spell (Interrupt) or the dispel type (Dispel)
    std::uint32_t start = 0;  // the cast's start (Interrupt)

    constexpr bool operator==(Key const&) const = default;
};

constexpr Key CastKey(std::uint64_t unit, std::uint32_t spell, std::uint32_t start)
{
    return Key{Kind::Interrupt, unit, spell, start};
}

constexpr Key UnitKey(Kind kind, std::uint64_t unit) { return Key{kind, unit, 0, 0}; }

constexpr Key DispelKey(std::uint64_t unit, std::uint32_t dispelType) { return Key{Kind::Dispel, unit, dispelType, 0}; }

inline std::uint64_t KeyHash(Key const& key)
{
    std::uint64_t const head = SplitMix64(key.unit ^ (static_cast<std::uint64_t>(key.kind) << 56));
    return SplitMix64(head ^ (static_cast<std::uint64_t>(key.spell) << 32) ^ key.start);
}

// Wrap-safe on the server's millisecond clock
constexpr bool Live(std::uint32_t endMs, std::uint32_t nowMs) { return static_cast<std::int32_t>(endMs - nowMs) > 0; }

constexpr std::uint32_t EndOf(std::uint32_t nowMs, std::uint32_t castMs) { return nowMs + castMs + CLAIM_MARGIN_MS; }

struct Claim
{
    Key key;
    std::uint32_t spellId = 0;  // the press's spell, so a reader can ask what it does
    std::uint32_t endMs = 0;
};

// What a bot is after, as its mates see it (PvP targets VG6): one goal of a kind at a time, beside the claims of its
// presses, so neither ever takes the other's place
enum class Intent : std::uint8_t
{
    Target = 0,  // the enemy it fights
    Burst,       // the enemy it spends a big cooldown on
    Protect,     // the mate it protects (plan VR)
    Retreat,     // it breaks off (plan VR)
    Hold,        // the enemy healer it goes to hold (SetupRules.h)
    Count
};

enum class IntentEnd : std::uint8_t
{
    None = 0,    // it runs, or it ran out
    Reached,     // done
    Impossible,  // it cannot be done any more
    Dropped      // something else matters more
};

struct Goal
{
    bool set = false;
    std::uint64_t unit = 0;  // 0 for a goal without one (Retreat)
    std::uint32_t sinceMs = 0;
    std::uint32_t endMs = 0;
    IntentEnd end = IntentEnd::None;
};

// One bot's claims, written only by its own presses (one map, one thread: no lock). Nothing clears a claim: it ends
// with its time or no longer matches the current key.
class Store
{
public:
    // A press that started: the same key again renews its claim; else an empty or ended slot, else the one ending first
    void Write(Key const& key, std::uint32_t spellId, std::uint32_t nowMs, std::uint32_t castMs)
    {
        if (key.kind == Kind::None)
            return;

        std::size_t slot = 0;
        bool found = false;
        for (std::size_t i = 0; i < SLOTS && !found; ++i)
            if (_slots[i].key == key)
            {
                slot = i;
                found = true;
            }
        for (std::size_t i = 0; i < SLOTS && !found; ++i)
            if (_slots[i].key.kind == Kind::None || !Live(_slots[i].endMs, nowMs))
            {
                slot = i;
                found = true;
            }
        if (!found)
            for (std::size_t i = 1; i < SLOTS; ++i)
                if (static_cast<std::int32_t>(_slots[i].endMs - _slots[slot].endMs) < 0)
                    slot = i;

        _slots[slot] = Claim{key, spellId, EndOf(nowMs, castMs)};
    }

    Claim const* Find(Key const& key, std::uint32_t nowMs) const
    {
        for (Claim const& claim : _slots)
            if (claim.key.kind != Kind::None && claim.key == key && Live(claim.endMs, nowMs))
                return &claim;
        return nullptr;
    }

    // The live claims of a kind on a unit, whatever their cast or dispel type
    template <typename Visit>
    void ForEachOn(Kind kind, std::uint64_t unit, std::uint32_t nowMs, Visit&& visit) const
    {
        for (Claim const& claim : _slots)
            if (claim.key.kind == kind && kind != Kind::None && claim.key.unit == unit && Live(claim.endMs, nowMs))
                visit(claim);
    }

    // The live claims of a kind, whatever their unit (the shared control test's list, CF.141 (4))
    template <typename Visit>
    void ForEachLive(Kind kind, std::uint32_t nowMs, Visit&& visit) const
    {
        for (Claim const& claim : _slots)
            if (claim.key.kind == kind && kind != Kind::None && Live(claim.endMs, nowMs))
                visit(claim);
    }

    // A goal begun or confirmed: it lasts for keepMs more, never shorter than before. The same unit keeps its start,
    // another one replaces it.
    // True when it is a new goal
    bool WriteIntent(Intent intent, std::uint64_t unit, std::uint32_t nowMs, std::uint32_t keepMs = INTENT_KEEP_MS)
    {
        if (!unit && intent != Intent::Retreat)
            return false;
        Goal& goal = _goals[static_cast<std::size_t>(intent)];
        bool const same = goal.set && goal.unit == unit && goal.end == IntentEnd::None &&
                          Live(goal.endMs + INTENT_GAP_MS, nowMs);
        std::uint32_t const endMs = nowMs + keepMs;
        if (!same)
            goal = Goal{true, unit, nowMs, endMs, IntentEnd::None};
        else if (static_cast<std::int32_t>(endMs - goal.endMs) > 0)
            goal.endMs = endMs;
        return !same;
    }

    void EndIntent(Intent intent, IntentEnd why) { _goals[static_cast<std::size_t>(intent)].end = why; }

    // The running goal of a kind, nullptr when it has none
    Goal const* IntentOf(Intent intent, std::uint32_t nowMs) const
    {
        Goal const& goal = _goals[static_cast<std::size_t>(intent)];
        return goal.set && goal.end == IntentEnd::None && Live(goal.endMs, nowMs) ? &goal : nullptr;
    }

private:
    std::array<Claim, SLOTS> _slots{};
    std::array<Goal, static_cast<std::size_t>(Intent::Count)> _goals{};
};

// Whether a reader misses another's claim: the skill layer's notice miss chance (the claim's kind is its category),
// one draw per reader and key from a hash (no flicker). Never for a taunt or an exempt bot.
inline bool Misses(std::uint64_t reader, Key const& key, std::uint32_t missPercent, bool exempt)
{
    if (exempt || key.kind == Kind::Taunt || !missPercent)
        return false;
    return SplitMix64((reader << 32) ^ KeyHash(key) ^ MISS_SALT) % 100 < missPercent;
}

// The same draw for a mate's goal: once per reader, mate and goal, whatever its upkeep
inline bool MissesGoal(std::uint64_t reader, std::uint64_t mate, Intent intent, Goal const& goal,
                       std::uint32_t missPercent, bool exempt)
{
    if (exempt || !missPercent)
        return false;
    std::uint64_t const about = SplitMix64(goal.unit ^ (static_cast<std::uint64_t>(intent) << 56)) ^ goal.sinceMs;
    return SplitMix64((reader << 32) ^ mate ^ SplitMix64(about) ^ MISS_SALT) % 100 < missPercent;
}

// Whether the reader sees a live claim on the key among the stores of the other bots of its group on its map
inline bool Seen(std::span<Store const* const> others, Key const& key, std::uint64_t reader, std::uint32_t missPercent,
                 bool exempt, std::uint32_t nowMs)
{
    for (Store const* store : others)
        if (store && store->Find(key, nowMs))
            return !Misses(reader, key, missPercent, exempt);
    return false;
}

// The generic reader: the spell of a seen live claim of a kind on a unit, 0 for none
inline std::uint32_t SeenOn(std::span<Store const* const> others, Kind kind, std::uint64_t unit, std::uint64_t reader,
                            std::uint32_t missPercent, bool exempt, std::uint32_t nowMs)
{
    std::uint32_t spell = 0;
    for (Store const* store : others)
        if (store && !spell)
            store->ForEachOn(kind, unit, nowMs,
                             [&](Claim const& claim)
                             {
                                 if (!spell && !Misses(reader, claim.key, missPercent, exempt))
                                     spell = claim.spellId;
                             });
    return spell;
}

// Whether the reader sees a live claim of a kind on a unit that the test accepts (the Dispel reader's: the claim's
// spell removes the type asked for, CF.281 (1))
template <typename Accept>
bool SeenWhere(std::span<Store const* const> others, Kind kind, std::uint64_t unit, std::uint64_t reader,
               std::uint32_t missPercent, bool exempt, std::uint32_t nowMs, Accept&& accept)
{
    bool seen = false;
    for (Store const* store : others)
        if (store && !seen)
            store->ForEachOn(kind, unit, nowMs,
                             [&](Claim const& claim)
                             {
                                 if (!seen && accept(claim) && !Misses(reader, claim.key, missPercent, exempt))
                                     seen = true;
                             });
    return seen;
}

// One effect of a press's spell; lands: the unit is not immune to it (the core's IsImmunedToSpellEffect)
struct Effect
{
    std::uint32_t effect = 0;
    std::uint32_t aura = 0;
    std::int32_t misc = 0;
    bool lands = false;
};

// The spell's three effects and the core's extra interrupt
using Effects = std::array<Effect, 4>;
constexpr std::size_t EXTRA_EFFECT = 3;

// The core's extra interrupt (class-combat-3 KE4a): a spell with the attribute casts it on a creature whatever its own
// effects do, so a creature immune to the stun is stopped all the same. immune: the creature is immune to the extra
// interrupt itself. A player's pet is left out: fights against players stay as they are
constexpr Effect ExtraInterrupt(bool causesInterrupt, bool creature, bool immune)
{
    if (!causesInterrupt || !creature || immune)
        return Effect{};
    return Effect{EFFECT_INTERRUPT_CAST, 0, 0, true};
}

// The cast a unit runs, as the core holds it
struct Cast
{
    bool running = false;
    bool channel = false;
    std::uint32_t spell = 0;
    std::uint32_t start = 0;
    std::uint32_t interruptFlags = 0;
    std::uint32_t channelInterruptFlags = 0;
    std::uint32_t preventionType = 0;
    bool interruptImmune = false;  // the caster immune to the interrupt mechanic
};

constexpr bool IsControlAura(std::uint32_t aura)
{
    return aura == AURA_MOD_STUN || aura == AURA_MOD_FEAR || aura == AURA_MOD_CONFUSE || aura == AURA_MOD_CHARM ||
           aura == AURA_MOD_ROOT || aura == AURA_MOD_SILENCE;
}

// Whether a tool stops a running cast (I-FP9): an interrupt effect by CanStop; a silence a cast the core's silence
// stops (its prevention type); a stun any cast, as the core's stun stops every cast of its unit
constexpr bool Stops(Effects const& tool, Cast const& cast)
{
    if (!cast.running)
        return false;
    for (Effect const& e : tool)
    {
        if (e.effect == EFFECT_INTERRUPT_CAST && e.lands &&
            CombatRecordRules::CanStop(cast.channel, cast.interruptFlags, cast.channelInterruptFlags,
                                       cast.preventionType, cast.interruptImmune))
            return true;
        if (e.effect != EFFECT_APPLY_AURA)
            continue;
        if (e.aura == AURA_MOD_STUN && e.lands)
            return true;
        if (e.aura == AURA_MOD_SILENCE && e.lands && cast.preventionType == CombatRecordRules::PREVENTION_SILENCE)
            return true;
    }
    return false;
}

// A press that started, at its unit (0: an area) and that unit's cast
struct Press
{
    std::uint64_t unit = 0;
    bool enemy = false;
    Effects effects{};
    Cast cast{};
    bool late = false;      // the cast was over before the press (CastWatch): claimed, but nothing was stopped
    bool creature = false;  // the unit is a creature no player owns or charms
    bool picked = false;    // the unit is the tool's interrupt pick (read only for a long tool)
};

// Whether a press's claim counts as a stopped cast (FightStops; class-combat-3 KE4a): a creature's, still running
constexpr bool CountsStop(Kind kind, Press const& press)
{
    return kind == Kind::Interrupt && press.creature && !press.late;
}

// A press's claim by its effect (CF.125): it stops the unit's cast, else puts a control on it, else dispels, else
// taunts an enemy; a press with no unit, or that does none of these, claims nothing (kind None)
constexpr Key Classify(Press const& press)
{
    if (!press.unit)
        return Key{};
    if (Stops(press.effects, press.cast))
        return CastKey(press.unit, press.cast.spell, press.cast.start);
    for (Effect const& e : press.effects)
        if (e.effect == EFFECT_APPLY_AURA && e.lands && IsControlAura(e.aura))
            return UnitKey(Kind::Control, press.unit);
    for (Effect const& e : press.effects)
        if (e.effect == EFFECT_DISPEL && e.lands)
            return DispelKey(press.unit, static_cast<std::uint32_t>(e.misc));
    for (Effect const& e : press.effects)
        if (press.enemy && e.lands &&
            (e.effect == EFFECT_ATTACK_ME || (e.effect == EFFECT_APPLY_AURA && e.aura == AURA_MOD_TAUNT)))
            return UnitKey(Kind::Taunt, press.unit);
    return Key{};
}

// A seen live claim of a silence on the unit. Its kind tells only what the press met, a cast it stopped or none
// (Classify), so who spends a silence on a healer looks at both. `silences(spellId)`: the claim's spell is one
template <typename Silences>
bool SeenSilence(std::span<Store const* const> others, std::uint64_t unit, std::uint64_t reader,
                 std::uint32_t missPercent, bool exempt, std::uint32_t nowMs, Silences&& silences)
{
    bool seen = false;
    for (Kind const kind : {Kind::Interrupt, Kind::Control})
        for (Store const* store : others)
            if (store && !seen)
                store->ForEachOn(
                    kind, unit, nowMs, [&](Claim const& claim)
                    { seen = seen || (silences(claim.spellId) && !Misses(reader, claim.key, missPercent, exempt)); });
    return seen;
}

// An attacker's cast in the tool's range, as one value per tool weighs it
struct Candidate
{
    bool stoppable = false;  // Stops(tool, the cast)
    bool claimed = false;    // a seen Interrupt claim on its key
    std::uint32_t leftMs = 0;
    std::uint32_t castMs = 0;
    bool channel = false;
    bool area = false;
    bool heal = false;
    std::uint32_t healTargetPct = 100;  // the health % of the heal's target
    bool control = false;               // a control on one of ours
    bool summon = false;
    bool creature = false;  // the caster is a creature no player controls
    bool botTarget = false;
};

constexpr bool EnoughLeft(std::uint32_t leftMs, std::uint32_t pressCastMs)
{
    return leftMs >= pressCastMs + LAND_MARGIN_MS;
}

// What a cast does, the first that holds (FightStops; class-combat-3 KE4a)
constexpr CombatTally::CastKind KindOf(bool heal, bool summon, bool control, bool area)
{
    using CombatTally::CastKind;
    return heal      ? CastKind::Heal
           : summon  ? CastKind::Summon
           : control ? CastKind::Control
           : area    ? CastKind::Area
                     : CastKind::Bolt;
}

// A heal on a hurt enemy or a control on one of ours, of a creature also a summon or an area; then a long cast, a
// channel or a player's area; then the rest
constexpr int Rank(Candidate const& c)
{
    if ((c.heal && c.healTargetPct < HURT_PCT) || c.control || (c.creature && (c.summon || c.area)))
        return 2;
    if (c.castMs >= LONG_CAST_MS || c.channel || c.area)
        return 1;
    return 0;
}

// The cast a tool takes: one it stops, with enough left, no seen claim; the best rank, then the bot's target, then the
// cast that ends first. -1 for none.
constexpr int Pick(std::span<Candidate const> casts, std::uint32_t pressCastMs)
{
    int best = -1;
    for (std::size_t i = 0; i < casts.size(); ++i)
    {
        Candidate const& c = casts[i];
        if (!c.stoppable || c.claimed || !EnoughLeft(c.leftMs, pressCastMs))
            continue;
        if (best < 0)
        {
            best = static_cast<int>(i);
            continue;
        }
        Candidate const& b = casts[static_cast<std::size_t>(best)];
        if (Rank(c) != Rank(b))
        {
            if (Rank(c) > Rank(b))
                best = static_cast<int>(i);
            continue;
        }
        if (c.botTarget != b.botTarget)
        {
            if (c.botTarget)
                best = static_cast<int>(i);
            continue;
        }
        if (c.leftMs < b.leftMs)
            best = static_cast<int>(i);
    }
    return best;
}
}  // namespace GroupClaims

#endif
