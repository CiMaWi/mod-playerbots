/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CREATURETARGETS_H
#define _PLAYERBOT_CREATURETARGETS_H

#include <array>
#include <cstddef>
#include <vector>

#include "CreatureTargetRules.h"
#include "EstimatedLifetimeValue.h"
#include "ObjectGuid.h"

class PlayerbotAI;
class Unit;

// What the kill order for creatures (CreatureTargetRules.h, class combat KE2a) reads of the game. One reader serves one
// choice: what is the same for every enemy is read once. For the bot's map thread
class CreatureTargetReader
{
public:
    explicit CreatureTargetReader(PlayerbotAI* botAI);

    CreatureTargetRules::Facts Read(Unit* enemy);
    // A living tank of the group in sight distance, the bot itself included
    bool TankInReach() const { return tankInReach; }

private:
    bool Held();
    TankTargetRules::Victim VictimOf(Unit* enemy);

    struct KnownVictim
    {
        Unit* unit = nullptr;
        TankTargetRules::Victim victim = TankTargetRules::Victim::None;
    };

    PlayerbotAI* botAI;
    LifeReading life;
    GuidVector prioritized;
    ObjectGuid skull;
    bool ranged = false;
    bool tankInReach = false;
    bool heldRead = false;
    bool held = false;
    std::array<KnownVictim, 4> victims{};
    std::size_t victimCount = 0;
};

// The one the bot kills next; nullptr when there is none
Unit* PickCreatureTarget(PlayerbotAI* botAI, std::vector<Unit*> const& enemies);

#endif
