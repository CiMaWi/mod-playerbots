/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SNARETARGETVALUE_H
#define PLAYERBOTS_SNARETARGETVALUE_H

#include "NamedObjectContext.h"
#include "Value.h"

class PlayerbotAI;
class Unit;

class SnareTargetValue : public UnitCalculatedValue, public Qualified
{
public:
    SnareTargetValue(PlayerbotAI* botAI) : UnitCalculatedValue(botAI, "snare target", 1) {}

    // AS12b (AS.36 (4)): in a flight the hinder's unit is the chaser the flight aims at (the current target, set
    // without an attack) while it lives within spell range, else none; `snare target` and `relieve target` give it
    static Unit* FlightAim(PlayerbotAI* botAI);

protected:
    Unit* Calculate() override;
};

#endif
