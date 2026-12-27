/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_COMBATRECORDRULES_H
#define _PLAYERBOT_COMBATRECORDRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

// What the combat record's hooks compute (combat-foundation CFM3a, MEASURES §1), free of core includes so
// tests/combat-record-selftest.cpp proves it offline: the overheal, the heal slot, the off words, the damage table.
namespace CombatRecordRules
{
// A unit key as a named number: floats are exact to 2^24, a larger key is written as 0 (ref keeps it exact)
constexpr std::uint32_t KEY_EXACT_MAX = 16777216;
constexpr float KeyNumber(std::uint32_t key) { return key > KEY_EXACT_MAX ? 0.0f : static_cast<float>(key); }

// The core's numbers CanStop reads (static_assert in CombatRecord.cpp): SPELL_INTERRUPT_FLAG_INTERRUPT,
// CHANNEL_INTERRUPT_FLAG_INTERRUPT, SPELL_PREVENTION_TYPE_SILENCE
constexpr std::uint32_t CAST_FLAG_INTERRUPT = 0x08;
constexpr std::uint32_t CHANNEL_FLAG_INTERRUPT = 0x08;
constexpr std::uint32_t PREVENTION_SILENCE = 1;

// Whether an interrupt can stop a cast, as the core's interrupt effect asks (SpellEffects.cpp, EffectInterruptCast):
// a cast by its own interrupt flag, a channel by the separate channel flag; prevented by silence; the caster not
// immune to the interrupt mechanic (CFD1, MEASURES §6.1)
constexpr bool CanStop(bool channel, std::uint32_t interruptFlags, std::uint32_t channelInterruptFlags,
                       std::uint32_t preventionType, bool immune)
{
    bool const flag =
        channel ? (channelInterruptFlags & CHANNEL_FLAG_INTERRUPT) != 0 : (interruptFlags & CAST_FLAG_INTERRUPT) != 0;
    return flag && preventionType == PREVENTION_SILENCE && !immune;
}

// combat_heal's over: the amount before the heal minus what landed (a heal absorb's share included)
constexpr std::uint32_t Overheal(std::uint32_t before, std::uint32_t landed)
{
    return before > landed ? before - landed : 0;
}

// The target's health % before a heal that raised it by landed
constexpr std::uint32_t HealthPctBefore(std::uint64_t health, std::uint32_t landed, std::uint64_t maxHealth)
{
    if (!maxHealth)
        return 0;
    std::uint64_t const before = health > landed ? health - landed : 0;
    return static_cast<std::uint32_t>(before * 100 / maxHealth);
}

// Milliseconds as a row's seconds; a negative time (no end) is -1
constexpr float Seconds(std::int32_t ms) { return ms < 0 ? -1.0f : static_cast<float>(ms) / 1000.0f; }

// The amount before a heal, carried from ModifyHealReceived to OnHeal on one thread (a periodic heal stores twice:
// the later store wins). Take empties it; an empty slot reads spell 0 and amount 0.
struct HealSlot
{
    std::uint32_t amount = 0;
    std::uint32_t spell = 0;
    bool set = false;

    void Store(std::uint32_t heal, std::uint32_t spellId)
    {
        amount = heal;
        spell = spellId;
        set = true;
    }

    HealSlot Take()
    {
        HealSlot const taken = *this;
        *this = HealSlot();
        return taken;
    }
};

// The core's AuraRemoveMode, numbered as there (static_assert in CombatRecord.cpp)
enum class RemoveMode : std::uint8_t
{
    None,
    Default,
    Cancel,
    EnemySpell,
    Expire,
    Death
};

// combat_effect off's reason: a dispel shows as the enemy-spell mode (no dispeller is passed)
constexpr std::string_view OffWord(RemoveMode mode)
{
    switch (mode)
    {
        case RemoveMode::Expire:
            return "expired";
        case RemoveMode::EnemySpell:
            return "dispelled";
        case RemoveMode::Cancel:
            return "cancelled";
        case RemoveMode::Death:
            return "death";
        default:
            return "other";
    }
}

// The dispel type's word (the core's DispelType numbers; the kinds without a dispel word read none)
constexpr std::string_view DispelWord(std::uint32_t dispel)
{
    switch (dispel)
    {
        case 1:
            return "magic";
        case 2:
            return "curse";
        case 3:
            return "disease";
        case 4:
            return "poison";
        case 9:
            return "enrage";
        default:
            return "none";
    }
}

// combat_dealt's reasons; Rest is the one row for every spell past the table's 24
enum class DealtMode : std::uint8_t
{
    Direct,
    Periodic,
    Melee,
    Pet,
    Rest
};
constexpr std::array<std::string_view, 5> DEALT_WORDS = {"direct", "periodic", "melee", "pet", "rest"};

// A periodic hook call counts as damage only on a target hostile to its caster: a periodic heal's tick calls it too
constexpr bool CountsAsDamage(bool periodic, bool hostile) { return !periodic || hostile; }

// targets: the most distinct units hit within TARGETS_WINDOW_MS of a window's first hit
constexpr std::uint32_t TARGETS_WINDOW_MS = 200;
constexpr std::size_t TARGETS_KEYS = 16;

struct TargetsWindow
{
    std::array<std::uint32_t, TARGETS_KEYS> keys{};
    std::uint32_t startMs = 0;
    std::uint8_t count = 0;
    std::uint8_t most = 0;

    void Hit(std::uint32_t key, std::uint32_t nowMs)
    {
        if (!count || nowMs - startMs > TARGETS_WINDOW_MS)
        {
            startMs = nowMs;
            count = 0;
        }
        for (std::size_t i = 0; i < count; ++i)
            if (keys[i] == key)
                return;
        if (count < TARGETS_KEYS)
            keys[count++] = key;
        most = std::max(most, count);
    }
};

struct DealtRow
{
    DealtMode mode = DealtMode::Direct;
    std::uint32_t spell = 0;
    std::uint64_t sum = 0;
    std::uint32_t hits = 0;
    TargetsWindow targets;
};

// One fight's totals from OnDamage and OnHeal (final amounts)
struct Totals
{
    std::uint64_t done = 0;
    std::uint64_t pet = 0;
    std::uint64_t taken = 0;
    std::uint64_t healed = 0;
};

// What a hit takes from its victim: no more than the health it has
constexpr std::uint32_t Landed(std::uint32_t damage, std::uint32_t health) { return std::min(damage, health); }

// What a hit counts as damage done: a unit's damage to itself is none (it stays in damage taken)
constexpr std::uint32_t DoneOf(std::uint32_t damage, std::uint32_t health, bool self)
{
    return self ? 0 : Landed(damage, health);
}

// A table whose last entry is older than this holds amounts from before the fight
constexpr std::uint32_t DEALT_STALE_MS = 1000;

// A traced bot's damage per mode and spell in the current fight: DEALT_SPELLS rows, then one row for the rest
constexpr std::size_t DEALT_SPELLS = 24;

struct DealtTable
{
    std::array<DealtRow, DEALT_SPELLS + 1> rows{};
    std::size_t used = 0;
    Totals totals;
    // the last entry's time, of a row or of a total
    std::uint32_t lastMs = 0;

    void AddDone(std::uint32_t amount, bool pet, std::uint32_t nowMs)
    {
        (pet ? totals.pet : totals.done) += amount;
        lastMs = nowMs;
    }

    void AddTaken(std::uint32_t amount, std::uint32_t nowMs)
    {
        totals.taken += amount;
        lastMs = nowMs;
    }

    void AddHealed(std::uint32_t amount, std::uint32_t nowMs)
    {
        totals.healed += amount;
        lastMs = nowMs;
    }

    // at a fight's open, and before an add out of combat: a spell's damage can come just before its fight
    void ClearStale(std::uint32_t nowMs)
    {
        if (nowMs - lastMs > DEALT_STALE_MS)
            Clear();
    }

    // amount before absorb and resist, at most the victim's health; spell 0 for a melee swing
    void Add(DealtMode mode, std::uint32_t spell, std::uint32_t amount, std::uint32_t target, std::uint32_t nowMs)
    {
        DealtRow* row = nullptr;
        for (std::size_t i = 0; i < used && !row; ++i)
            if (rows[i].mode == mode && rows[i].spell == spell)
                row = &rows[i];
        if (!row && used < DEALT_SPELLS)
        {
            row = &rows[used++];
            row->mode = mode;
            row->spell = spell;
        }
        if (!row)
        {
            row = &rows[DEALT_SPELLS];
            row->mode = DealtMode::Rest;
            row->spell = 0;
        }
        lastMs = nowMs;
        row->sum += amount;
        ++row->hits;
        row->targets.Hit(target, nowMs);
    }

    bool HasRest() const { return rows[DEALT_SPELLS].hits > 0; }

    void Clear() { *this = DealtTable(); }
};

// combat_offengine's unit row (combat-foundation CFM13b): a unit the core holds the bot in a fight with, as the
// filters of the attackers value see it. Each fact is one test of AttackersValue.cpp, read by CombatTrace.cpp without
// calling the value (IsPossibleTarget's PvP branch stops pets)
struct UnitFacts
{
    bool onThreatList = false;   // :98, on the bot's threatened-by-me list (group members' lists are not read)
    bool validAttack = false;    // :104, IsValidAttackTarget
    bool inRange = false;        // :105, 2D distance below SightDistance
    bool realThreat = false;     // :115 and :126-131, hasRealThreat
    bool visible = false;        // :147, visible, in the world, on the bot's map
    bool dead = false;           // :150, dead or Spirit of Redemption
    bool nonAttackable = false;  // :154, NON_ATTACKABLE or NON_ATTACKABLE_2
    bool immunePc = false;       // :157, IMMUNE_TO_PC
    bool notSelectable = false;  // :157, NOT_SELECTABLE
    bool immuneAll = false;      // :161-163, immune to physical and magic damage
    bool friendly = false;       // :166
    bool critter = false;        // :171-173, a critter out of combat that the quest executor does not engage
    bool seen = false;           // :177, CanSeeOrDetect
    bool pvpProhibited = false;  // :181-184, a player or pet in a zone or area without PvP, no duel between them
    bool unflagged = false;      // :204-206, a player not flagged for PvP, no duel between them
    bool creature = false;
    bool evading = false;    // :212
    bool claimable = false;  // :215-244, clauses (1) to (3)
    bool inSight = false;    // :253, line of sight
};

enum class UnitDrop : std::uint8_t
{
    NoThreat,
    InvalidAttack,
    Far,
    NotThreat,
    Invisible,
    Dead,
    NonAttackable,
    ImmunePc,
    NotSelectable,
    ImmuneAll,
    Friendly,
    Critter,
    Undetected,
    PvpProhibited,
    Unflagged,
    Evade,
    Claimed,
    Los,
    Kept
};

constexpr std::array<std::string_view, 19> UNIT_DROP_WORDS = {
    "no_threat", "invalid_attack", "far",        "not_threat", "invisible", "dead",       "non_attackable",
    "immune_pc", "not_selectable", "immune_all", "friendly",   "critter",   "undetected", "pvp_prohibited",
    "unflagged", "evade",          "claimed",    "los",        "kept"};

// The first filter of the attackers value that drops the unit, in the code's order; Kept when none does
constexpr UnitDrop FirstDrop(UnitFacts const& facts)
{
    if (!facts.onThreatList)
        return UnitDrop::NoThreat;
    if (!facts.validAttack)
        return UnitDrop::InvalidAttack;
    if (!facts.inRange)
        return UnitDrop::Far;
    if (!facts.realThreat)
        return UnitDrop::NotThreat;
    if (!facts.visible)
        return UnitDrop::Invisible;
    if (facts.dead)
        return UnitDrop::Dead;
    if (facts.nonAttackable)
        return UnitDrop::NonAttackable;
    if (facts.immunePc)
        return UnitDrop::ImmunePc;
    if (facts.notSelectable)
        return UnitDrop::NotSelectable;
    if (facts.immuneAll)
        return UnitDrop::ImmuneAll;
    if (facts.friendly)
        return UnitDrop::Friendly;
    if (facts.critter)
        return UnitDrop::Critter;
    if (!facts.seen)
        return UnitDrop::Undetected;
    if (facts.pvpProhibited)
        return UnitDrop::PvpProhibited;
    if (facts.unflagged)
        return UnitDrop::Unflagged;
    if (facts.creature && facts.evading)
        return UnitDrop::Evade;
    if (facts.creature && !facts.claimable)
        return UnitDrop::Claimed;
    if (!facts.inSight)
        return UnitDrop::Los;
    return UnitDrop::Kept;
}

constexpr std::string_view UnitDropWord(UnitDrop drop) { return UNIT_DROP_WORDS[static_cast<std::size_t>(drop)]; }

// The unit row's facts mask (below 2^24, exact in the row's float)
enum UnitFactBit : std::uint32_t
{
    UNIT_FACT_PLAYER = 1,
    UNIT_FACT_PVP_REF = 2,
    UNIT_FACT_THREAT_LIST = 4,
    UNIT_FACT_IN_SIGHT = 8,
    UNIT_FACT_EVADING = 16,
    UNIT_FACT_IMMUNE_PC = 32,
    UNIT_FACT_NOT_SELECTABLE = 64,
    UNIT_FACT_NON_ATTACKABLE = 128,
    UNIT_FACT_SEEN = 256,
    UNIT_FACT_SUPPRESSED = 512,
    UNIT_FACT_IN_COMBAT = 1024,
    UNIT_FACT_BOT_VICTIM = 2048
};

// The unit row's victim word as a number: none, the bot, the bot's pet or another of its minions, another unit
enum class UnitVictim : std::uint8_t
{
    None,
    Bot,
    Pet,
    Other
};

// The `broken` row's `rule` (CF.173 (2)): the rule's verdict where the bot's damage started, startMs before the hit.
// OnItsWay: it started before the control landed; FreeEnemy: the control was on and the stored free bit had been on
// since then (freeAgeMs, -1 while off); NoneFree: the control was on and no enemy was free; Timer (CF.186): a hit
// on a timer of its own (TimerHit) that would read FreeEnemy and started less than the bot's react delay after the
// control landed, before the bot's next decision
enum class BreakRule : std::uint8_t
{
    NoneFree = 0,
    FreeEnemy = 1,
    OnItsWay = 2,
    Timer = 3
};

// CF.186: a swing (`by` 0) or an auto-repeat shot fires on a timer of its own; an unknown hit (-1) does not
constexpr bool TimerHit(std::int64_t by, bool autoRepeat) { return by == 0 || autoRepeat; }

// A hit by the control's own spell breaks none: the core leaves that spell's aura out (Unit::DealDamage passes its id
// as the exception to RemoveAurasWithInterruptFlags), as Gouge's damage does
constexpr bool OwnSpellHit(std::int64_t controlSpell, std::int64_t hitSpell)
{
    return hitSpell > 0 && hitSpell == controlSpell;
}

// CF.248: a timer's hit reads Timer when the bot's last decision ended before the refusal began (the later of the
// control's landing and the free bit's turning on); no decision stamped (-1) and a tie read FreeEnemy
constexpr BreakRule RuleAtStart(std::int64_t startMs, std::int64_t controlAgeMs, std::int64_t freeAgeMs, bool timer,
                                std::int64_t decisionAgeMs)
{
    if (startMs > controlAgeMs)
        return BreakRule::OnItsWay;
    if (freeAgeMs < 0 || freeAgeMs < startMs)
        return BreakRule::NoneFree;
    std::int64_t const refusedMs = controlAgeMs < freeAgeMs ? controlAgeMs : freeAgeMs;
    return timer && decisionAgeMs >= 0 && decisionAgeMs > refusedMs ? BreakRule::Timer : BreakRule::FreeEnemy;
}

// CF.237: a trap the bot laid, by the spell its trap casts (GroupClaims::TrapSpellOf) and the lay's ms (getMSTime)
struct Lay
{
    std::uint32_t spell = 0;
    std::uint32_t ms = 0;
};
constexpr std::size_t LAYS = 4;
using Lays = std::array<Lay, LAYS>;

// The latest lay of a trap spell takes that spell's entry, else an empty one, else the oldest
constexpr void NoteLay(Lays& lays, std::uint32_t spell, std::uint32_t nowMs)
{
    if (!spell)
        return;
    std::size_t at = 0;
    std::uint32_t oldest = 0;
    for (std::size_t i = 0; i < lays.size(); ++i)
    {
        if (lays[i].spell == spell)
        {
            at = i;
            break;
        }
        std::uint32_t const age = lays[i].spell ? nowMs - lays[i].ms : UINT32_MAX;
        if (age > oldest)
        {
            oldest = age;
            at = i;
        }
    }
    lays[at] = Lay{spell, nowMs};
}

// The ms since the latest lay of the trap spell, -1 for none
constexpr std::int64_t LayAge(Lays const& lays, std::uint32_t spell, std::uint32_t nowMs)
{
    if (!spell)
        return -1;
    for (Lay const& lay : lays)
        if (lay.spell == spell)
            return static_cast<std::int64_t>(static_cast<std::uint32_t>(nowMs - lay.ms));
    return -1;
}

// CF.237, CF.185, CF.173 (2): the ms before a hit at which its damage started, from its readings (-1 where none
// applies): a laid trap's spell (its spring and the zone it leaves) its lay; then a periodic tick its aura (0 when not
// found), a direct hit the aura that sent it, else its own cast and flight
constexpr std::int64_t StartFrom(std::int64_t layAge, std::int64_t auraStart, std::int64_t senderStart,
                                 std::int64_t direct, bool periodic)
{
    if (layAge >= 0)
        return layAge;
    if (periodic)
        return auraStart >= 0 ? auraStart : 0;
    return senderStart >= 0 ? senderStart : direct;
}

// CF.238: the core's one periodic dummy tick that sends a damage spell (AuraEffect::HandlePeriodicDummyAuraTick):
// Explosive Shot's aura, hunter family with SpellFamilyFlags[1] 0x80000000, casts 53352 (static_assert in
// CombatRecord.cpp)
constexpr std::uint32_t DUMMY_FAMILY_HUNTER = 9;
constexpr std::uint32_t DUMMY_FLAGS1_EXPLOSIVE_SHOT = 0x80000000u;
constexpr std::uint32_t SPELL_EXPLOSIVE_SHOT_TICK = 53352;

constexpr bool DummySends(std::uint32_t family, std::uint32_t flags1, std::uint32_t hitId)
{
    return family == DUMMY_FAMILY_HUNTER && (flags1 & DUMMY_FLAGS1_EXPLOSIVE_SHOT) != 0 &&
           hitId == SPELL_EXPLOSIVE_SHOT_TICK;
}

// CF.239: the `area` row's reason, the cast gate's two stored bits
constexpr std::string_view AreaBitsWord(bool heldBit, bool freeBit)
{
    return heldBit && freeBit ? "held_free" : heldBit ? "held" : freeBit ? "free" : "none";
}
}  // namespace CombatRecordRules

#endif
