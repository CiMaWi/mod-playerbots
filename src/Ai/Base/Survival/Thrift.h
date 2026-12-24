/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_THRIFT_H
#define PLAYERBOTS_THRIFT_H

#include "ThriftRules.h"
#include "Trigger.h"

class Player;

namespace Thrift
{
// The bot's map thread
ThriftRules::Facts Of(Player* bot);
}  // namespace Thrift

// The bot need not save its mana (ThriftRules.h)
class ManaToSpareTrigger : public Trigger
{
public:
    ManaToSpareTrigger(PlayerbotAI* botAI) : Trigger(botAI, "mana to spare", 1) {}

    bool IsActive() override;
};

#endif
