/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ARENAKITECONFIG_H
#define _PLAYERBOT_ARENAKITECONFIG_H

#include "Define.h"

template <typename Struct>
struct ConfigFamily;

// The numbers of the Kite tactic (Playerbots.Tactics.Kite.*, G3a) and the Jump tactic (Playerbots.Tactics.Jump.*, G2g),
// read once at config load (PlayerbotAIConfig::TacticKite, TacticJump); the initial values are the conf.dist defaults
// (proposals). Kept apart from the pure policy headers (ArenaKite.h, ArenaJump.h) so that the policy can change without
// rebuilding every PlayerbotAIConfig.h user.
// Kite: a healer or caster with an enemy melee on it (within MeleeYards, targeting it) kites: the class snare first
// (SnareFirst), then a pillar step (PillarMaxYards), a tested jump spot (JumpMinSavedYards) or a StepYards step towards
// a partner at least PartnerMinYards away, at most every StepIntervalMs. A bot below EffortMin gives up after
// GiveUpMsAtEffort0, one at effort 100 after GiveUpMsAtEffort100; an episode ends after EpisodeMs. From
// MemoryFromSkill the bot reads where enemies broke line of sight in the last MemoryWindowMs. Below KnownFromSkill
// (PanicBelowSkill) the old flee stays.
struct KiteConfig
{
    uint32 KnownFromSkill = 40;    // below it the bot runs (flee) or keeps casting
    uint32 EffortMin = 20;         // below it the bot gives up after GiveUpMsAtEffort0
    uint32 MeleeYards = 8;         // "melee on me": an enemy melee within this that targets the bot
    uint32 StepYards = 9;          // one kite step towards the partner (8-10 yd)
    uint32 StepIntervalMs = 1500;  // a kite step at most this often
    uint32 EpisodeMs = 20000;      // a kite episode ends after this
    uint32 GiveUpMsAtEffort0 = 3000;
    uint32 GiveUpMsAtEffort100 = 12000;
    uint32 SnareFirst = 1;         // 1: the class snare before the steps
    uint32 PillarMaxYards = 12;    // a pillar point at most this far
    uint32 PartnerMinYards = 12;   // a step towards a partner at least this far (so that it can peel)
    uint32 JumpMinSavedYards = 6;  // a tested jump spot only when it saves this much way
    uint32 MemoryFromSkill = 60;   // Foresight: reads the opponent memory's LOS breaks
    uint32 MemoryWindowMs = 15000;
    uint32 PanicBelowSkill = 40;  // below it the bot panics (flee) instead of kiting
};

// Jump: only measured spots; aggression at least ChaseFromAggression jumps down to chase, caution at least
// EscapeFromCaution to escape; MinSavedYards the way a jump must save; LandingTolX10 the landing tolerance in tenths
// of a yard; Test*: the numbers of `.playerbots tactics jump test`.
struct JumpConfig
{
    uint32 KnownFromSkill = 70;
    uint32 ChaseFromAggression = 60;  // aggressive bots jump down to chase
    uint32 EscapeFromCaution = 40;    // cautious bots jump to escape
    uint32 MinSavedYards = 6;
    uint32 LandingTolX10 = 20;  // landing tolerance in tenths of a yard (2.0 yd)
    uint32 TestJumps = 10;      // jumps per spot in "tactics jump test"
    uint32 TestWalkTimeoutMs = 12000;
    uint32 TestAirTimeoutMs = 6000;
    uint32 TestSettleMs = 1500;
    uint32 TestMaxStuckMs = 8000;
};

extern ConfigFamily<KiteConfig> const KiteFamily;
extern ConfigFamily<JumpConfig> const JumpFamily;

// The one instance (ArenaKiteConfig.cpp), filled by the config walk. Only PlayerbotAIConfig's constructor calls this:
// readers use sPlayerbotAIConfig.TacticKite.
KiteConfig& KiteConfigStorage();

// The one instance (ArenaKiteConfig.cpp), filled by the config walk. Only PlayerbotAIConfig's constructor calls this:
// readers use sPlayerbotAIConfig.TacticJump.
JumpConfig& JumpConfigStorage();

#endif
