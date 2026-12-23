/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CARRIERTURNVALUE_H
#define PLAYERBOTS_CARRIERTURNVALUE_H

#include "Value.h"

class PlayerbotAI;

// Whether the bot stays where it is with the flag ("carrier turns"): alone, to fight the one enemy behind it
// (BgSide::Turns), or, with nobody after it, for its own people (BgSide::WaitsForCompany)
class CarrierTurnValue : public CalculatedValue<bool>
{
public:
    CarrierTurnValue(PlayerbotAI* botAI) : CalculatedValue(botAI, "carrier turns", 500) {}

    bool Calculate() override;

private:
    bool Turns();
    bool Waits();

    bool _turns = false;
    uint32 _waitedMs = 0;
    uint32 _waitsSinceMs = 0;  // 0: it does not wait
};

#endif
