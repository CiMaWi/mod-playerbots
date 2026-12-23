/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ENEMYPETFACTS_H
#define PLAYERBOTS_ENEMYPETFACTS_H

#include "EnemyPetRules.h"

class Player;
class Unit;

// The facts of EnemyPetRules about an enemy player's pet, for the choice of controls
namespace EnemyPetFacts
{
EnemyPetRules::Facts Of(Player* bot, Unit* pet);
}

#endif
