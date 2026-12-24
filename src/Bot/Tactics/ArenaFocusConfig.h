/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ARENAFOCUSCONFIG_H
#define _PLAYERBOT_ARENAFOCUSCONFIG_H

#include "Define.h"

template <typename Struct>
struct ConfigFamily;

// The keys of the removed tactics Hold, Plan, Interrupt and FocusTarget: known, so an old config that sets one gets no
// warning, and never read. Rows: ArenaFocusConfig.cpp.
struct FocusConfig
{
    bool Retired = false;  // the target of every row
};

extern ConfigFamily<FocusConfig> const RetiredHoldFamily;
extern ConfigFamily<FocusConfig> const RetiredPlanFamily;
extern ConfigFamily<FocusConfig> const RetiredFocusFamily;
extern ConfigFamily<FocusConfig> const RetiredDispelFamily;
extern ConfigFamily<FocusConfig> const RetiredInterruptFamily;
extern ConfigFamily<FocusConfig> const RetiredFocusTargetFamily;

// The one instance (ArenaFocusConfig.cpp); only PlayerbotAIConfig's constructor calls this.
FocusConfig& FocusConfigStorage();

#endif
