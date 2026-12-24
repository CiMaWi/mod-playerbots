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

// The numbers of the focus target (G4e, Playerbots.Tactics.FocusTarget.*), read once at config load
// (PlayerbotAIConfig::TacticFocus); the initial values are the defaults (proposals, not tuned). Kept apart from
// ArenaFocusTarget.h so that the logic can change without rebuilding every PlayerbotAIConfig.h user. Config table
// rows: ArenaFocusConfig.cpp (".playerbots config Playerbots.Tactics.FocusTarget." prints them).
struct FocusConfig
{
    // The target of the retired rows (the keys of the removed tactics Hold and Plan, old configs may still set them);
    // never read
    bool Retired = false;
    // The chance the picker takes the group's moon over the enemy healer, lerped by Teamwork, and the score an
    // interrupt on the focus gains over other casts of its kind
    uint32 FocusTargetMoonPctAtTeamwork1 = 50;
    uint32 FocusTargetMoonPctAtTeamwork99 = 100;
    uint32 FocusTargetKickBonus = 50;
};

extern ConfigFamily<FocusConfig> const RetiredHoldFamily;
extern ConfigFamily<FocusConfig> const RetiredPlanFamily;
extern ConfigFamily<FocusConfig> const RetiredFocusFamily;
extern ConfigFamily<FocusConfig> const FocusTargetFamily;

// The one instance (ArenaFocusConfig.cpp), filled by the config walk. Only PlayerbotAIConfig's constructor calls this:
// readers use sPlayerbotAIConfig.TacticFocus.
FocusConfig& FocusConfigStorage();

#endif
