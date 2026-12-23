/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CONTROLTRIAL_H
#define PLAYERBOTS_CONTROLTRIAL_H

#include <string>

#include "Define.h"

class Player;
class PlayerbotAI;
class Unit;

// Trials of the plan pvp/control, never for a landing: 128 variants of the control and interrupt rules, chosen per
// side by the harness tactics cv1, cv2 .. cv64 (their sum is the number) and read from the file named by the
// environment variable LAB_CONTROL_TRIALS, once a start: lines "<number> key=value ...". Variant 0 is today's rule.
namespace ControlTrial
{
struct Variant
{
    float pick = 0.0f;      // 1: the control target by the score below, 0: the highest maximum health
    float healer = 0.0f;    // it is a healer
    float healKill = 0.0f;  // it is a healer while another enemy is at or below killPct
    float killPct = 60.0f;
    float caster = 0.0f;     // a ranged damage dealer
    float melee = 0.0f;      // a melee damage dealer
    float casting = 0.0f;    // it casts now
    float peel = 0.0f;       // times the missing health share of the mate it attacks
    float peelHeal = 0.0f;   // it attacks a healer of ours
    float pool = 0.0f;       // for each 10000 maximum health
    float hurt = 0.0f;       // times its missing health share
    float mates = 0.0f;      // for each mate that has it as target
    float dist = 0.0f;       // for each 10 yd
    float floor = -1000.0f;  // no control below this score
    float claims = 0.0f;     // 1: a unit a mate controls, casts control at or claimed is passed over for another
    float chain = 0.0f;      // 1: chains on
    float dotGuard = 0.0f;   // 1: no breakable control on a unit with the team's periodic damage
    float aoeGuard = 0.0f;   // 1: no area damage over a held enemy
    float petOff = 0.0f;     // 1: pets leave a held enemy
    float exclAll = 0.0f;    // 1: every held enemy is kept out
    float minMs = 3000.0f;   // the least expected duration of a control
    float keepMs = 3000.0f;  // how long the control target is kept
    float own = 0.0f;        // 1: the own target may be controlled when no other enemy is left in reach
    float patient = 1.0f;    // times the wait of a patient bot for a kill window
    float irank = 0.0f;      // an interrupt takes only casts of at least this rank
    float ihurt = 80.0f;     // a heal on a unit below this health % ranks highest
    float idr = 0.0f;        // 1: a control that would land immune is not worth an interrupt
    float irows = 0.0f;      // 1: every interrupt tool answers the own target's cast and any other enemy's
    float ifirst = 0.0f;     // 1: an interrupt goes before a dispel
    float ibreak = 0.0f;     // 1: the own cast is broken off for an interrupt that would come too late after it
    float bfree = 0.0f;      // 1: no control that damage breaks on a unit a mate has as target
    float burst = 0.0f;      // it has an offensive cooldown running
    float solid = 1.0f;      // times the length of a control that damage does not break, in the choice of the control
    float maxCast = 0.0f;    // no control with a longer cast (ms), 0 for any
    float selfHp = 0.0f;     // the bot at or below this health %: the player that beats it is controlled first, its own
                             // target too
    float selfAny = 0.0f;    // 1: a ranged enemy that has the bot as target counts too
    float dheal = 0.0f;      // a healer with a member at or below this health % dispels only a lost control
    float arms = 0.0f;       // an Arms warrior swaps the stance to pummel
    float killStun = 0.0f;   // the own target at or below this health % is stunned (or horrified), never with a control
                             // that damage breaks or that keeps damage out
    float refit = 0.0f;      // 1: a control target is kept only while a ready control lands on it
    float nodelay = 0.0f;    // 1: a control chosen needs no reaction of its own
    float offgcd = 0.0f;     // 1: a probe, no way to play: controls ignore the global cooldown
    float silKill = 0.0f;    // 1: Strangulate, 2: every silence, on a healer that is the own target (killStun)
    float stay = 0.0f;       // 1: a mate's target gets only a stun or a horror (no Cyclone, no Banish)
    float ihold = 0.0f;      // 1: nothing below the highest rank while an enemy healer stands in the tool's range
};

Variant const& Of(PlayerbotAI* botAI);
bool Loaded();
float Score(PlayerbotAI* botAI, Variant const& variant, Unit* unit, bool killOpen);
bool KillOpen(PlayerbotAI* botAI, Variant const& variant, Unit* besides);
bool HealerInRange(PlayerbotAI* botAI, float range);
// The enemy player that beats the bot while it is hurt, nullptr for none
Unit* Beater(PlayerbotAI* botAI, Variant const& variant);
// Why a bot with a control ready did not use it, summed by class into the file LAB_CONTROL_WHY
enum class Why : uint8
{
    NoneReady,
    Busy,
    FarOnly,
    Taken,
    NoFit,
    Floor,
    Immune,
    Held,
    Waits,
    Healing,
    NoRow,
    ChainWait,
    Sight,
    Picked,
    Refused,
    Able,
    Skill,
    OtherVeto,
    Gcd,
    Moving,
    Power,
    Cooldown,
    Range,
    Sees,
    Target,
    Impossible,
    Failed,
    Cast,
    Max
};
void Note(Player* bot, Why why);
bool HealsFirst(PlayerbotAI* botAI);
// A control (row of CC_OPTIONS) for the own target: it keeps the target in place or silent and damage does not break it
bool KillRow(Variant const& variant, uint8 row, Unit* target);
bool MateTargets(Player* bot, Unit* unit);
// The rows added for the trial act only where it says so
bool RowOff(PlayerbotAI* botAI, std::string const& action);
}  // namespace ControlTrial

#endif
