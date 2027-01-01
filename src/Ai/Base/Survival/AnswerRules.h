/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ANSWERRULES_H
#define PLAYERBOTS_ANSWERRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

// PvP survival (VR3): what a survival tool is, read from its spell's effects, and which of the tools that are due a bot
// presses in a fight with players. Pure: SurvivalPick.cpp reads the spells and the auras; the selftest `answer-rules`
// decides every tool of the class tables from the client's data. The numbers are the core's own ids (checked there)
namespace AnswerRules
{
constexpr std::uint32_t PHYSICAL = 1;     // SPELL_SCHOOL_MASK_NORMAL
constexpr std::uint32_t MAGIC = 126;      // SPELL_SCHOOL_MASK_MAGIC, holy included
constexpr std::uint32_t ALL = 127;        // SPELL_SCHOOL_MASK_ALL
constexpr float FIT_SHARE = 0.6f;         // a school-bound tool is due when this share of the damage is in its schools
constexpr float STRONG_SHARE = 0.2f;      // an aura that takes this share of the damage away is a running answer
constexpr std::uint32_t BIG_MS = 120000;  // DefensiveRules::BIG_COOLDOWN_MS

enum class SpellEffect : std::uint32_t
{
    Dummy = 3,
    ApplyAura = 6,
    HealthLeech = 9,
    Heal = 10,
    Summon = 28,
    ApplyAreaAuraParty = 35,
    HealMaxHealth = 67,
    HealPct = 136
};

enum class AuraKind : std::uint32_t
{
    PeriodicDummy = 226,
    ModConfuse = 5,
    ModFear = 7,
    PeriodicHeal = 8,
    ModStun = 12,
    ObsModHealth = 20,
    ModPacify = 25,
    ModRoot = 26,
    ModSilence = 27,
    ModDecreaseSpeed = 33,
    ModIncreaseHealth = 34,
    SchoolImmunity = 39,
    ModParryPercent = 47,
    ModDodgePercent = 49,
    PeriodicLeech = 53,
    ModPacifySilence = 60,
    FeignDeath = 66,
    SchoolAbsorb = 69,
    SplitDamagePct = 81,
    ModDamagePercentTaken = 87,
    ManaShield = 97,
    ModAttackerSpellHitChance = 186,
    DeflectSpells = 287
};

enum class Kind : std::uint8_t
{
    None,     // nothing the data shows (a summon, a script): only the row's own rule holds it
    Control,  // it holds or slows an enemy
    Escape,   // the enemies lose the bot
    Heal,     // health at once or over time, or more of it
    Absorb,
    Reduction,  // less damage from the schools
    Avoidance,  // more misses, dodges or parries
    Immunity
};

struct Effect
{
    std::uint32_t effect = 0;
    std::uint32_t aura = 0;
    std::int32_t amount = 0;
    std::int32_t misc = 0;
    bool onEnemy = false;
};

struct Facts
{
    std::uint32_t firstRank = 0;
    std::uint32_t cooldownMs = 0;  // the longer of the spell's and its category's
    bool channeled = false;
    bool casts = false;  // it has a cast time
    std::array<Effect, 3> effects{};
};

struct Tool
{
    Kind kind = Kind::None;
    std::uint32_t schools = 0;  // the damage it stops; 0: any
    float share = 0.0f;         // of that damage; 0: not known
    bool big = false;           // 2 min or more to its next use and an aura on the bot
    bool stops = false;         // the bot cannot walk or act freely while it lasts
    bool instant = true;
    bool lesser = false;  // a short-cooldown protection that heals nobody and does not stop the bot (pvp-2 VZ10)
};

namespace Detail
{
// Tools whose work a script does, so the data shows a dummy only
struct Scripted
{
    std::uint32_t firstRank;
    Kind kind;
    bool aura;
};
constexpr std::array<Scripted, 5> SCRIPTED = {{
    {12975, Kind::Heal, true},   // Last Stand
    {61336, Kind::Heal, true},   // Survival Instincts
    {55233, Kind::Heal, true},   // Vampiric Blood
    {22842, Kind::Heal, true},   // Frenzied Regeneration
    {49998, Kind::Heal, false},  // Death Strike
}};

constexpr float Taken(std::int32_t amount) { return static_cast<float>(std::clamp(amount, 0, 100)) / 100.0f; }

// What one effect on the bot itself is
constexpr Tool OfEffect(Effect const& effect)
{
    Tool tool;
    std::uint32_t const schools = static_cast<std::uint32_t>(effect.misc) & ALL;
    switch (static_cast<SpellEffect>(effect.effect))
    {
        case SpellEffect::Heal:
        case SpellEffect::HealMaxHealth:
        case SpellEffect::HealPct:
            tool.kind = Kind::Heal;
            return tool;
        case SpellEffect::ApplyAura:
        case SpellEffect::ApplyAreaAuraParty:
            break;
        default:
            return tool;
    }
    switch (static_cast<AuraKind>(effect.aura))
    {
        case AuraKind::PeriodicHeal:
        case AuraKind::ObsModHealth:
        case AuraKind::ModIncreaseHealth:
            tool.kind = Kind::Heal;
            break;
        case AuraKind::SchoolImmunity:
            tool = {Kind::Immunity, schools, 1.0f};
            break;
        case AuraKind::SchoolAbsorb:
        case AuraKind::ManaShield:
            tool = {Kind::Absorb, schools};
            break;
        case AuraKind::ModDamagePercentTaken:
            if (effect.amount < 0)
                tool = {Kind::Reduction, schools, Taken(-effect.amount)};
            break;
        case AuraKind::SplitDamagePct:
            tool = {Kind::Reduction, schools, Taken(effect.amount)};
            break;
        case AuraKind::ModDodgePercent:
        case AuraKind::ModParryPercent:
            tool = {Kind::Avoidance, PHYSICAL, Taken(effect.amount)};
            break;
        case AuraKind::ModAttackerSpellHitChance:
            if (effect.amount < 0)
                tool = {Kind::Avoidance, schools ? schools : MAGIC, Taken(-effect.amount)};
            break;
        case AuraKind::DeflectSpells:
            tool = {Kind::Avoidance, MAGIC, Taken(effect.amount)};
            break;
        case AuraKind::FeignDeath:
            tool.kind = Kind::Escape;
            break;
        default:
            break;
    }
    return tool;
}

constexpr bool Holds(Effect const& effect)
{
    switch (static_cast<AuraKind>(effect.aura))
    {
        case AuraKind::ModConfuse:
        case AuraKind::ModFear:
        case AuraKind::ModStun:
        case AuraKind::ModRoot:
        case AuraKind::ModSilence:
        case AuraKind::ModDecreaseSpeed:
            return true;
        default:
            return false;
    }
}
}  // namespace Detail

constexpr Tool ToolOf(Facts const& facts)
{
    Tool tool;
    bool aura = false;
    for (Effect const& effect : facts.effects)
    {
        if (!effect.effect)
            continue;
        bool const applies = static_cast<SpellEffect>(effect.effect) == SpellEffect::ApplyAura;
        if (effect.onEnemy)
        {
            // a hold on the attacker decides; a leech heals the bot
            if (applies && Detail::Holds(effect))
                tool = Tool{Kind::Control};
            else if (tool.kind == Kind::None &&
                     (static_cast<SpellEffect>(effect.effect) == SpellEffect::HealthLeech ||
                      (applies && static_cast<AuraKind>(effect.aura) == AuraKind::PeriodicLeech)))
                tool.kind = Kind::Heal;
            continue;
        }
        aura = aura || applies;
        switch (applies ? static_cast<AuraKind>(effect.aura) : AuraKind{})
        {
            case AuraKind::ModStun:
            case AuraKind::ModRoot:
            case AuraKind::ModPacify:
            case AuraKind::ModPacifySilence:
                tool.stops = true;
                break;
            default:
                break;
        }
        Tool const part = Detail::OfEffect(effect);
        if (part.kind == Kind::None)
            continue;
        if (part.kind == tool.kind)
        {
            // two effects of one kind cover the schools of both
            tool.schools |= part.schools;
            tool.share = std::max(tool.share, part.share);
        }
        else if (part.kind > tool.kind)
        {
            bool const stops = tool.stops;
            tool = part;
            tool.stops = stops;
        }
    }
    for (Detail::Scripted const& row : Detail::SCRIPTED)
        if (row.firstRank == facts.firstRank)
        {
            tool.kind = row.kind;
            aura = row.aura;
        }
    if (tool.schools == ALL)
        tool.schools = 0;
    tool.big = aura && tool.kind != Kind::Control && tool.kind != Kind::None && facts.cooldownMs >= BIG_MS;
    tool.stops = tool.stops || facts.channeled;
    tool.instant = !facts.channeled && !facts.casts;
    tool.lesser = facts.cooldownMs && facts.cooldownMs < BIG_MS && !tool.stops &&
                  (tool.kind == Kind::Absorb || tool.kind == Kind::Reduction || tool.kind == Kind::Avoidance);
    return tool;
}

// The share of the damage a tool can answer: the physical share or the rest for a school-bound one, else all
constexpr float Covers(std::uint32_t schools, float physicalShare)
{
    if (!schools || (schools & ALL) == ALL)
        return 1.0f;
    float covered = 0.0f;
    if (schools & PHYSICAL)
        covered += physicalShare;
    if ((schools & MAGIC) == MAGIC)
        covered += 1.0f - physicalShare;
    return covered;
}

constexpr bool Fits(Tool const& tool, float physicalShare) { return Covers(tool.schools, physicalShare) >= FIT_SHARE; }

// One effect of an aura that protects the bot for a while, whoever cast it (a passive or lasting one is none)
struct Protection
{
    std::uint32_t schools = 0;
    float share = 0.0f;
};

// The share of the damage the running auras take away: they work one after another
constexpr float TakenAway(std::span<Protection const> auras, float physicalShare)
{
    float left = 1.0f;
    for (Protection const& aura : auras)
        left *= 1.0f - std::clamp(aura.share, 0.0f, 1.0f) * Covers(aura.schools, physicalShare);
    return 1.0f - left;
}

// The order of answers: what holds the attacker, what comes back soon, what is big, what ends all of it
enum class Step : std::uint8_t
{
    Control,
    Small,
    Big,
    Immunity
};

constexpr Step StepOf(Tool const& tool)
{
    if (tool.kind == Kind::Control)
        return Step::Control;
    if (tool.kind == Kind::Immunity && tool.big)
        return Step::Immunity;
    return tool.big ? Step::Big : Step::Small;
}

// VR.7: both wait for a comparison that shows a gain
constexpr bool ORDER_ON = false;  // a row gives way to an earlier step that is enough
constexpr bool SAVE_ON = false;   // a big answer waits for the critical tier early in a match

constexpr float PUSH_SECONDS = 6.0f;      // a push of the enemy lasts about this long, unless its buff shows more
constexpr float CONTROL_SECONDS = 4.0f;   // what a hold on the attacker is worth, against one attacker
constexpr std::uint32_t SAVE_MS = 45000;  // big answers wait for the critical tier this long in a match

// The seconds to live once the tool works: what it takes away, adds or holds. A tool of unknown strength adds nothing
// to rely on. `gainShare`: the health it gives or absorbs, as a share of the full health
constexpr float LiveAfter(Tool const& tool, float liveS, float lossShare, float physicalShare, float gainShare,
                          std::uint32_t attackers)
{
    switch (tool.kind)
    {
        case Kind::Control:
            return attackers <= 1 ? liveS + CONTROL_SECONDS : liveS;
        case Kind::Heal:
        case Kind::Absorb:
            return lossShare > 0.0f ? liveS + gainShare * Covers(tool.schools, physicalShare) / lossShare : liveS;
        case Kind::Reduction:
        case Kind::Avoidance:
        case Kind::Immunity:
            return liveS / std::max(1.0f - tool.share * Covers(tool.schools, physicalShare), 0.05f);
        default:
            return liveS;
    }
}

// A tool gives way to an earlier step's that is due, ready and carries the bot past the push
constexpr bool Enough(float liveAfterS, float pushS) { return liveAfterS > pushS; }

// Early in a match a big answer waits for the critical tier; outside one nothing is saved
constexpr bool Saves(Tool const& tool, bool inMatch, std::uint32_t matchAgeMs)
{
    return tool.big && inMatch && matchAgeMs < SAVE_MS;
}
}  // namespace AnswerRules

#endif
