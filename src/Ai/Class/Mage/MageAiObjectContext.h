/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_MAGEAIOBJECTCONTEXT_H
#define PLAYERBOTS_MAGEAIOBJECTCONTEXT_H

#include "AiObjectContext.h"

class Player;
class PlayerbotAI;

namespace mage
{
// The Fire tab's choice of table (INTERFACE 15.1): frostfire once Frostfire Bolt is learned and Ice Shards taken,
// else fire
bool PlaysFrostfire(Player* bot);
}  // namespace mage

class MageAiObjectContext : public AiObjectContext
{
public:
    MageAiObjectContext(PlayerbotAI* botAI);

    static void BuildSharedContexts();
    static void BuildSharedStrategyContexts(SharedNamedObjectContextList<Strategy>& strategyContexts);
    static void BuildSharedActionContexts(SharedNamedObjectContextList<Action>& actionContexts);
    static void BuildSharedTriggerContexts(SharedNamedObjectContextList<Trigger>& triggerContexts);
    static void BuildSharedValueContexts(SharedNamedObjectContextList<UntypedValue>& valueContexts);

    static SharedNamedObjectContextList<Strategy> sharedStrategyContexts;
    static SharedNamedObjectContextList<Action> sharedActionContexts;
    static SharedNamedObjectContextList<Trigger> sharedTriggerContexts;
    static SharedNamedObjectContextList<UntypedValue> sharedValueContexts;
};

#endif
