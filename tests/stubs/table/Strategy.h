/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TESTS_STUB_STRATEGY_H
#define PLAYERBOTS_TESTS_STUB_STRATEGY_H

// The class tables' one name from the engine's Strategy.h (src/Bot/Engine/Strategy/Strategy.h), so
// tests/spec-table-selftest.cpp compiles the real tables without the core

enum StrategyType : unsigned
{
    STRATEGY_TYPE_GENERIC = 0,
    STRATEGY_TYPE_COMBAT = 1,
    STRATEGY_TYPE_NONCOMBAT = 2,
    STRATEGY_TYPE_TANK = 4,
    STRATEGY_TYPE_DPS = 8,
    STRATEGY_TYPE_HEAL = 16,
    STRATEGY_TYPE_RANGED = 32,
    STRATEGY_TYPE_MELEE = 64,
    STRATEGY_TYPE_REACTION = 128
};

#endif
