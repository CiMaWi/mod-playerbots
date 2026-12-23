/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ARENADRINKCONFIG_H
#define _PLAYERBOT_ARENADRINKCONFIG_H

#include "Define.h"

template <typename Struct>
struct ConfigFamily;

// The numbers of the Drink tactic (Playerbots.Tactics.Drink.*, G3b), read once at config load
// (PlayerbotAIConfig::TacticDrink); the initial values are the conf.dist defaults (proposals). Kept apart from the pure
// policy header (ArenaDrink.h) so that the policy can change without rebuilding every PlayerbotAIConfig.h user.
// Drink: before the gates open (more than PrepMinLeftMs left, mana below PrepBelowPct, effort at least PrepEffortMin),
// and in a safe window (out of combat, mana below SafeBelowPct, healers SafeBelowPctHealer, no enemy within
// EnemyYards or in sight, none seen for QuietMs, the partner above PartnerMinHpPct, effort at least EffortMin); an
// enemy within BreakEnemyYards stands the bot up. A bot without drinks logs at most every NoDrinkLogMs. With the tactic
// on, a bot that knows it (KnownFromSkill) in an arena or battleground drinks only by these rules: the old food rule's
// drink (mana below HighMana, no look at enemies) is off for it there; below KnownFromSkill the old rule runs
// unchanged.
struct DrinkConfig
{
    uint32 KnownFromSkill = 45;
    uint32 EffortMin = 30;         // safe-window drinks need this effort
    uint32 PrepEffortMin = 10;     // preparation drinks need this effort
    uint32 PrepBelowPct = 95;      // preparation: mana below this
    uint32 PrepMinLeftMs = 12000;  // preparation: more than this left until the gates open
    uint32 SafeBelowPct = 60;      // safe window: mana below this
    uint32 SafeBelowPctHealer = 70;
    uint32 EnemyYards = 30;       // no enemy within this
    uint32 QuietMs = 2000;        // no enemy seen for this long
    uint32 PartnerMinHpPct = 50;  // the partner above this
    uint32 BreakEnemyYards = 20;  // an enemy within this stands the bot up
    uint32 NoDrinkLogMs = 60000;  // the "no drink" log line at most this often per bot
};

extern ConfigFamily<DrinkConfig> const DrinkFamily;

// The one instance (ArenaDrinkConfig.cpp), filled by the config walk. Only PlayerbotAIConfig's constructor calls this:
// readers use sPlayerbotAIConfig.TacticDrink.
DrinkConfig& DrinkConfigStorage();

#endif
