/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ARENACCCONFIG_H
#define _PLAYERBOT_ARENACCCONFIG_H

#include "Common.h"

template <typename Struct>
struct ConfigFamily;

// The numbers of crowd control (Playerbots.Tactics.Cc.*) and its avoidance (Playerbots.Tactics.Avoid.*), read once at
// config load (PlayerbotAIConfig::TacticCc); the initial values are the conf.dist defaults (proposals, G6a tunes them).
// Kept apart from ArenaCc.h so that the policy can change without rebuilding every PlayerbotAIConfig.h user.
// Config table rows: ArenaCcConfig.cpp (Cc, Avoid families; ".playerbots config Playerbots.Tactics." prints them).
struct CcConfig
{
    // The bot's own crowd control (the Cc tactic). Cc: from DrAwareFromSkill (Knowledge) a bot remembers the CC it saw
    // land on each enemy, like a DR addon (never the server's own counters): it casts nothing its memory says lands
    // immune or for less than MinExpectedMs. Below it the bot casts into DR. DrMissPct is the share of CC seen landing
    // on a started count that the memory misses (Knowledge). WrongTargetPct: the CC goes on whoever is near instead of
    // the CC target (Wisdom; one answer per bot and 10 s). A patient bot (the Patience trait above 50) holds its CC up
    // to PatientHoldMs x its patience for the kill window.
    uint32 CcDrAwareFromSkill = 40;   // Knowledge: from it the bot remembers the CC it saw land (addon-level, DT.12)
    uint32 CcMinExpectedMs = 1500;    // a DR-aware bot casts no CC that would last less
    uint32 CcDrMissPctAtSkill1 = 40;  // a CC seen landing that the memory misses (Knowledge)
    uint32 CcDrMissPctAtSkill99 = 0;
    uint32 CcWrongTargetPctAtSkill1 = 50;  // the CC goes on whoever is near instead of the CC target (Wisdom)
    uint32 CcWrongTargetPctAtSkill99 = 0;
    uint32 CcPatientHoldMs = 3000;  // a patient bot (Patience 100) holds its CC this long for the kill window
    // G4c-b: 1 = the bot remembers the dispels and trinkets of each enemy it saw this match (the opponent memory)
    uint32 CcOpponentMemoryEnable = 0;
    // The bot's own CC kept (OwnCc). Avoid: OwnBreakPct is the share of the bot's
    // damage that breaks its team's breakable CC (Focus); from OwnBreakNeverFromSkill (Focus) a bot never breaks it
    // (100: every bot below full ability can).
    uint32 AvoidOwnBreakPctAtSkill1 = 60;  // the bot's damage breaks its team's CC (Focus)
    uint32 AvoidOwnBreakPctAtSkill99 = 5;
    uint32 AvoidOwnBreakNeverFromSkill = 65;  // Focus: from it a bot never breaks its team's CC (G4b)
    // G4c-b own-break guards of OwnCc (1 = on; 0 = G4b-b's behaviour)
    uint32 AvoidAoeGuardEnable = 0;       // no area, cone or chain spell whose reach covers a held enemy
    uint32 AvoidAoeGuardMarginYards = 2;  // added to the spell's radius (the enemy's movement and size)
    uint32 AvoidDotGuardEnable = 0;       // no damage-breakable CC on a target the team's periodic damage hits
    // G6d-a: the classes (a class mask, 1 << (class - 1)) whose bots skip a guard (0: every bot keeps it)
    uint32 AvoidAoeGuardExemptClasses = 0;
    uint32 AvoidDotGuardExemptClasses = 0;
    uint32 AvoidPetCallOffEnable = 0;     // the bot's pet stops attacking a held enemy
    uint32 AvoidExcludeFightEnemies = 0;  // the held enemies of "fight enemies" are kept out too (review NOTE 7)
};

extern ConfigFamily<CcConfig> const CcFamily;
extern ConfigFamily<CcConfig> const AvoidFamily;

// The one instance (ArenaCcConfig.cpp), filled by the config walk. Only PlayerbotAIConfig's constructor calls this:
// readers use sPlayerbotAIConfig.TacticCc.
CcConfig& CcConfigStorage();

#endif
