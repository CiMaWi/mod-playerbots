/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_QUEUERULES_H
#define PLAYERBOTS_QUEUERULES_H

#include <cstdint>

// Logic cost LG12b: the action queue's two rules (Queue.cpp), header-only so engine-push-selftest checks the code the
// queue runs. A push of a queued action merges into the first queued entry of its id (an id stands for one name,
// NameIds); the next action is the first entry of the highest relevance, so a tie goes to the one inserted first.
namespace QueueRules
{
// The first entry whose id is `id`, or `end` when none is queued
template <class It, class IdOf>
It FindSame(It begin, It end, uint32_t id, IdOf idOf)
{
    for (It i = begin; i != end; ++i)
    {
        if (idOf(*i) == id)
            return i;
    }
    return end;
}

// The first entry of the highest relevance above -1 (ties: the first inserted), or `end` when none
template <class It, class RelevanceOf>
It FindHighest(It begin, It end, RelevanceOf relevanceOf)
{
    float maxRelevance = -1.0f;
    It selection = end;
    for (It i = begin; i != end; ++i)
    {
        float const relevance = relevanceOf(*i);
        if (relevance > maxRelevance)
        {
            maxRelevance = relevance;
            selection = i;
        }
    }
    return selection;
}
}  // namespace QueueRules

#endif
