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
    Los,
    Pillar,
    Kite,
    Drink,
    Natural,
    Jump,
    FocusTarget,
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
    // Harness arguments and GM output; the config key part is ConfigName (Playerbots.Tactics.<ConfigName>.Enable)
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
    {"los", "Los", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
    {"pillar", "Pillar", TACTIC_SCOPE_ARENA, 0},
    {"kite", "Kite", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
    {"drink", "Drink", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND, 0},
    {"natural", "Natural", TACTIC_SCOPE_ALL, 0},
    {"jump", "Jump", TACTIC_SCOPE_ARENA, 0},
    {"focustarget", "FocusTarget", TACTIC_SCOPE_ARENA | TACTIC_SCOPE_BATTLEGROUND | TACTIC_SCOPE_WORLD, 0},
}};

// Playerbots.Tactics.<ConfigName>.*: one config table family per tactic (TacticsConfig.cpp, prefix from
// TACTIC_DEFINITIONS; ".playerbots config Playerbots.Tactics.<ConfigName>." prints them). Read at config load
// (TacticsConfig::Settings, indexed by TacticId).
struct TacticSettings
{
    // Enable (listed in conf.dist): the tactic is in every bot's mask while Playerbots.Tactics.Enable is 1
    bool Enable = false;
    // Scope: a comma list of the contexts the tactic acts in: Arena, Battleground, World (open-world PvP: duels and
    // PvP combat outside battlegrounds), Pve, or All / None (any case). An unknown or empty entry logs a warning and
    // keeps the default, the definition's DefaultScope. ScopeText is the text read, Scope its mask.
    std::string ScopeText;
    uint8 Scope = 0;
    // Skill gate (TacticGate.h), 0-100: KnownFromSkill, the skill from which a bot knows the tactic (0 = every bot,
    // 100 = none), moved per bot by Playerbots.Skill.KnowledgeSpread; below it the bot never uses the tactic.
    // UseChanceAtSkill1/99: the chance that a bot that knows the tactic uses it in a window of
    // Playerbots.Skill.NoticeWindowMs, lerped by skill (Playerbots.Skill.CurveExponent applies); one answer per bot,
    // tactic and window (a hash, not a roll per update). The defaults leave the tactic as Enable and Scope make it.
    uint8 KnownFromSkill = 0;
    uint8 UseChanceAtSkill1 = 100;
    uint8 UseChanceAtSkill99 = 100;
};

// Playerbots.Tactics.*: the system switch, each tactic's settings (indexed by TacticId) and the mask of the tactics
// enabled in config (0 while the system is off) (PlayerbotAIConfig::Tactics)
struct TacticsConfig
{
    bool Enable = false;
    std::array<TacticSettings, TACTIC_COUNT> Settings{};
    uint32 ConfigMask = 0;
};

template <typename Struct>
struct ConfigFamily;

// The config table families (TacticsConfig.cpp): one per tactic, its defaults from TACTIC_DEFINITIONS, and the
// system switch Playerbots.Tactics.Enable, whose Finish computes ConfigMask (walk it after the tactics)
ConfigFamily<TacticSettings> const& TacticSettingsFamily(uint32 index);
extern ConfigFamily<TacticsConfig> const TacticsEnableFamily;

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

// The gate of PlayerbotAI::TacticEnabledHere: the system on, the tactic in the bot's mask and the context in its scope
constexpr bool IsTacticAllowed(bool tacticsEnable, uint32 mask, TacticId id, uint8 scope, TacticContext context)
{
    return tacticsEnable && (mask & TacticBit(id)) != 0 && ScopeAllows(scope, context);
}

// A tactic's base scope (TacticDefinition::BaseScope) and whether it holds the context
constexpr uint8 TacticBaseScope(TacticId id) { return TACTIC_DEFINITIONS[static_cast<uint32>(id)].BaseScope; }

constexpr bool TacticInBaseScope(TacticId id, TacticContext context)
{
    return ScopeAllows(TacticBaseScope(id), context);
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

// The gate of PlayerbotAI::TacticEnabledHere (CF.338): on in the tactic's base scope, else IsTacticAllowed
constexpr bool TacticOnHere(uint8 baseScope, bool tacticsEnable, uint32 mask, TacticId id, uint8 scope,
                            TacticContext context)
{
    return ScopeAllows(baseScope, context) || IsTacticAllowed(tacticsEnable, mask, id, scope, context);
}

// The tactics that do not work yet: they go into an engine by their own Enable only, not with the PvP harness
constexpr bool TacticNotYet(TacticId id) { return id == TacticId::Los || id == TacticId::Jump; }

// Does the strategy "tactic <x>" go into an engine (AiFactory.cpp, CcTacticStrategy.cpp): the system on, and the
// tactic's own Enable or, for a tactic that works, the PvP harness on (PlayerbotAIConfig::TacticStrategyWanted reads
// the three from the config)
constexpr bool TacticStrategyWanted(bool tacticsEnable, TacticId id, bool ownEnable, bool harnessOn)
{
    return tacticsEnable && (ownEnable || (harnessOn && !TacticNotYet(id)));
}

#endif
