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
class SpellInfo;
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
    float hold = 3.0f;      // seconds between two switches (TargetRules::HOLD_MS)
    float ehp = 0.0f;        // for each 10000 health and armour the bot's damage must get through
    float teamEhp = 0.0f;    // the same as the mean over the group's damage dealers
    float teamReach = 0.0f;  // for each second of way, the mean over the group's damage dealers
    float held = 0.0f;       // it is stunned or otherwise without control, and stays so under damage
    float press = 3.0f;      // seconds of way at which a big cooldown is pressed (TargetRules::NEAR_S)
    float lust = 0.5f;       // the share of damage dealers that must profit from the team's haste
    float gap = 0.0f;        // seconds without a dispel or mark after one, but for a lost control or an immunity
    float redot = 0.0f;      // seconds before removed damage over time is put back
    float seen = 0.0f;       // 1: a healer by what the bot saw
    float worth = 0.0f;      // 1: the rule of VG15 for dispels and marks
    float life = 0.0f;       // the share of the estimated team damage that players take, 0 = the rule's own
    float totem = 0.0f;      // the least worth of a totem that is struck, 1 to 3; 0 = none
    float totemFree = 0.0f;  // 1: only while the bot's own target is out of its reach
    float totemHeal = 0.0f;  // 1: healers strike too
    float pet = -1000.0f;    // what an enemy's pet weighs beside a player; -1000 = no pet is weighed
    float petLock = 0.0f;    // added for a warlock's pet
    float pressed = 0.0f;    // 1: under a melee enemy no dispel of an enemy but an immunity
    float quiet = 0.0f;      // 1: no dispel of the lowest worth, no new mark on the same enemy for 20 s
};

Variant const& Of(PlayerbotAI* botAI);
float Extra(PlayerbotAI* botAI, Variant const& variant, Unit* unit, bool healer);
void Compare(Player const* enemy, bool healer, bool byBar);
uint32 Held(PlayerbotAI* botAI, uint32 changedMs);  // on the scale of HOLD_MS
float Press(PlayerbotAI* botAI);
float Lust(PlayerbotAI* botAI);
bool MayDispel(PlayerbotAI* botAI, SpellInfo const* info, Unit* target);
void NoteCast(PlayerbotAI* botAI, SpellInfo const* info);
bool Worth(PlayerbotAI* botAI);
bool Quiet(PlayerbotAI* botAI);
float LifeShare(PlayerbotAI* botAI, float rule);
bool MayMark(PlayerbotAI* botAI, Unit* target);
}  // namespace TargetTrial

#endif
