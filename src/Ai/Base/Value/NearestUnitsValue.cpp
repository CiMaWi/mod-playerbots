/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NearestUnitsValue.h"
#include "Playerbots.h"

bool NearestUnitsValue::SeesUnit(Unit* unit) { return bot->IsWithinLOSInMap(unit); }

GuidVector NearestUnitsValue::Calculate()
{
    std::list<Unit*> targets;
    FindUnits(targets);

    GuidVector results;
    for (Unit* unit : targets)
    {
        if (AcceptUnit(unit) && (ignoreLos || SeesUnit(unit)))
            results.push_back(unit->GetGUID());
    }

    return results;
}
