/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TACTICSTRATEGIES_H
#define _PLAYERBOT_TACTICSTRATEGIES_H

#include <array>

#include "TacticIds.h"

// The strategies the tactics put into a bot's combat engine (CF.335): one list for AiFactory, which builds the engines,
// and for the test constraint row `tactics`, which adds and removes them on a running bot (TestConstraintStates.cpp). A
// row is wanted when the bot's mask holds one of its tactics or the engine's build context lies in a base scope of one
// (CF.338: cc against players, owncc in matches); its triggers and multipliers test the tactic's gate at run time.
// Fake, Natural, Stand, StandRanged, HealReach, Hide, Far14, Far20, NoChase, Far28, Wide, Circle,
// CircleAll, KeepOff, KeepOffRanged, KeepOffIdle and StepOut have no strategy of their own: their hooks and followers
// test the gate.
enum class TacticEngine : uint8
{
    Combat,
    NonCombat
};

struct TacticStrategyRow
{
    uint32 Tactics;  // the tactics that want the strategy
    char const* Strategy;
    TacticEngine Engine;
};

constexpr uint32 TACTICS_CC = TacticBit(TacticId::Cc) | TacticBit(TacticId::OwnCc);
// Where healers stand (positioning): in the base scope, with no strategy
constexpr uint32 TACTICS_COVER =
    TacticBit(TacticId::Stand) | TacticBit(TacticId::KeepOff) | TacticBit(TacticId::Far28) | TacticBit(TacticId::Hide);

constexpr std::array<TacticStrategyRow, 4> TACTIC_STRATEGY_ROWS = {{
    {TACTICS_CC, "tactic cc", TacticEngine::Combat},
    {TACTICS_CC, "pvp cc", TacticEngine::Combat},
    {TacticBit(TacticId::Search), "tactic search", TacticEngine::Combat},
    {TacticBit(TacticId::Search), "tactic search", TacticEngine::NonCombat},
}};

// Is the row's strategy in an engine built in this context for a bot with this mask
constexpr bool TacticRowWanted(TacticStrategyRow const& row, uint32 mask, TacticContext built)
{
    uint32 base = TacticsInBaseScope(built);
    // A fight with players outside of a match begins in an engine that stands already
    if (built == TacticContext::Pve)
        base |= TacticsInBaseScope(TacticContext::OpenWorldPvp);
    return ((mask | base) & row.Tactics) != 0;
}

#endif
