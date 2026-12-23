/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DISPELLEDVALUE_H
#define PLAYERBOTS_DISPELLEDVALUE_H

#include "DispelRules.h"
#include "Value.h"

class PlayerbotAI;

// "dispelled of late": what the bot dispelled in the last seconds (PvP targets VG15), written by DispelFacts::Remember
class DispelledValue : public ManualSetValue<DispelRules::Removed&>
{
public:
    DispelledValue(PlayerbotAI* botAI) : ManualSetValue<DispelRules::Removed&>(botAI, data, "dispelled of late") {}

private:
    DispelRules::Removed data;
};

#endif
