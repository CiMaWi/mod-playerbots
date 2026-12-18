/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CONTROLRULES_H
#define _PLAYERBOT_CONTROLRULES_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

// The crowd-control hold (combat-foundation CF14b, CF.139 to CF.142, I-CC1 to I-CC3), free of core objects so
// tests/control-rules-selftest.cpp proves it offline: the tests a unit passes before a bot holds it, in one fixed
// order whose first failing word is the trace's reason; the pick among the units due; the pure parts of the one
// control test the door, the picks, the area veto and the free-enemy bit share.
namespace ControlRules
{
// The fight's danger from which a bot holds an extra enemy (design 2.4), and the health above which it does
constexpr float DANGER_BAR = 0.4f;
constexpr float HEALTH_BAR = 65.0f;

// The first failing test, in this order; None: the unit is due. Target is no candidate (nothing is written for it).
// The trace's words are the lower-case names, without Target and None
enum class Word : std::uint8_t
{
    None,
    Target,
    Danger,
    Immune,
    Cast,
    Health,
    Tank,
    Pack,
    Controlled,
    Dr,
    Claimed,
    Dot
};

// The unit's diminishing-returns step for the tool's group (the core's DiminishingLevels)
enum class DrStep : std::uint8_t
{
    Full,
    Half,
    Quarter,
    Immune
};

// What the wiring reads for one unit and one tool. A field a test does not reach need not be read.
struct HoldInput
{
    bool marked = false;    // the master's mark (`rti cc target`) is on the unit
    bool isTarget = false;  // the unit is the bot's target
    float danger = 0.0f;    // the fight's, the higher of the bot's and the group's
    bool lands = true;      // the tool's control effects are not immune on the unit (a trap: true)
    bool castOk = true;     // the cast test (range, cooldown, power, creature type)
    float healthPct = 100.0f;
    bool heldByTank = false;   // see HeldByTank
    bool inPack = false;       // see InPackMiddle
    bool controlled = false;   // see ControlBlocks
    DrStep dr = DrStep::Full;  // a tool without a group: Full
    bool claimed = false;      // a seen live Control claim of another bot on the unit, any control
    bool toolBreaks = false;   // damage breaks what the tool puts on the unit
    bool dot = false;          // a periodic damage aura on the unit, whoever cast it
};

// CF.140's order. A marked unit skips the danger and the reasons (health, tank, pack), never a check.
// The danger bar is the fight's, so it is tested before the unit's own tests; an unmarked unit under it
// reads `Danger`
inline Word HoldDue(HoldInput const& in)
{
    if (in.isTarget && !in.marked)
        return Word::Target;
    if (!in.marked && !(in.danger >= DANGER_BAR))
        return Word::Danger;
    if (!in.lands)
        return Word::Immune;
    if (!in.castOk)
        return Word::Cast;
    if (!in.marked)
    {
        if (!(in.healthPct > HEALTH_BAR))
            return Word::Health;
        if (in.heldByTank)
            return Word::Tank;
        if (in.inPack)
            return Word::Pack;
    }
    if (in.controlled)
        return Word::Controlled;
    if (in.dr == DrStep::Quarter || in.dr == DrStep::Immune)
        return Word::Dr;
    if (in.claimed)
        return Word::Claimed;
    if (in.toolBreaks && in.dot)
        return Word::Dot;
    return Word::None;
}

// The trace's word, "" for None and Target (nothing is written)
inline char const* WordName(Word word)
{
    switch (word)
    {
        case Word::Danger:
            return "danger";
        case Word::Immune:
            return "immune";
        case Word::Cast:
            return "cast";
        case Word::Health:
            return "health";
        case Word::Tank:
            return "tank";
        case Word::Pack:
            return "pack";
        case Word::Controlled:
            return "controlled";
        case Word::Dr:
            return "dr";
        case Word::Claimed:
            return "claimed";
        case Word::Dot:
            return "dot";
        default:
            return "";
    }
}

// Held by a tank: the unit's victim is a player of the bot's group, not the bot, who is a tank. Alone never;
// a pet is no tank
inline bool HeldByTank(bool grouped, bool victimIsGroupPlayer, bool victimIsBot, bool victimIsTank)
{
    return grouped && victimIsGroupPlayer && !victimIsBot && victimIsTank;
}

// The pack's middle (the old `aoe count` skip): more than 2 round the area position and the unit within the radius
inline bool InPackMiddle(std::uint32_t aoeCount, float distanceToPosition, float radius)
{
    return aoeCount > 2 && distanceToPosition <= radius;
}

// A control on the unit that blocks this one: its time left is more than the tool's cast time ("the one on it ends
// as this lands"); an instant tool needs a free unit; an aura without an end (timeLeftMs < 0) always blocks.
// Only the stun, fear, confuse, charm and banish auras count: the wiring passes the longest such
inline bool ControlBlocks(bool present, std::int32_t timeLeftMs, std::uint32_t castTimeMs)
{
    if (!present)
        return false;
    if (castTimeMs == 0 || timeLeftMs < 0)
        return true;
    return timeLeftMs > static_cast<std::int32_t>(castTimeMs);
}

// The pick among the units that are due: the mark; else the first one lacking a tank or a damage dealer among its
// attackers; else the one farthest from the group's tanks (the first found on a tie); alone the first found
struct Due
{
    bool marked = false;
    bool lacksRole = false;
    float tankDistance = 0.0f;
};

constexpr std::size_t NO_PICK = static_cast<std::size_t>(-1);

inline std::size_t Pick(std::span<Due const> due, bool grouped)
{
    if (due.empty())
        return NO_PICK;
    for (std::size_t i = 0; i < due.size(); ++i)
        if (due[i].marked)
            return i;
    if (!grouped)
        return 0;
    for (std::size_t i = 0; i < due.size(); ++i)
        if (due[i].lacksRole)
            return i;
    std::size_t best = 0;
    for (std::size_t i = 1; i < due.size(); ++i)
        if (due[i].tankDistance > due[best].tankDistance)
            best = i;
    return best;
}

// The aura kinds the core's break-by-damage test knows (Unit::HasBreakableByDamageAuraType)
enum class AuraKind : std::uint8_t
{
    Other,
    Confuse,
    Fear,
    Stun,
    Root,
    Transform
};

// One effect of a spell as the break test reads it
struct EffectKind
{
    bool applies = false;  // applies an aura
    AuraKind kind = AuraKind::Other;
};

// Damage breaks what the spell puts on a unit: an effect applies one of the five kinds and the spell's aura
// interrupt flags hold take-damage (CF.141 (2)). A claimed stun or a capped fear that damage does not break is no
// control to spare
inline bool ControlBreaks(std::array<EffectKind, 3> const& effects, bool interruptsOnDamage)
{
    if (!interruptsOnDamage)
        return false;
    for (EffectKind const& e : effects)
        if (e.applies && e.kind != AuraKind::Other)
            return true;
    return false;
}

// Whether the shared test reads the claims at all: a unit without a breaking aura and a grouped bot (O(1) in the
// common case)
inline bool ReadsClaims(bool auraBreakable, bool grouped) { return !auraBreakable && grouped; }

// The shared control test (CF.141 (1), I-CC2, I-CC3): the core's aura test, or a seen live Control claim of another
// bot whose spell damage breaks. No claim: the core's answer
inline bool ControlledBy(bool auraBreakable, bool grouped, bool claimBreaks)
{
    return auraBreakable || (grouped && claimBreaks);
}
}  // namespace ControlRules

#endif
