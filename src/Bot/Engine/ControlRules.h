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
#include <string_view>

// The crowd-control hold (combat-foundation CF14b, CF.139 to CF.142, I-CC1 to I-CC3), free of core objects so
// tests/control-rules-selftest.cpp proves it offline: the tests a unit passes before a bot holds it, in one fixed
// order whose first failing word is the trace's reason; the pick among the units due; the pure parts of the one
// control test the door, the picks, the area veto and the free-enemy bit share.
namespace ControlRules
{
// The fight's danger from which a bot holds an extra enemy (design 2.4). The health above which it does is the
// input's (HoldInput::healthBar; the wiring passes MediumHealth, CF.150 (3))
constexpr float DANGER_BAR = 0.4f;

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
    Dot,
    Still,     // relieve only (CF.152): a slow or a root at an attacker not on its way
    Occupied,  // a trap tool (CF.169 (2)): tested right after Immune; appended so the trace's numbers stay
    Caster     // relieve only (CF.318): the tool is kept for a caster's cast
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
    bool marked = false;    // the master's mark (`rti cc target`) or the bot's own promise (HoldFirstRules::Stands)
    bool isTarget = false;  // the unit is the bot's target
    float danger = 0.0f;    // the fight's, the highest of the bot's, the group's and the expected
    bool lands = true;      // the tool's control effects are not immune on the unit (a trap: true)
    bool occupied = false;  // a trap tool: another enemy stands within the trap's reach of the bot (see Occupied)
    bool castOk = true;     // the cast test (cooldown, power, creature type)
    bool inRange = true;    // the unit stands within the tool's range; out of it the word is Cast. A trap: true
    float healthPct = 100.0f;
    float healthBar = 0.0f;    // the unit's health must be above it; the wiring sets it (MediumHealth)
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
    if (in.occupied)
        return Word::Occupied;
    if (!in.castOk || !in.inRange)
        return Word::Cast;
    if (!in.marked)
    {
        if (!(in.healthPct > in.healthBar))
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
        case Word::Still:
            return "still";
        case Word::Occupied:
            return "occupied";
        case Word::Caster:
            return "caster";
        default:
            return "";
    }
}

// A trap laid at the bot's feet springs on the first enemy within its reach (CF.169 (2)): occupied for a unit when
// another enemy stands within reach (withinReach counts the attackers there, the unit itself when unitWithin)
inline bool Occupied(std::uint32_t withinReach, bool unitWithin) { return withinReach > (unitWithin ? 1u : 0u); }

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

// A bot renews its own control this long before the cast would have to start: the engine runs only between casts, so
// this covers the filler cast under way and the bot's reaction
constexpr std::int32_t RENEW_SLACK_MS = 4000;

// The bot's own control on a unit is not yet due: on a creature while the time left is more than the cast time and
// the slack. A player or a player's pet, an instant tool and an aura without an end are never renewed early. A hold
// shorter than twice that time (Cyclone) would be due as soon as it lands, so it is left to end
inline bool OwnControlBlocks(std::int32_t timeLeftMs, std::int32_t durationMs, std::uint32_t castTimeMs,
                             bool playerControlled)
{
    std::int32_t const dueMs = static_cast<std::int32_t>(castTimeMs) + RENEW_SLACK_MS;
    if (playerControlled || castTimeMs == 0 || timeLeftMs < 0 || durationMs < 2 * dueMs)
        return true;
    return timeLeftMs > dueMs;
}

// The pick among the units that are due: the mark; else the unit the bot's own control is on (the tool holds one unit
// a caster, so another pick frees it); none while that control runs out and its unit is not due (ownRunsOut: refused,
// out of range), so no other pick frees it early; else the first one lacking a tank or a damage dealer among its
// attackers; else the one farthest from the group's tanks (the first found on a tie); alone the first found
struct Due
{
    bool marked = false;
    bool lacksRole = false;
    float tankDistance = 0.0f;
    bool own = false;
};

constexpr std::size_t NO_PICK = static_cast<std::size_t>(-1);

inline std::size_t Pick(std::span<Due const> due, bool grouped, bool ownRunsOut = false)
{
    if (due.empty())
        return NO_PICK;
    for (std::size_t i = 0; i < due.size(); ++i)
        if (due[i].marked)
            return i;
    for (std::size_t i = 0; i < due.size(); ++i)
        if (due[i].own)
            return i;
    if (ownRunsOut)
        return NO_PICK;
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

// The aura kinds the break tests know: the core's five (Unit::HasBreakableByDamageAuraType) and Hex's pacify-silence
enum class AuraKind : std::uint8_t
{
    Other,
    Confuse,
    Fear,
    Stun,
    Root,
    Transform,
    PacifySilence
};

// One effect of a spell as the break test reads it
struct EffectKind
{
    bool applies = false;  // applies an aura
    AuraKind kind = AuraKind::Other;
};

// Hex (KC.74): the spell transforms its unit and pacifies and silences it, and the core ends it by a damage cap (one
// spell's hit) instead of the take-damage flag. It is a hold as polymorph is. A capped fear, root or stun is none
// (CF.141 (2)), nor is a capped disguise (a transform alone: its unit fights on)
inline bool CappedHold(std::array<EffectKind, 3> const& effects, bool damageCap)
{
    bool transforms = false;
    bool pacifies = false;
    for (EffectKind const& e : effects)
    {
        transforms = transforms || (e.applies && e.kind == AuraKind::Transform);
        pacifies = pacifies || (e.applies && e.kind == AuraKind::PacifySilence);
    }
    return damageCap && transforms && pacifies;
}

// Damage breaks what the spell puts on a unit: an effect applies one of the core's five kinds and the spell's aura
// interrupt flags hold take-damage (CF.141 (2)), or the spell is a capped hold (KC.74). A claimed stun or a capped
// fear that damage does not break is no control to spare
inline bool ControlBreaks(std::array<EffectKind, 3> const& effects, bool interruptsOnDamage, bool damageCap)
{
    if (CappedHold(effects, damageCap))
        return true;
    if (!interruptsOnDamage)
        return false;
    for (EffectKind const& e : effects)
        if (e.applies && e.kind != AuraKind::Other && e.kind != AuraKind::PacifySilence)
            return true;
    return false;
}

// Whether the shared test reads the claims at all: a unit without a breaking aura and a grouped bot (O(1) in the
// common case)
inline bool ReadsClaims(bool auraBreakable, bool grouped) { return !auraBreakable && grouped; }

// The shared control test (CF.141 (1), I-CC2, I-CC3): the aura test, or a seen live Control claim of another
// bot whose spell damage breaks. No claim: the aura's answer
inline bool ControlledBy(bool auraBreakable, bool grouped, bool claimBreaks)
{
    return auraBreakable || (grouped && claimBreaks);
}

// ---- Relieve (CF14d, CF.151 to CF.154): an attacker taken off a member who is no tank ----

// What a tool does to its unit when it relieves (CF.151 (2)): a stun, or a slow or a root (a snare)
enum class ReliefKind : std::uint8_t
{
    None,
    Stun,
    Snare
};

// A relieve tool puts a stun, a root or a slow on its unit and damage does not break it. A stun first: a tool with
// both relieves anywhere
inline ReliefKind ReliefKindOf(bool stuns, bool roots, bool slows, bool breaksOnDamage)
{
    if (breaksOnDamage)
        return ReliefKind::None;
    if (stuns)
        return ReliefKind::Stun;
    if (roots || slows)
        return ReliefKind::Snare;
    return ReliefKind::None;
}

// The attacker's victim is a candidate: the bot or a player of its group on its map (a pet is neither), and no tank
inline bool ReliefVictim(bool botOrGroupPlayer, bool victimIsTank) { return botOrGroupPlayer && !victimIsTank; }

// An attacker still on its way: it moves and stands outside its victim's melee reach
inline bool OnItsWay(bool moving, bool inVictimReach) { return moving && !inVictimReach; }

// From this level a paladin spares its hammer and lets its own stun go before a long heal while it is hurt
inline constexpr std::uint32_t HAMMER_HEALTH_LEVEL = 24;

// The tool is not spent on a victim at or above the medium health line (KC.213): Kidney Shot costs combo points, so on
// no victim; Hammer of Justice only holds the bot's own attacker for such a time, from HAMMER_HEALTH_LEVEL
inline bool SparesHealthy(std::string_view tool, bool victimIsBot, std::uint32_t level)
{
    return tool == "kidney shot" || (tool == "hammer of justice" && victimIsBot && level >= HAMMER_HEALTH_LEVEL);
}

// From HAMMER_HEALTH_LEVEL a long heal on the bot itself waits for a due stun at its attacker, above critical health
inline bool OwnStunFirst(std::uint32_t level, bool selfHeal, bool stunAtBot, bool aboveCritical)
{
    return level >= HAMMER_HEALTH_LEVEL && selfHeal && stunAtBot && aboveCritical;
}

struct ReliefInput
{
    ReliefKind kind = ReliefKind::None;
    bool victimOk = false;    // see ReliefVictim
    bool lands = true;        // the tool's effects are not immune on the unit
    bool castOk = true;       // the cast test, which passes a unit out of the tool's range (the engine may walk to it)
    bool inRange = true;      // the unit stands within the tool's range (KC32); out of it the word is Cast
    bool onItsWay = false;    // see OnItsWay
    bool controlled = false;  // the hold's test (ControlBlocks)
    bool anySnare = false;    // a root or a slow already on the unit, whoever cast it
    DrStep dr = DrStep::Full;
    bool claimed = false;
    bool kept = false;    // see KeptForCasts
    bool spared = false;  // see SparesHealthy, and the victim is healthy
    bool runs = false;    // the unit runs from the fight: it has no victim to spare and is on its way
};

// CF.152's order: immune, cast, still, controlled, dr, claimed, caster (CF.318). A tool that relieves nothing, or a
// unit whose victim is no candidate and that does not run, is no candidate (Word::Target: nothing is written). No
// danger, health, tank, pack or dot test: no relieve tool breaks by damage
inline Word ReliefDue(ReliefInput const& in)
{
    if (in.kind == ReliefKind::None || (!in.victimOk && !in.runs))
        return Word::Target;
    if (in.spared)
        return Word::Health;
    if (!in.lands)
        return Word::Immune;
    if (!in.castOk || !in.inRange)
        return Word::Cast;
    if (in.kind == ReliefKind::Snare && !in.onItsWay && !in.runs)
        return Word::Still;
    if (in.controlled || (in.kind == ReliefKind::Snare && in.anySnare))
        return Word::Controlled;
    if (in.dr == DrStep::Quarter || in.dr == DrStep::Immune)
        return Word::Dr;
    if (in.claimed)
        return Word::Claimed;
    if (in.kept)
        return Word::Caster;
    return Word::None;
}

// CF.149: a cast refused for its cooldown writes no row and ends the pick (the refusal is the tool's, every other
// unit would get it); every other word keeps its row and the pick goes on
inline bool EndsPick(Word word, bool castRefusalIsCooldown) { return word == Word::Cast && castRefusalIsCooldown; }

// CF.318: a relieve tool that is also an Interrupt row's spell of the table is kept while an attacker in its reach can
// cast
inline bool KeptForCasts(bool interruptRow, bool casterInReach) { return interruptRow && casterInReach; }

// A unit among the relieve picks: its victim is a healer (the bot included); it is the bot's target
struct ReliefCandidate
{
    bool victimHealer = false;
    bool isTarget = false;
};

// CF.151 (3): the attacker of a healer first, then the others; at equal rank the bot's target, then the first found
inline std::size_t ReliefPick(std::span<ReliefCandidate const> due)
{
    std::size_t best = NO_PICK;
    int bestRank = -1;
    for (std::size_t i = 0; i < due.size(); ++i)
    {
        int const rank = (due[i].victimHealer ? 2 : 0) + (due[i].isTarget ? 1 : 0);
        if (rank > bestRank)
        {
            best = i;
            bestRank = rank;
        }
    }
    return best;
}

// CF.153: a heal that takes 2 s or more to cast as the bot casts it, or channels
constexpr std::uint32_t LONG_HEAL_MS = 2000;
inline bool IsLongHeal(std::uint32_t castTimeMs, bool channeled) { return channeled || castTimeMs >= LONG_HEAL_MS; }

// CF.153: a long heal is not due while a relieve row of the bot's table is live this update and the patient can wait
// (CF.270: HealRules::CanWait, its effective tier Medium or milder); a short heal never yields, a patient who cannot
// wait is healed first, unless the bot's own stun goes first (OwnStunFirst)
inline bool HealYields(bool longHeal, bool relieveLive, bool patientCanWait, bool ownStunFirst = false)
{
    return longHeal && relieveLive && (patientCanWait || ownStunFirst);
}

// CF.187, I-CC4: the classes whose non-combat engine heals party members from AlmostFull (the core's class ids:
// paladin 2, priest 5, shaman 7, druid 11)
constexpr std::array<std::uint8_t, 4> OUT_OF_COMBAT_HEALERS = {2, 5, 7, 11};

constexpr bool HealsOutOfCombat(std::uint8_t classId)
{
    for (std::uint8_t const healer : OUT_OF_COMBAT_HEALERS)
        if (healer == classId)
            return true;
    return false;
}

// CF.187 (1): someone heals in the time: the bot, else one of the living members of its group on its map
inline bool HealerNear(std::uint8_t botClass, std::span<std::uint8_t const> memberClasses)
{
    if (HealsOutOfCombat(botClass))
        return true;
    for (std::uint8_t const member : memberClasses)
        if (HealsOutOfCombat(member))
            return true;
    return false;
}

// CF.187: the bot has a time to use: a heal is due in it (the patient below AlmostFull, the bar the non-combat heals
// start at, and a healer near), or a bandage item use offers now
inline bool UsesTime(float patientHealthPct, float almostFullHealth, bool healerNear, bool bandageOffered)
{
    return (healerNear && patientHealthPct < almostFullHealth) || bandageOffered;
}

// CF.154 (5): the time-use bit is read only where the clause needs it: a unit damage breaks, no free enemy, no order
// (a banished unit is refused whatever it says)
inline bool NeedsTimeUse(bool breakable, bool banished, bool freeEnemy, bool ordered)
{
    return breakable && !banished && !freeEnemy && !ordered;
}
}  // namespace ControlRules

#endif
