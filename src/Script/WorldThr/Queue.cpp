/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Queue.h"

#include "Log.h"
#include "PlayerbotAIConfig.h"
#include "QueueRules.h"
#include "SpecTable.h"

namespace
{
// The most nodes and baskets a queue keeps for reuse; more go back to the heap
constexpr std::size_t MaxPooled = 32;
}  // namespace

Queue::~Queue()
{
    for (ActionNode* node : freeNodes)
        delete node;

    for (ActionBasket* basket : freeBaskets)
        delete basket;
}

void Queue::Push(ActionNode* node, float relevance, bool skipPrerequisites, Event const& event, bool fresh, uint8 marks)
{
    if (!node)
    {
        return;
    }

    peeked = actions.end();
    std::list<ActionBasket*>::iterator const same =
        QueueRules::FindSame(actions.begin(), actions.end(), node->getId(),
                             [](ActionBasket* basket) { return basket->getAction()->getId(); });
    if (same != actions.end())
    {
        // The push's relevance merges into the queued basket (spec::Merge); the pushed node is not kept
        ActionBasket* existing = *same;
        ActionNode* const held = existing->getAction();
        spec::BasketRelevance merged{existing->getRelevance(), existing->getKept(), held->row, held->keptRow};
        spec::Merge(merged, spec::PushOf(relevance, fresh, node->row));
        held->row = merged.row;
        held->keptRow = merged.keptRow;
        existing->setRelevance(merged.relevance);
        existing->setKept(merged.kept);
        existing->setMarks(PacePass::MergeMarks(existing->getMarks(), marks));
        FreeNode(node);
        return;
    }

    ActionBasket* basket = nullptr;
    if (freeBaskets.empty())
    {
        basket = new ActionBasket(node, relevance, skipPrerequisites, event, fresh);
    }
    else
    {
        basket = freeBaskets.back();
        freeBaskets.pop_back();
        basket->Reset(node, relevance, skipPrerequisites, event, fresh);
    }

    node->keptRow = fresh ? -1 : node->row;
    basket->setMarks(marks);
    again.Added(skipPrerequisites);
    actions.push_back(basket);
}

void Queue::PutBack(ActionNode* node, float relevance, float kept, uint32 created, bool skipPrerequisites,
                    Event const& event, uint8 marks)
{
    std::size_t const before = actions.size();
    int16 const keptRow = node->keptRow;
    Push(node, relevance, skipPrerequisites, event, kept <= 0.0f, marks);
    // Merged into a row of its name that was queued meanwhile: that one's age counts
    if (actions.size() == before)
        return;

    // Push took the kept relevance for the pushed one; put back, it keeps its own row
    node->keptRow = keptRow;
    actions.back()->setKept(kept);
    actions.back()->setCreated(created);
}

ActionNode* Queue::NewNode(ActionNode const& from)
{
    ActionNode* node = nullptr;
    if (freeNodes.empty())
    {
        node = new ActionNode(std::string());
    }
    else
    {
        node = freeNodes.back();
        freeNodes.pop_back();
    }

    node->Assign(from);
    return node;
}

void Queue::FreeNode(ActionNode* node)
{
    if (!node)
        return;

    if (freeNodes.size() >= MaxPooled)
    {
        delete node;
        return;
    }

    freeNodes.push_back(node);
}

void Queue::FreeBasket(ActionBasket* basket)
{
    if (freeBaskets.size() >= MaxPooled)
    {
        delete basket;
        return;
    }

    freeBaskets.push_back(basket);
}

ActionNode* Queue::Pop()
{
    std::list<ActionBasket*>::iterator const highest = peeked != actions.end() ? peeked : findHighestRelevanceBasket();
    if (highest == actions.end())
    {
        return nullptr;
    }

    return extractAndDeleteBasket(highest);
}

ActionBasket* Queue::Peek()
{
    peeked = findHighestRelevanceBasket();
    return peeked != actions.end() ? *peeked : nullptr;
}

uint32 Queue::Size()
{
    return actions.size();
}

void Queue::RemoveExpired()
{
    peeked = actions.end();
    uint32 const expiryTime = sPlayerbotAIConfig.ExpireActionTime;
    for (std::list<ActionBasket*>::iterator i = actions.begin(); i != actions.end();)
    {
        ActionBasket* basket = *i;
        ActionNode* const node = basket->getAction();
        spec::BasketRelevance relevance{basket->getRelevance(), basket->getKept(), node->row, node->keptRow};
        if (spec::EndOfTick(relevance) && !(expiryTime && basket->isExpired(expiryTime)))
        {
            node->row = relevance.row;
            basket->setRelevance(relevance.relevance);
            ++i;
            continue;
        }

        again.Removed(basket->isSkipPrerequisites());
        i = actions.erase(i);
        FreeNode(basket->getAction());
        FreeBasket(basket);
    }
}

// Private helper methods
std::list<ActionBasket*>::iterator Queue::findHighestRelevanceBasket()
{
    // A null basket is never queued (Push refuses a null node); it would read as never chosen
    return QueueRules::FindHighest(actions.begin(), actions.end(),
                                   [](ActionBasket* basket) { return basket ? basket->getRelevance() : -2.0f; });
}

ActionNode* Queue::extractAndDeleteBasket(std::list<ActionBasket*>::iterator basket)
{
    peeked = actions.end();
    ActionBasket* const extracted = *basket;
    ActionNode* action = extracted->getAction();
    again.Removed(extracted->isSkipPrerequisites());
    actions.erase(basket);
    FreeBasket(extracted);
    return action;
}
