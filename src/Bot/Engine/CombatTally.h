/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_COMBATTALLY_H
#define _PLAYERBOT_COMBATTALLY_H

#include "CombatTallyState.h"

// The fight tally's rules (combat-foundation CF1, second version CFM2; MEASURES §2): per bot and fight, the time of
// each combat-engine tick sorted into five shares, and the world-log rows Fight + FightMore (+ FightActs, CFD1) at the
// fight's end (CombatTrace.cpp writes them). Pure: no Player, no clock of its own; the stamps are getMSTime() values,
// so every difference is an unsigned subtraction and survives its wrap. The state is in CombatTallyState.h.
namespace CombatTally
{
// What the engine knows of one combat tick; the target fields are read only when NeedsReach says so
struct TickFacts
{
    bool dead = false;
    bool lostControl = false;
    bool silenced = false;      // silenced or pacified
    bool executed = false;      // an action ran
    bool executedMove = false;  // the action that ran is a move (and not a cast)
    bool layerMoves = false;    // the bot's flight or the steering's Fight moves it: a move that ran (CF.103)
    bool casting = false;       // a cast or channel in progress (an auto shot does not count)
    bool globalCooldown = false;
    bool hasTarget = false;
    bool targetInReach = false;
    bool sightFailed = false;    // a candidate's cast test failed for line of sight
    bool noPowerFailed = false;  // a candidate's cast failed with SPELL_FAILED_NO_POWER
    bool gateUnmet = false;      // a power gate unmet within GATE_WINDOW_MS and its resource still below it
    bool otherFailed = false;    // a candidate that passed useful and possible failed for another reason
};

// Controlled and acting decide without the target: the one distance of a tick is read only when this is true
constexpr bool NeedsReach(TickFacts const& f)
{
    if (f.dead || f.lostControl || (!f.executed && !f.layerMoves && f.silenced))
        return false;
    if (f.executed && !f.executedMove)
        return false;
    return !f.casting && !f.globalCooldown;
}

// MEASURES §2.2, first match wins
constexpr Share Classify(TickFacts const& f)
{
    if (f.dead || f.lostControl || (!f.executed && !f.layerMoves && f.silenced))
        return Share::Controlled;
    if ((f.executed && !f.executedMove) || f.casting || f.globalCooldown)
        return Share::Acting;
    bool const inReach = f.hasTarget && f.targetInReach;
    if (f.executed || f.layerMoves)
        return inReach ? Share::Acting : Share::Reach;
    if (!inReach || f.sightFailed)
        return Share::Reach;
    if ((f.noPowerFailed || f.gateUnmet) && !f.otherFailed)
        return Share::Waiting;
    return Share::Idle;
}

// The core's Powers values (static_assert in CombatTrace.cpp)
enum class PowerKind : std::uint8_t
{
    Mana = 0,
    Rage = 1,
    Focus = 2,
    Energy = 3,
    Happiness = 4,
    Rune = 5,
    RunicPower = 6
};

constexpr std::uint32_t POWER_POINT_SCALE = 10;  // the core keeps rage and runic power in tenths of a point

constexpr std::uint32_t Percent(std::uint32_t value, std::uint32_t max)
{
    return max ? std::min<std::uint32_t>(static_cast<std::uint32_t>(std::uint64_t{value} * PERCENT / max), PERCENT) : 0;
}

// The power the gates compare: rage and runic power in points, mana in percent, the others as the core keeps them
constexpr std::uint32_t PowerPoints(PowerKind kind, std::uint32_t value, std::uint32_t max)
{
    if (kind == PowerKind::Mana)
        return Percent(value, max);
    if (kind == PowerKind::Rage || kind == PowerKind::RunicPower)
        return value / POWER_POINT_SCALE;
    return value;
}

// Power at the cap counts for rage, energy, runic power and focus; never for mana
constexpr bool AtCap(PowerKind kind, std::uint32_t value, std::uint32_t max)
{
    bool const counted = kind == PowerKind::Rage || kind == PowerKind::Energy || kind == PowerKind::RunicPower ||
                         kind == PowerKind::Focus;
    return counted && max && value >= max;
}

// An unmet power gate (a table row's PowerAtLeast term, the base's rage and energy triggers, the cast gate): per
// resource, the lowest amount of a tick wins; evidence of waiting while it is recent and the resource still below it
constexpr std::uint32_t GATE_WINDOW_MS = 2000;

static_assert(static_cast<std::uint8_t>(Resource::Mana) == static_cast<std::uint8_t>(PowerKind::Mana) &&
              static_cast<std::uint8_t>(Resource::Rage) == static_cast<std::uint8_t>(PowerKind::Rage) &&
              static_cast<std::uint8_t>(Resource::Focus) == static_cast<std::uint8_t>(PowerKind::Focus) &&
              static_cast<std::uint8_t>(Resource::Energy) == static_cast<std::uint8_t>(PowerKind::Energy) &&
              static_cast<std::uint8_t>(Resource::Runes) == static_cast<std::uint8_t>(PowerKind::Rune) &&
              static_cast<std::uint8_t>(Resource::RunicPower) == static_cast<std::uint8_t>(PowerKind::RunicPower));

// A power's resource: the same value
constexpr Resource ResourceOf(PowerKind kind) { return static_cast<Resource>(kind); }

// The rows' fields: 15-bit times in tenths of a second, capped at TIME_MAX (54.6 minutes); a fight writes a running
// pair every SPLIT_MS (at the bot's update, CF.32) so no time reaches the cap
constexpr std::uint32_t TIME_BITS = 15;
constexpr std::uint64_t TIME_MAX = (std::uint64_t{1} << TIME_BITS) - 1;
constexpr std::uint32_t MS_PER_TENTH = 100;
constexpr std::uint32_t SPLIT_MS = 50 * 60 * 1000;
constexpr std::uint32_t VERSION = 1;
constexpr std::uint32_t VERSION_SHIFT = 30;
// FightMore id's mark (CF.31): the combat engine never ticked in the part
constexpr std::uint32_t UNTICKED_SHIFT = 30;
constexpr std::uint32_t PERCENT_BITS = 7;
constexpr std::uint32_t PERCENT_MASK = (1u << PERCENT_BITS) - 1;

constexpr std::uint64_t Tenths(std::uint32_t ms) { return std::min<std::uint64_t>(ms / MS_PER_TENTH, TIME_MAX); }

// A fight is the combat flag on from 0.1 s up (CF.30): a shorter part writes no pair, no combat_rows, no combat_dealt
constexpr bool Written(std::uint32_t lengthMs) { return Tenths(lengthMs) >= 1; }

// The shares in tenths: the first four rounded down, acting the rest, so the five sum to the length's tenths exactly
constexpr std::array<std::uint64_t, SHARE_COUNT> ShareTenths(Summary const& s)
{
    std::array<std::uint64_t, SHARE_COUNT> tenths{};
    std::uint64_t const length = Tenths(s.lengthMs);
    std::uint64_t used = 0;
    for (Share const share : {Share::Idle, Share::Waiting, Share::Reach, Share::Controlled})
    {
        std::uint64_t const part = std::min(Tenths(s.Of(share)), length - used);
        tenths[static_cast<std::size_t>(share)] = part;
        used += part;
    }
    tenths[static_cast<std::size_t>(Share::Acting)] = length - used;
    return tenths;
}

// Fight id: casts | most enemies << 10 | group size << 20 (the counts as PackVisitCounts packs them) | version << 30
constexpr std::uint32_t FightId(std::uint32_t counts)
{
    return (counts & ((1u << VERSION_SHIFT) - 1)) | VERSION << VERSION_SHIFT;
}

// Fight amount: length | idle << 15 | waiting << 30 | out of reach << 45, tenths
constexpr std::uint64_t FightAmount(Summary const& s)
{
    std::array<std::uint64_t, SHARE_COUNT> const t = ShareTenths(s);
    return Tenths(s.lengthMs) | t[static_cast<std::size_t>(Share::Idle)] << TIME_BITS |
           t[static_cast<std::size_t>(Share::Waiting)] << (2 * TIME_BITS) |
           t[static_cast<std::size_t>(Share::Reach)] << (3 * TIME_BITS);
}

// FightMore id: level | class << 7 | talent tab << 11 | power kind << 13 | lowest health % << 16 | final power % << 23
// | unticked << 30 (the mark; rows before it read as ticked)
constexpr std::uint32_t MoreId(std::uint32_t level, std::uint32_t cls, std::uint32_t tab, std::uint32_t power,
                               std::uint32_t lowestHealthPct, std::uint32_t finalPowerPct, bool unticked = false)
{
    return std::min<std::uint32_t>(level, 127) | (cls & 15) << 7 | (tab & 3) << 11 | (power & 7) << 13 |
           std::min(lowestHealthPct, PERCENT) << 16 | std::min(finalPowerPct, PERCENT) << 23 |
           (unticked ? 1u << UNTICKED_SHIFT : 0u);
}

// FightMore amount: controlled | acting << 15 | at the cap << 30 | health % at the pull << 45 | power % << 52
constexpr std::uint64_t MoreAmount(Summary const& s)
{
    std::array<std::uint64_t, SHARE_COUNT> const t = ShareTenths(s);
    return t[static_cast<std::size_t>(Share::Controlled)] | t[static_cast<std::size_t>(Share::Acting)] << TIME_BITS |
           std::min(Tenths(s.capMs), Tenths(s.lengthMs)) << (2 * TIME_BITS) |
           std::uint64_t{std::min(s.pullHealthPct, PERCENT)} << (3 * TIME_BITS) |
           std::uint64_t{std::min(s.pullPowerPct, PERCENT)} << (3 * TIME_BITS + PERCENT_BITS);
}

// The fighter's skill third, bits 59-61 of the FightMore amount (a measurement record): 1 = no skill, 2 = 1-35,
// 3 = 36-65, 4 = 66-99; 0 = a row written before the field
constexpr std::uint32_t MORE_SKILL_SHIFT = 59;
constexpr std::uint64_t SkillBand(std::uint32_t skill)
{
    std::uint64_t const band = !skill ? 1 : skill <= 35 ? 2 : skill <= 65 ? 3 : 4;
    return band << MORE_SKILL_SHIFT;
}

// FightActs (CFD1, MEASURES §6.3), the third row of a fight, after its FightMore, the same src. Counts saturate at
// their field's cap; the swinging tenths never exceed the Fight row's idle.
// id: idle swinging tenths | interrupts << 15 | vain << 21 | top rank << 27 | big ready << 29 | version << 30
// amount: heal landed | heal over << 23 | big cooldowns used << 46 | own-move cuts << 52 | area on controlled << 57
constexpr std::uint32_t ACTS_VERSION = 1;
constexpr std::uint32_t ACTS_COUNT_BITS = 6;
constexpr std::uint32_t ACTS_SMALL_BITS = 5;
constexpr std::uint32_t ACTS_RANK_BITS = 2;
constexpr std::uint32_t ACTS_HEAL_BITS = 23;
constexpr std::uint32_t ACTS_INTERRUPT_SHIFT = 15;
constexpr std::uint32_t ACTS_VAIN_SHIFT = 21;
constexpr std::uint32_t ACTS_RANK_SHIFT = 27;
constexpr std::uint32_t ACTS_READY_SHIFT = 29;
constexpr std::uint32_t ACTS_OVER_SHIFT = 23;
constexpr std::uint32_t ACTS_BIG_SHIFT = 46;
constexpr std::uint32_t ACTS_CUT_SHIFT = 52;
constexpr std::uint32_t ACTS_AREA_SHIFT = 57;

// A big cooldown (CFD1): two minutes or longer, the longer of the spell's own and its category's recovery
constexpr std::uint32_t BIG_COOLDOWN_MS = 2 * 60 * 1000;
constexpr bool BigByRecovery(std::uint32_t recoveryMs, std::uint32_t categoryRecoveryMs)
{
    return std::max(recoveryMs, categoryRecoveryMs) >= BIG_COOLDOWN_MS;
}

// A count at its field's cap
constexpr std::uint64_t Capped(std::uint64_t value, std::uint32_t bits)
{
    return std::min(value, (std::uint64_t{1} << bits) - 1);
}

// One field of a packed id or amount
constexpr std::uint64_t ActsField(std::uint64_t packed, std::uint32_t shift, std::uint32_t bits)
{
    return (packed >> shift) & ((std::uint64_t{1} << bits) - 1);
}

constexpr std::uint32_t ActsId(Summary const& s)
{
    std::uint64_t const swing = std::min(Tenths(s.swingMs), ShareTenths(s)[static_cast<std::size_t>(Share::Idle)]);
    std::uint64_t const interrupts = Capped(s.interrupts, ACTS_COUNT_BITS);
    std::uint64_t const vain = std::min(Capped(s.interruptsVain, ACTS_COUNT_BITS), interrupts);
    return static_cast<std::uint32_t>(swing | interrupts << ACTS_INTERRUPT_SHIFT | vain << ACTS_VAIN_SHIFT |
                                      Capped(s.topRank, ACTS_RANK_BITS) << ACTS_RANK_SHIFT |
                                      std::uint64_t{s.bigReady ? 1u : 0u} << ACTS_READY_SHIFT |
                                      std::uint64_t{ACTS_VERSION} << VERSION_SHIFT);
}

constexpr std::uint64_t ActsAmount(Summary const& s)
{
    return Capped(s.healLanded, ACTS_HEAL_BITS) | Capped(s.healOver, ACTS_HEAL_BITS) << ACTS_OVER_SHIFT |
           Capped(s.bigCooldowns, ACTS_COUNT_BITS) << ACTS_BIG_SHIFT |
           Capped(s.ownMoveCuts, ACTS_SMALL_BITS) << ACTS_CUT_SHIFT |
           Capped(s.areaOnControlled, ACTS_SMALL_BITS) << ACTS_AREA_SHIFT;
}

// FightStops (class-combat-3 KE4a), after its FightActs, the same src, only for a part with a stopped cast. id: heals |
// summons << 5 | controls << 10 | areas << 15 | bolts << 20 | bolts by a long tool << 25 | version << 30; amount: all
// stops by a long tool. Counts saturate at 5 bits
constexpr std::uint32_t STOPS_VERSION = 1;
constexpr std::uint32_t STOPS_BITS = 5;
constexpr std::uint32_t STOPS_LONG_BOLT_SHIFT = STOPS_BITS * CAST_KIND_COUNT;

// A long tool: 20 s or longer, the longer of the spell's own and its category's recovery
constexpr std::uint32_t LONG_TOOL_MS = 20 * 1000;
constexpr bool LongTool(std::uint32_t recoveryMs, std::uint32_t categoryRecoveryMs)
{
    return std::max(recoveryMs, categoryRecoveryMs) >= LONG_TOOL_MS;
}

// A stop counts as a long tool's only on the unit the tool's interrupt pick names: a long control or relief that
// happens to meet a cast was not spent on it
constexpr bool LongStop(std::uint32_t recoveryMs, std::uint32_t categoryRecoveryMs, bool picked)
{
    return picked && LongTool(recoveryMs, categoryRecoveryMs);
}

constexpr bool HasStops(Summary const& s)
{
    return std::any_of(s.stops.begin(), s.stops.end(), [](std::uint32_t count) { return count != 0; });
}

constexpr std::uint32_t StopsId(Summary const& s)
{
    std::uint64_t id = std::uint64_t{STOPS_VERSION} << VERSION_SHIFT;
    for (std::size_t i = 0; i < s.stops.size(); ++i)
        id |= Capped(s.stops[i], STOPS_BITS) << (STOPS_BITS * i);
    return static_cast<std::uint32_t>(id | Capped(s.stopsLongBolt, STOPS_BITS) << STOPS_LONG_BOLT_SHIFT);
}

constexpr std::uint64_t StopsAmount(Summary const& s) { return Capped(s.stopsLong, STOPS_BITS); }

// One 15-bit time field of an amount (index 0-3), in tenths
constexpr std::uint32_t UnpackTime(std::uint64_t amount, std::uint32_t index)
{
    return static_cast<std::uint32_t>((amount >> (index * TIME_BITS)) & TIME_MAX);
}
}  // namespace CombatTally

#endif
