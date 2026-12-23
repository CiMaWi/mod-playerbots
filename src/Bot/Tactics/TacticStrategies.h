/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TACTICSTRATEGIES_H
#define _PLAYERBOT_TACTICSTRATEGIES_H

#include <array>

#include "TacticIds.h"

// The strategies the tactics put into a bot's engines (CF.335): one list for AiFactory, which builds the engines, and
// for the test constraint row `tactics`, which adds and removes them on a running bot (TestConstraintStates.cpp). A
// row is wanted when the bot's mask holds one of its tactics or the engine's build context lies in a base scope of one
// (CF.338: cc and owncc in an arena's engine); its triggers and multipliers test the tactic's gate at run time.
// Protect, Fake, Natural, Jump, FocusTarget, Stand, StandRanged, HealReach, Hide, Far14, Far20, NoChase, Far28,
// Wide, Circle, CircleAll, KeepOff, KeepOffRanged, KeepOffIdle and StepOut have no strategy of their own: their hooks
// and followers test the gate.
enum class TacticEngine : uint8
{
    Combat,
    BattlegroundNonCombat,  // the non-combat engine of a bot in a battleground (the prep drink)
    NonCombat               // the non-combat engine anywhere
};

struct TacticStrategyRow
{
    uint32 Tactics;  // the tactics that want the strategy
    char const* Strategy;
    TacticEngine Engine;
    bool ArenaOnly;  // only in an engine built in an arena
    bool Cleanser;   // only for a class that dispels its partner's crowd control
};

constexpr uint32 TACTICS_HOLD_PLAN = TacticBit(TacticId::Hold) | TacticBit(TacticId::Plan);
constexpr uint32 TACTICS_CC = TacticBit(TacticId::Cc) | TacticBit(TacticId::OwnCc);

constexpr std::array<TacticStrategyRow, 13> TACTIC_STRATEGY_ROWS = {{
    {TACTICS_HOLD_PLAN, "pvp hold", TacticEngine::Combat, false, false},
    {TACTICS_HOLD_PLAN, "arena focus", TacticEngine::Combat, true, false},
    {TACTICS_CC, "tactic cc", TacticEngine::Combat, false, false},
    {TACTICS_CC, "pvp cc", TacticEngine::Combat, false, false},
    {TacticBit(TacticId::Trinket), "tactic trinket", TacticEngine::Combat, false, false},
    {TacticBit(TacticId::Trinket), "pvp trinket", TacticEngine::Combat, false, false},
    {TacticBit(TacticId::Interrupt), "tactic interrupt", TacticEngine::Combat, false, false},
    {TacticBit(TacticId::Defensive), "tactic defensive", TacticEngine::Combat, false, false},
    {TacticBit(TacticId::Drink), "tactic drink", TacticEngine::Combat, false, false},
    {TacticBit(TacticId::Dispel), "tactic dispel", TacticEngine::Combat, false, true},
    {TacticBit(TacticId::Drink), "tactic drink", TacticEngine::BattlegroundNonCombat, false, false},
    {TacticBit(TacticId::Search), "tactic search", TacticEngine::Combat, false, false},
    {TacticBit(TacticId::Search), "tactic search", TacticEngine::NonCombat, false, false},
}};

// The classes whose cleanses free a partner of crowd control: paladin 2, priest 5, shaman 7 (SharedDefines.h's
// Classes; the number here keeps the header free of the core, so tests/tactics-selftest compiles it alone)
constexpr bool TacticCleanser(uint8 classId) { return classId == 2 || classId == 5 || classId == 7; }

// Is the row's strategy in an engine built in this context for a bot with this mask
constexpr bool TacticRowWanted(TacticStrategyRow const& row, uint32 mask, TacticContext built, bool cleanser)
{
    return ((mask | TacticsInBaseScope(built)) & row.Tactics) != 0 &&
           (!row.ArenaOnly || built == TacticContext::Arena) && (!row.Cleanser || cleanser);
}

#endif
