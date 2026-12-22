/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TARGETTRIAL_H
#define PLAYERBOTS_TARGETTRIAL_H

#include <array>
#include <memory>
#include <string>

#include "Define.h"
#include "TargetRules.h"

class PlayerbotAI;
class Unit;

// Trials of the plan pvp/targets, never for a landing: 32 variants of the target weights, chosen per side by the
// harness tactics tv1, tv2, tv4, tv8 and tv16 (their sum is the number) and read from the file named by the environment
// variable TARGET_TRIALS, once a start: lines "<number> key=value ...".
namespace TargetTrial
{
struct Variant
{
    TargetRules::Weights weights;
    // Terms for what an enemy is, for a melee and a ranged attacker
    float healerM = 0.0f;
    float healerR = 0.0f;
    float armorM = 0.0f;  // for plate; cloth 0, leather and mail between
    float armorR = 0.0f;
    float casterM = 0.0f;  // a ranged damage dealer
    float casterR = 0.0f;
    float poolM = 0.0f;  // for each 10000 health it has now
    float poolR = 0.0f;
    float onMe = 0.0f;      // it attacks the bot
    float onHealer = 0.0f;  // it attacks a healer of the bot's group
};

Variant const& Of(PlayerbotAI* botAI);
float Extra(PlayerbotAI* botAI, Variant const& variant, Unit* unit);
}  // namespace TargetTrial

#endif
