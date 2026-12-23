/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PLAYERTARGETPICK_H
#define PLAYERBOTS_PLAYERTARGETPICK_H

#include <array>
#include <cstddef>
#include <vector>

#include "Common.h"
#include "ObjectGuid.h"
#include "TargetRules.h"

class Player;
class PlayerbotAI;
class Unit;

// PvP targets VG2 to VG4: the one answer to "which enemy player does this bot fight" (TargetRules.h). "dps target",
// "tank target" and "enemy player target" all ask it, so two choosers never pull a bot to and fro. It reads only what a
// player sees: health, distance, shown auras, cast bars, whom others fight; no talent, no cooldown, no hidden enemy.
namespace TargetPick
{
constexpr std::size_t ENEMIES_MAX = 8;           // as many as the list of fight enemies holds
constexpr std::size_t SIGHTS = 2 * ENEMIES_MAX;  // room for enemies that come and go
constexpr uint32 KEEP_MS = 250;           // [E] an answer is kept this long: "dps target" is read several times a tick
constexpr uint32 SHARES_KEEP_MS = 60000;  // how often the spec's kinds of damage are read again
constexpr uint32 HUMAN_DWELL_MS = 2500;   // [E] a person fights an enemy for so long: it wants it dead
constexpr uint32 HUMAN_GAP_MS = 1500;     // [E] not seen to for so long: it begins anew
constexpr uint32 RETURN_MS = 5000;        // a target taken again within this counts as a return
constexpr uint32 COMMITMENT_GAP_MS = 10000;  // no target for longer: the next one is a new fight's first

// What the bot itself saw of an enemy
struct Sight
{
    ObjectGuid unit;
    uint32 seenMs = 0;
    uint32 readMs = 0;
    uint32 healReadMs = 0;
    uint32 humanMs = 0;      // a person fights it since
    uint32 humanReadMs = 0;  // and still did then
    float healed = 0.0f;
    TargetRules::Chase chase;
};

// What a big damage cooldown asks of an enemy player (CooldownRules::DecideForPlayer)
struct Press
{
    float passes = 1.0f;  // the share of the bot's damage its shown auras let through
    float reachS = 0.0f;
    bool reaches = true;  // it sees the enemy and is in its own reach within NEAR_S
};

struct State
{
    std::array<Sight, SIGHTS> sights;

    // The kept answer
    bool answered = false;
    bool players = false;
    uint32 answerMs = 0;
    ObjectGuid answerFor;  // the current target it was given for
    ObjectGuid answer;
    TargetRules::Reason reason = TargetRules::Reason::Keep;
    float margin = 0.0f;

    // The commitment
    ObjectGuid target;  // whom the bot fights, a creature too, kept after it is gone
    uint32 sinceMs = 0;
    uint32 crossedMs = 0;  // its last step in this fight from a player to a creature or back, 0: none
    uint32 lastMs = 0;     // the last reading that still had it as the target
    ObjectGuid finished;   // the nearly dead creature a player waits for, and since when
    uint32 finishedMs = 0;
    ObjectGuid left;  // the last player it left
    uint32 leftMs = 0;
    uint32 sampleMs = 0;

    // The last Order's enemies
    std::array<ObjectGuid, ENEMIES_MAX> ordered;
    uint32 orderedMs = 0;

    // The last PressOn, kept KEEP_MS: every ready cooldown asks it each tick
    ObjectGuid pressFor;
    uint32 pressMs = 0;
    Press press;

    // How the bot's spec splits its damage
    uint32 sharesMs = 0;
    float physical = 1.0f;
    uint32 magic = 0;  // the mask of its spell schools
};

struct Answer
{
    bool players = false;  // the bot fights a player now, creatures stay aside
    Unit* unit = nullptr;
};

// The enemy player to fight, or players = false: today's pickers choose among the creatures. A player who is no
// candidate for them then is added to `exclusions` when it is given
Answer Pick(PlayerbotAI* botAI, GuidSet* exclusions = nullptr);

// The same rule over enemies another value has already accepted, best first; one the attack door refuses is not first
void Order(PlayerbotAI* botAI, std::vector<Unit*>& enemies);

// It can hurt the unit, sees it and gets to it
bool ActsOn(PlayerbotAI* botAI, Unit* unit);

Press PressOn(PlayerbotAI* botAI, Unit* unit);

// The same of a mate, a human too, as anyone beside it sees: free, near enough, the enemy not immune to its kind
bool MateActsOn(Player* mate, Unit* unit);

// The bot turned to `target`: the commitment, its row in the world log and the count of returns
void NoteTarget(PlayerbotAI* botAI, Unit* target);

// A counted match: how long the bot stays on a target it cannot act on, a guarded one, a healed one. Reads the facts
// and not the pick, so it counts the same whichever chooser runs
void Sample(PlayerbotAI* botAI, uint32 nowMs);
}  // namespace TargetPick

#endif
