/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CARRIERTURNVALUE_H
#define PLAYERBOTS_CARRIERTURNVALUE_H

#include "Value.h"

class PlayerbotAI;

// Whether the bot, on its way with the flag and alone, fights the one enemy behind it ("carrier turns", BgSide::Turns)
class CarrierTurnValue : public CalculatedValue<bool>
{
public:
    CarrierTurnValue(PlayerbotAI* botAI) : CalculatedValue(botAI, "carrier turns", 500) {}

    bool Calculate() override;

private:
    bool _turns = false;
};

#endif
