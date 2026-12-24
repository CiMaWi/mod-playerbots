/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_QUEUE_H
#define PLAYERBOTS_QUEUE_H

#include <list>
#include <vector>

#include "Action.h"
#include "Common.h"
#include "PacePass.h"
#include "SpecTable.h"

/**
 * @class Queue
 * @brief Manages a priority queue of actions for the playerbot system
 *
 * This queue maintains a list of ActionBasket objects, each containing an action
 * and its relevance score. Actions with higher relevance scores are prioritized.
 */
class Queue
{
public:
    Queue() = default;
    ~Queue();

    Queue(Queue const&) = delete;
    Queue& operator=(Queue const&) = delete;

    /**
     * @brief Pushes a node at a relevance, or merges the push into the queued action of the same name
     *
     * Logic cost LG12b: the node's id stands for its name (NameIds). If a basket of the same id is queued, the push's
     * relevance merges into it (spec::Merge) and the node goes back to the pool; otherwise a pooled basket that copies
     * the event is added at the end. marks: PacePass::Mark, merged too
     */
    void Push(ActionNode* node, float relevance, bool skipPrerequisites, Event const& event, bool fresh,
              uint8 marks = PacePass::MARK_NONE);

    /**
     * @brief Puts back a popped row that did not get its turn, as it was: its kept relevance and its age stay
     */
    void PutBack(ActionNode* node, float relevance, float kept, uint32 created, bool skipPrerequisites,
                 Event const& event, uint8 marks);

    /**
     * @brief A node from the pool that copies the template's name, id and lists, with no action (logic cost LG12b)
     */
    ActionNode* NewNode(ActionNode const& from);

    /**
     * @brief Gives a node that is no longer used back to the pool (or deletes it when the pool is full)
     */
    void FreeNode(ActionNode* node);

    /**
     * @brief Removes and returns the action with highest relevance
     * @return Pointer to the highest relevance ActionNode, or nullptr if queue is empty
     *
     * Ownership of the returned ActionNode is transferred to the caller (FreeNode when done).
     * The associated ActionBasket goes back to the pool. Right after Peek it takes the peeked basket without a
     * second scan: every change of the queue forgets the peeked basket.
     */
    ActionNode* Pop();

    /**
     * @brief Returns the action with highest relevance without removing it
     * @return Pointer to the ActionBasket with highest relevance, or nullptr if queue is empty
     */
    ActionBasket* Peek();

    /**
     * @brief Returns the current size of the queue
     * @return Number of actions in the queue
     */
    uint32 Size();

    /**
     * @brief Ends the tick: drops fresh-only baskets, sets the others back to their kept relevance, then removes
     * expired actions
     *
     * Uses sPlayerbotAIConfig.ExpireActionTime to determine if actions have expired.
     * Both the ActionNode and ActionBasket are deleted for removed actions.
     */
    void RemoveExpired();

    /**
     * @brief Whether an action pushed again after its prerequisites waits in the queue (Form rows wait for it)
     */
    bool HasAgainQueued() const { return again.Queued(); }

private:
    /**
     * @brief Gives a basket that left the queue back to the pool (or deletes it when the pool is full)
     */
    void FreeBasket(ActionBasket* basket);

    /**
     * @brief Finds the basket with the highest relevance score (QueueRules::FindHighest)
     * @return The highest relevance basket, or the end when the queue is empty
     */
    std::list<ActionBasket*>::iterator findHighestRelevanceBasket();

    /**
     * @brief Extracts action from basket and handles basket cleanup
     */
    ActionNode* extractAndDeleteBasket(std::list<ActionBasket*>::iterator basket);

    std::list<ActionBasket*> actions; /**< Container for action baskets */
    spec::AgainCount again;           /**< Baskets pushed again after their prerequisites */
    // The basket the last Peek found; the end once the queue changed (logic cost LG12b)
    std::list<ActionBasket*>::iterator peeked = actions.end();
    std::vector<ActionNode*> freeNodes;     /**< Nodes kept for reuse (LG12b) */
    std::vector<ActionBasket*> freeBaskets; /**< Baskets kept for reuse (LG12b) */
};

#endif
