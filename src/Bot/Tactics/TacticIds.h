/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TACTICIDS_H
#define _PLAYERBOT_TACTICIDS_H

#include <array>
#include <string>

#include "Define.h"

// The tactic ids, contexts and settings that PlayerbotAIConfig.h and the config headers need, and the five constexpr
// lines of the gate (IsTacticAllowed), which stay reachable through the central headers on purpose. The names, parse
// and format functions and the GM commands are in Tactics.h.

// Bot tactics (Playerbots.Tactics.*): one id per tactic, shared by the config keys, the PvP harness arguments
// (tacticsA=+hold,-cc), the GM commands and the activation counters. Adding a tactic: one entry before Count and one
// definition in the same place of TACTIC_DEFINITIONS.
enum class TacticId : uint8
{
    Hold,
    Plan,
    Cc,
    OwnCc,
    Trinket,
    Dispel,
    Interrupt,
    Defensive,
    Protect,
    Fake,
    Drink,
    Natural,
    FocusTarget,
    // TEMPORARY (positioning VP14a): healers stand near cover against players (Steering.cpp, NearBudget) only with this
    // bit, so tacticsA=+stand makes the two sides of a match differ. It goes, with its definition and its
    // name in tools/pvp-matrix.js, when VT5b's Tune::Value brings the key near_heal (INTERFACE.md §1.13)
    Stand,
    // TEMPORARY (positioning VP15): the same for ranged damage dealers; goes with the key near_ranged
    StandRanged,
    // TEMPORARY (positioning VP16): a ranged bot near cover and a melee bot behind its target regard the own healer's
    // sight; goes with the key healer_cost
    HealReach,
    // TEMPORARY (positioning VP17): healers and ranged damage dealers step out of the sight of a cast at them; goes
    // with the keys hide_heal and hide_ranged
    Hide,
    // TEMPORARY (positioning VP14a): with Stand or StandRanged a place near cover may lie up to 14 or 20 yd of walk
    // away instead of 8; the larger wins. They go when a value is chosen
    Far14,
    Far20,
    // TEMPORARY (positioning VP19): a melee bot does not run after an enemy player that circles out of its healer's
    // sight; goes when a value is chosen
    NoChase,
    // TEMPORARY (positioning VP14a, round 2): Far14's and Far20's third value, up to 28 yd; and with Stand or
    // StandRanged a place is worth more if it also sees the ground beside whom the bot watches. They go when a value is
    // chosen
    Far28,
    Wide,
    // TEMPORARY (positioning VP21): healers and ranged damage dealers go round a pillar before an enemy melee player
    // that is as fast as they are and has not reached them (Circle), or also under its strikes (CircleAll). They go
    // when a comparison has judged them
    Circle,
    CircleAll,
    // TEMPORARY (positioning VP14a, VP15): a healer (KeepOff), a ranged damage dealer (KeepOffRanged) stands out of the
    // range of the enemies' spells, near cover or not, a ranged one not of its target's. They go when a comparison has
    // judged them
    KeepOff,
    KeepOffRanged,
    // TEMPORARY (positioning VP18b): a healer steps out of its place to a point in reach and in sight of whom it would
    // control, casts and goes back. It goes when a comparison has judged it
    StepOut,
    // TEMPORARY (positioning VP22a): a bot that lost an enemy to its hiding casts a few areas where it may be
    // (HiddenSearchRules.h). It goes when a comparison has judged it
    Search,
    // TEMPORARY (positioning VP15): KeepOffRanged, but only while the bot can do no damage anyway: its school is
    // locked, it is silenced, no enemy can be hit, or it is low with a cast on its way to it. It goes when a comparison
    // has judged it
    KeepOffIdle,
    Count
};

constexpr uint32 TACTIC_COUNT = static_cast<uint32>(TacticId::Count);
static_assert(TACTIC_COUNT <= 32, "the tactic mask is a uint32");
constexpr uint32 TACTIC_ALL_MASK = TACTIC_COUNT == 32 ? 0xFFFFFFFFu : (1u << TACTIC_COUNT) - 1u;

// The kind of fight a bot is in, probed once per update. A bot in an arena is also in a battleground, so arena wins.
enum class TacticContext : uint8
{
    Arena,
    Battleground,
    OpenWorldPvp,
    Pve,
    Count
};

constexpr uint32 TACTIC_CONTEXT_COUNT = static_cast<uint32>(TacticContext::Count);
// The contexts' names in a scope text and the GM output (TacticScope.h)
constexpr std::array<char const*, TACTIC_CONTEXT_COUNT> TACTIC_CONTEXT_NAMES = {"Arena", "Battleground", "World",
                                                                                "Pve"};

// Upstream's stagger of a bot's next AI check (PR #2250): 0-200 ms from the guid
constexpr uint32 UPSTREAM_CHECK_STAGGER_MS = 200;

// A tactic's scope: one bit per context
constexpr uint8 TACTIC_SCOPE_ARENA = 1;
constexpr uint8 TACTIC_SCOPE_BATTLEGROUND = 2;
constexpr uint8 TACTIC_SCOPE_WORLD = 4;
constexpr uint8 TACTIC_SCOPE_PVE = 8;
constexpr uint8 TACTIC_SCOPE_ALL =
    TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD | TACTIC_SCOPE_PVE;

// The value "fight enemies" keeps the nearest this many
constexpr uint32 TACTIC_FIGHT_ENEMIES_MAX = 8;

struct TacticDefinition
{
    // Harness arguments, the constraint row's set and GM output; the config key part is ConfigName
    // (Playerbots.Tactics.<ConfigName>.*)
    char const* Name;
    char const* ConfigName;
    uint8 DefaultScope;
    // The contexts in which the tactic is every bot's rule, with no key and no mask (CF.338): Cc and OwnCc in arenas
    uint8 BaseScope;
};

// Default scopes per DT.9. Natural acts in PvE only in sight of a real player (the tactic tests that itself).
constexpr std::array<TacticDefinition, TACTIC_COUNT> TACTIC_DEFINITIONS = {{
    {"hold", "Hold", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
    {"plan", "Plan", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND, 0},
    {"cc", "Cc", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, TACTIC_SCOPE_ARENA},
    {"owncc", "OwnCc", TACTIC_SCOPE_ALL, TACTIC_SCOPE_ARENA},
    {"trinket", "Trinket", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
    {"dispel", "Dispel", TACTIC_SCOPE_ALL, 0},
    {"interrupt", "Interrupt", TACTIC_SCOPE_ALL, 0},
    {"defensive", "Defensive", TACTIC_SCOPE_ALL, 0},
    {"protect", "Protect", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
    {"fake", "Fake", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
    {"drink", "Drink", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND, 0},
    {"natural", "Natural", TACTIC_SCOPE_ALL, 0},
    {"focustarget", "FocusTarget", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
    {"stand", "Stand", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
    {"standranged", "StandRanged", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
    {"healreach", "HealReach", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
    {"hide", "Hide", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
    {"far14", "Far14", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
    {"far20", "Far20", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
    {"nochase", "NoChase", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
    {"far28", "Far28", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
    {"wide", "Wide", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
    {"circle", "Circle", TACTIC_SCOPE_ARENA, 0},
    {"circleall", "CircleAll", TACTIC_SCOPE_ARENA, 0},
    {"keepoff", "KeepOff", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
    {"keepoffranged", "KeepOffRanged", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
    {"stepout", "StepOut", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
    // PvE too: once the enemy has hidden, an open-world bot is in no PvP fight any more
    {"search", "Search", TACTIC_SCOPE_ALL, 0},
    {"keepoffidle", "KeepOffIdle", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
}};

// Playerbots.Tactics.<ConfigName>.*: one config table family per tactic (TacticsConfig.cpp, prefix from
// TACTIC_DEFINITIONS; ".playerbots config Playerbots.Tactics.<ConfigName>." prints them). Read at config load
// (TacticsConfig::Settings, indexed by TacticId).
struct TacticSettings
{
    // The target of the retired rows Enable and Scope (CF.335: the test constraint row `tactics` puts a tactic into a
    // bot's mask, the definition's DefaultScope says where it acts); never read
    bool Retired = false;
    // Skill gate (TacticGate.h), 0-100: KnownFromSkill, the skill from which a bot knows the tactic (0 = every bot,
    // 100 = none), moved per bot by Playerbots.Skill.KnowledgeSpread; below it the bot never uses the tactic.
    // UseChanceAtSkill1/99: the chance that a bot that knows the tactic uses it in a window of
    // Playerbots.Skill.NoticeWindowMs, lerped by skill (Playerbots.Skill.CurveExponent applies); one answer per bot,
    // tactic and window (a hash, not a roll per update). The defaults leave the tactic as the mask makes it.
    uint8 KnownFromSkill = 0;
    uint8 UseChanceAtSkill1 = 100;
    uint8 UseChanceAtSkill99 = 100;
};

// Playerbots.Tactics.<ConfigName>.*: each tactic's settings, indexed by TacticId (PlayerbotAIConfig::Tactics)
struct TacticsConfig
{
    std::array<TacticSettings, TACTIC_COUNT> Settings{};
};

template <typename Struct>
struct ConfigFamily;

// The config table families (TacticsConfig.cpp): one per tactic (the retired system switch
// Playerbots.Tactics.Enable is a row of ConfigTables.cpp)
ConfigFamily<TacticSettings> const& TacticSettingsFamily(uint32 index);

// The one instance (TacticsConfig.cpp), filled by the config walk. Only PlayerbotAIConfig's constructor calls this:
// readers use sPlayerbotAIConfig.Tactics.
TacticsConfig& TacticsConfigStorage();

constexpr uint32 TacticBit(TacticId id) { return 1u << static_cast<uint32>(id); }

constexpr uint8 TacticContextBit(TacticContext context)
{
    return static_cast<uint8>(1u << static_cast<uint32>(context));
}

constexpr bool ScopeAllows(uint8 scope, TacticContext context) { return (scope & TacticContextBit(context)) != 0; }

constexpr TacticContext ClassifyTacticContext(bool inArena, bool inBattleground, bool pvpFight)
{
    if (inArena)
        return TacticContext::Arena;

    if (inBattleground)
        return TacticContext::Battleground;

    return pvpFight ? TacticContext::OpenWorldPvp : TacticContext::Pve;
}

// The mask's half of PlayerbotAI::TacticEnabledHere: the tactic in the bot's mask and the context in its scope
constexpr bool IsTacticAllowed(uint32 mask, TacticId id, uint8 scope, TacticContext context)
{
    return (mask & TacticBit(id)) != 0 && ScopeAllows(scope, context);
}

// The contexts a tactic acts in when the bot's mask holds it (TacticDefinition::DefaultScope)
constexpr uint8 TacticDefaultScope(TacticId id) { return TACTIC_DEFINITIONS[static_cast<uint32>(id)].DefaultScope; }

// A tactic's base scope (TacticDefinition::BaseScope) and whether it holds the context
constexpr uint8 TacticBaseScope(TacticId id) { return TACTIC_DEFINITIONS[static_cast<uint32>(id)].BaseScope; }

constexpr bool TacticInBaseScope(TacticId id, TacticContext context)
{
    return ScopeAllows(TacticBaseScope(id), context);
}

// The tactics whose base scope holds the context
constexpr uint32 TacticsInBaseScope(TacticContext context)
{
    uint32 mask = 0;
    for (uint32 index = 0; index < TACTIC_COUNT; ++index)
    {
        if (ScopeAllows(TACTIC_DEFINITIONS[index].BaseScope, context))
            mask |= TacticBit(static_cast<TacticId>(index));
    }

    return mask;
}

// The tactics with a base scope: no mask edit takes them out there (CF.342)
constexpr uint32 TacticsWithBaseScope()
{
    uint32 mask = 0;
    for (uint32 index = 0; index < TACTIC_COUNT; ++index)
    {
        if (TACTIC_DEFINITIONS[index].BaseScope != 0)
            mask |= TacticBit(static_cast<TacticId>(index));
    }

    return mask;
}

// An engine knows only the arena and the battleground when it is built (AiFactory), so no base scope goes beyond them
constexpr bool TacticBaseScopesKnownAtBuild()
{
    for (TacticDefinition const& definition : TACTIC_DEFINITIONS)
    {
        if ((definition.BaseScope & ~(TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND)) != 0)
            return false;
    }

    return true;
}

static_assert(TacticBaseScopesKnownAtBuild(), "a tactic's base scope lies within Arena | Battleground");

// The gate of PlayerbotAI::TacticEnabledHere (CF.338, CF.335): on in the tactic's base scope, else by the mask's bit
// and the scope
constexpr bool TacticOnHere(uint8 baseScope, uint32 mask, TacticId id, uint8 scope, TacticContext context)
{
    return ScopeAllows(baseScope, context) || IsTacticAllowed(mask, id, scope, context);
}

// One entry per context: the tactics that the mask can turn on there, and those that are on with an empty mask
constexpr std::array<uint32, TACTIC_CONTEXT_COUNT> BuildTacticsByContext(uint8 TacticDefinition::*scope)
{
    std::array<uint32, TACTIC_CONTEXT_COUNT> table{};
    for (uint32 context = 0; context < TACTIC_CONTEXT_COUNT; ++context)
    {
        for (uint32 index = 0; index < TACTIC_COUNT; ++index)
        {
            if (ScopeAllows(TACTIC_DEFINITIONS[index].*scope, static_cast<TacticContext>(context)))
                table[context] |= TacticBit(static_cast<TacticId>(index));
        }
    }

    return table;
}

constexpr std::array<uint32, TACTIC_CONTEXT_COUNT> TACTICS_BY_MASK =
    BuildTacticsByContext(&TacticDefinition::DefaultScope);
constexpr std::array<uint32, TACTIC_CONTEXT_COUNT> TACTICS_BY_BASE =
    BuildTacticsByContext(&TacticDefinition::BaseScope);

// TacticOnHere holds for at least one tactic (BotTactics::AnyOn)
constexpr bool AnyTacticOnHere(uint32 mask, TacticContext context)
{
    uint32 const index = static_cast<uint32>(context);
    return ((mask & TACTICS_BY_MASK[index]) | TACTICS_BY_BASE[index]) != 0;
}

#endif
