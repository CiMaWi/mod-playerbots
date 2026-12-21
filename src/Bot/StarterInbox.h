/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_STARTERINBOX_H
#define PLAYERBOTS_STARTERINBOX_H

#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

#include "StarterRules.h"

// Groups-2 GR21: the real players' starter queues (StarterRules::Queue, at most QUEUE_CAP each), filled on the map
// threads (StarterMgr::Offer) and read on the world thread by the chat module (mod-ollama-chat
// OllamaChat_BridgeStarters). Pure, without game types, so the module's tests/bridge-starters-selftest.cpp proves it
// with threads. One mutex; a push holds it for one entry, a read for a copy of at most QUEUE_CAP entries, so a map
// thread never waits longer than one such copy and the inbox never calls out under it. Every entry gets the next
// sequence number (never reused, across listeners), the reader's high-water mark.
namespace StarterRules
{
class Inbox
{
public:
    void Push(uint32_t listener, Entry entry)
    {
        if (entry.Detail.size() > DETAIL_MAX)
            entry.Detail.resize(DETAIL_MAX);

        std::lock_guard<std::mutex> guard(_lock);
        entry.Seq = ++_seq;
        _queues[listener].Push(entry);
    }

    // The listener's entries after the mark, oldest first (0: all it holds)
    std::vector<Entry> Since(uint32_t listener, uint64_t afterSeq) const
    {
        std::vector<Entry> entries;
        std::lock_guard<std::mutex> guard(_lock);
        auto const found = _queues.find(listener);
        if (found == _queues.end())
            return entries;

        for (Entry const& entry : found->second.Entries())
            if (entry.Seq > afterSeq)
                entries.push_back(entry);

        return entries;
    }

    // The listener logged out: its queue waits for nobody
    void Forget(uint32_t listener)
    {
        std::lock_guard<std::mutex> guard(_lock);
        _queues.erase(listener);
    }

    // Every entry pushed so far (the last sequence number)
    uint64_t Pushed() const
    {
        std::lock_guard<std::mutex> guard(_lock);
        return _seq;
    }

private:
    mutable std::mutex _lock;
    uint64_t _seq = 0;
    std::unordered_map<uint32_t, Queue> _queues;
};
}  // namespace StarterRules

#endif
