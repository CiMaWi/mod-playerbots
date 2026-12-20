/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_QUEUESHADOW_H
#define PLAYERBOTS_QUEUESHADOW_H

#include <string>
#include <vector>

#include "Action.h"
#include "NamedObjectContext.h"

class PlayerbotAI;
class Queue;

// Logic cost LG12a (LG.10, the shadow compare; LG13 removes it): under the test constraint queue_shadow a push keeps
// a model of the engine's queue as the push path before LG12b builds it. The model starts as a copy of the queue,
// takes the old path's pushes (MultiplyAndPush and Queue::Push as they were: one node per name from the node
// factory, the first basket of the same name merges by spec::Merge, else a basket is added at the end) and is then
// compared with the real queue entry by entry: name, relevance, kept relevance, skip flag, event, order and the age
// stamp. Every queued node's own lists are compared with a fresh node of its name. A difference writes one
// `[Route] <bot> [QueueShadow] differs: <where> ..` line to Playerbots.log with both queues. Without the constraint
// every call returns at once.
class QueueShadow
{
public:
    QueueShadow(PlayerbotAI* botAI, Queue const& queue, NamedObjectFactoryList<ActionNode>& nodes);

    bool On() const { return on; }
    // The old push path's push of the list into the model
    void Push(std::vector<NextAction> const& actions, float forceRelevance, bool skipPrerequisites,
              Event const& event);
    // Compares the model with the real queue; a difference writes the line
    void End(Queue const& queue, char const* where);

private:
    struct Entry
    {
        std::string name;
        float relevance = 0.0f;
        float kept = 0.0f;
        bool skip = false;
        Event event;
        uint32 created = 0;
        bool pushed = false;  // added by a push of this model (its age stamp is the model's own, a moment later)
    };

    static Entry EntryOf(ActionBasket* basket);
    static bool Same(Entry const& real, Entry const& model);
    static std::string Describe(std::vector<Entry> const& entries);
    std::string NodeDifferences(Queue const& queue);

    PlayerbotAI* botAI;
    NamedObjectFactoryList<ActionNode>& nodes;
    bool on;
    std::vector<Entry> model;
};

#endif
