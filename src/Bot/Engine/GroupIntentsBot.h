/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_GROUPINTENTSBOT_H
#define PLAYERBOTS_GROUPINTENTSBOT_H

#include <array>
#include <cstdint>

#include "Common.h"
#include "Group.h"
#include "GroupClaims.h"
#include "ObjectGuid.h"

class Player;
class PlayerbotAI;
class Unit;

// What the group's members are after, over the store of GroupClaims.h (PvP targets VG7, VG10; 3.5): a bot writes its
// goals, and its mates on its map and in its reach read them (one map, one thread: no lock). A human writes none: whom
// it fights is read from its frame. A bot of little Teamwork misses a goal, once per mate and goal.
namespace GroupIntents
{
// The enemy player that a member in combat fights: the unit it has selected, else the one it strikes. A unit of its own
// group (a duel, a mate under control) is none, nor one out of the reading bot's reach
Unit* EnemyPlayerOf(Player* reader, Player* player);
// The creature that a person in combat fights (KE.5): the one it strikes, else, as a caster strikes none, the selected
// one that holds it on its threat list. One that is only selected is none
Unit* CreatureFoughtBy(Player* reader, Player* person);

// The enemy player that a member fights as the bot sees it: a mate bot's goal, a person's frame; empty: none
ObjectGuid FoughtBy(Player* reader, Player* member);

// The bot fights this enemy player: begun or confirmed; nullptr: it fights none any more
void WriteTarget(PlayerbotAI* botAI, Unit* enemy);
// The bot spent a big damage cooldown on it, which shows for so long
void WriteBurst(PlayerbotAI* botAI, Unit* enemy, uint32 shownMs);

// The bot goes to hold the enemy healer (SetupRules.h); nullptr: no more
void WriteHold(PlayerbotAI* botAI, Unit* healer);
// A bot's own goal of a kind, without the draw for a missed one; nullptr: it has none, or a person plays it
GroupClaims::Goal const* GoalOf(Player* member, GroupClaims::Intent intent);

// The bot spent a protection on a mate (PvP survival VR6)
void WriteProtect(PlayerbotAI* botAI, Unit* mate);
// The bot breaks off towards a mate (VR9); nullptr: nobody in particular
void WriteRetreat(PlayerbotAI* botAI, Unit* mate, uint32 keepMs);
// Another bot of the group spent one on the mate, and the bot sees it
bool ProtectedByMate(PlayerbotAI* botAI, Unit const* mate);

// The goals of the mates that the bot sees now, read once for all the enemies it weighs
struct Seen
{
    struct Mate
    {
        ObjectGuid enemy;
        ObjectGuid person;  // the mate if it is a person, whose enemy can be none
        bool burst = false;
    };
    std::array<Mate, MAXRAIDSIZE> mates;
    std::size_t count = 0;
    bool hasHuman = false;  // a person is in the group: its icons are a person's (no bot marks a player)

    uint32 MatesOn(ObjectGuid enemy) const;
    bool BurstOn(ObjectGuid enemy) const;
};

Seen Read(PlayerbotAI* botAI);
}  // namespace GroupIntents

#endif
