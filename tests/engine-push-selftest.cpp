/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Logic cost LG12b (LG.10): the action queue's merge by id as an equality harness. The queue before LG12b merged a
// push into the first queued basket of the same name, appended it otherwise, and popped the first basket of the
// highest relevance with a scan of its own after Peek's. The queue of LG12b merges by the name's id (NameIds), uses
// QueueRules (the header Queue.cpp runs) and lets Pop take the basket the last Peek found unless the queue changed
// since. Over random sequences of pushed lists (ties, fresh pushes, forced relevances, qualified and long names),
// peeks, pops and tick ends both queues hold the same entries in the same order and pop the same actions. Each mutant
// (ties to the last, no merge, a list pushed out of its order, colliding ids, a peek kept across a push)
// must fail it. Usage: engine-push-selftest [seed] [--mutant <name>]

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <list>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "NameIds.h"
#include "QueueRules.h"
#include "SpecTable.h"

namespace
{
int checks = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    ++checks;
    if (!ok)
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}

enum class Mutant
{
    None,
    TiesToLast,
    NoMerge,
    OutOfOrder,
    IdCollide,
    PeekKept,
    Count
};

char const* const MutantNames[] = {"none", "ties-last", "no-merge", "out-of-order", "id-collide", "peek-kept"};

struct Entry
{
    std::string name;
    float relevance = 0.0f;
    float kept = 0.0f;
    bool skip = false;

    bool operator==(Entry const& other) const
    {
        return name == other.name && relevance == other.relevance && kept == other.kept && skip == other.skip;
    }
};

struct Push
{
    std::string name;
    float relevance = 0.0f;
    bool fresh = false;
};

// The queue before LG12b (Queue.cpp and Engine::MultiplyAndPush at module ccb150f6f), by name
class OldQueue
{
public:
    void PushList(std::vector<Push> const& list, float forceRelevance, bool skip)
    {
        for (Push const& push : list)
        {
            float k = push.relevance;
            if (forceRelevance > 0.0f)
                k = forceRelevance;
            if (k > 0)
                PushOne(Entry{push.name, k, (forceRelevance <= 0.0f && push.fresh) ? 0.0f : k, skip});
        }
    }

    bool Peek(Entry& peeked) const
    {
        Entry const* found = Highest();
        if (found)
            peeked = *found;
        return found != nullptr;
    }

    bool Pop(std::string& name)
    {
        Entry const* found = Highest();
        if (!found)
            return false;
        name = found->name;
        for (std::list<Entry>::iterator i = entries.begin(); i != entries.end(); ++i)
        {
            if (&*i == found)
            {
                entries.erase(i);
                break;
            }
        }
        return true;
    }

    void EndOfTick()
    {
        for (std::list<Entry>::iterator i = entries.begin(); i != entries.end();)
        {
            spec::BasketRelevance relevance{i->relevance, i->kept};
            if (spec::EndOfTick(relevance))
            {
                i->relevance = relevance.relevance;
                ++i;
                continue;
            }
            i = entries.erase(i);
        }
    }

    std::list<Entry> entries;

private:
    void PushOne(Entry const& pushed)
    {
        for (Entry& entry : entries)
        {
            if (entry.name == pushed.name)
            {
                spec::BasketRelevance merged{entry.relevance, entry.kept};
                spec::Merge(merged, {pushed.relevance, pushed.kept});
                entry.relevance = merged.relevance;
                entry.kept = merged.kept;
                return;
            }
        }
        entries.push_back(pushed);
    }

    Entry const* Highest() const
    {
        float maxRelevance = -1.0f;
        Entry const* selection = nullptr;
        for (Entry const& entry : entries)
        {
            if (entry.relevance > maxRelevance)
            {
                maxRelevance = entry.relevance;
                selection = &entry;
            }
        }
        return selection;
    }
};

// The queue of LG12b: merge by id (QueueRules::FindSame), QueueRules::FindHighest, Pop takes the peeked entry
class NewQueue
{
public:
    explicit NewQueue(Mutant mutant) : mutant(mutant) {}

    void PushList(std::vector<Push> const& list, float forceRelevance, bool skip)
    {
        if (mutant == Mutant::OutOfOrder && list.size() > 1)
        {
            for (std::size_t i = list.size(); i-- > 0;)
                PushOne(list[i], forceRelevance, skip);
            return;
        }
        for (Push const& push : list)
            PushOne(push, forceRelevance, skip);
    }

    bool Peek(Entry& found)
    {
        peeked = Highest();
        if (peeked == entries.end())
            return false;
        found = peeked->entry;
        return true;
    }

    bool Pop(std::string& name)
    {
        std::list<Held>::iterator const highest = peeked != entries.end() ? peeked : Highest();
        peeked = entries.end();
        if (highest == entries.end())
            return false;
        name = highest->entry.name;
        entries.erase(highest);
        return true;
    }

    void EndOfTick()
    {
        peeked = entries.end();
        for (std::list<Held>::iterator i = entries.begin(); i != entries.end();)
        {
            spec::BasketRelevance relevance{i->entry.relevance, i->entry.kept};
            if (spec::EndOfTick(relevance))
            {
                i->entry.relevance = relevance.relevance;
                ++i;
                continue;
            }
            i = entries.erase(i);
        }
    }

    std::list<Entry> Entries() const
    {
        std::list<Entry> result;
        for (Held const& held : entries)
            result.push_back(held.entry);
        return result;
    }

private:
    struct Held
    {
        Entry entry;
        std::uint32_t id = 0;
    };

    std::uint32_t IdOf(std::string const& name) const
    {
        std::uint32_t const id = NameIds::Of(name);
        return mutant == Mutant::IdCollide ? id % 3 : id;
    }

    void PushOne(Push const& push, float forceRelevance, bool skip)
    {
        float k = push.relevance;
        if (forceRelevance > 0.0f)
            k = forceRelevance;
        if (k <= 0)
            return;

        bool const fresh = forceRelevance <= 0.0f && push.fresh;
        std::uint32_t const id = IdOf(push.name);
        if (mutant != Mutant::PeekKept)
            peeked = entries.end();
        std::list<Held>::iterator const same =
            QueueRules::FindSame(entries.begin(), entries.end(), id, [](Held const& held) { return held.id; });
        if (same != entries.end() && mutant != Mutant::NoMerge)
        {
            spec::BasketRelevance merged{same->entry.relevance, same->entry.kept};
            spec::Merge(merged, spec::PushOf(k, fresh));
            same->entry.relevance = merged.relevance;
            same->entry.kept = merged.kept;
            return;
        }

        entries.push_back(Held{Entry{push.name, k, fresh ? 0.0f : k, skip}, id});
    }

    std::list<Held>::iterator Highest()
    {
        if (mutant == Mutant::TiesToLast)
        {
            float maxRelevance = -1.0f;
            std::list<Held>::iterator selection = entries.end();
            for (std::list<Held>::iterator i = entries.begin(); i != entries.end(); ++i)
            {
                if (i->entry.relevance >= maxRelevance)
                {
                    maxRelevance = i->entry.relevance;
                    selection = i;
                }
            }
            return selection;
        }
        return QueueRules::FindHighest(entries.begin(), entries.end(),
                                       [](Held const& held) { return held.entry.relevance; });
    }

    Mutant mutant;
    std::list<Held> entries;
    std::list<Held>::iterator peeked = entries.end();
};

std::vector<std::string> const Names = {
    "melee",
    "melee ",
    "attack",
    "flee",
    "cast::heal",
    "cast::shield",
    "cast",
    "a",
    "b",
    "move to loot",
    "reach spell",
    "a name longer than the short string buffer",
    "a name longer than the short string buffer too",
};

float const Relevances[] = {-1.0f, 0.0f, 1.0f, 2.0f, 2.0f, 5.0f, 10.0f, 10.0f, 10.5f, 100.0f};

std::string Describe(std::list<Entry> const& entries)
{
    std::string text;
    for (Entry const& entry : entries)
    {
        char line[160];
        std::snprintf(line, sizeof(line), " [%s %.3f/%.3f%s]", entry.name.c_str(), entry.relevance, entry.kept,
                      entry.skip ? " skip" : "");
        text += line;
    }
    return text;
}

// One random run of `ops` operations on both queues; true when they agreed throughout
bool Run(std::uint32_t seed, int ops, Mutant mutant, std::string& difference)
{
    std::mt19937 random(seed);
    auto pick = [&random](std::size_t n) { return static_cast<std::size_t>(random() % n); };
    OldQueue before;
    NewQueue after(mutant);
    for (int op = 0; op < ops; ++op)
    {
        std::size_t const kind = pick(10);
        std::string what;
        if (kind < 5)
        {
            std::vector<Push> list;
            std::size_t const count = 1 + pick(4);
            for (std::size_t i = 0; i < count; ++i)
                list.push_back(Push{Names[pick(Names.size())], Relevances[pick(std::size(Relevances))], pick(3) == 0});
            float const force = pick(4) == 0 ? Relevances[pick(std::size(Relevances))] + 0.002f : 0.0f;
            bool const skip = pick(5) == 0;
            before.PushList(list, force, skip);
            after.PushList(list, force, skip);
            what = "push";
        }
        else if (kind < 7)
        {
            Entry a;
            Entry b;
            bool const foundA = before.Peek(a);
            bool const foundB = after.Peek(b);
            if (foundA != foundB || (foundA && !(a == b)))
            {
                difference = "peek: " + (foundA ? a.name : "none") + " vs " + (foundB ? b.name : "none");
                return false;
            }
            what = "peek";
        }
        else if (kind < 9)
        {
            std::string a;
            std::string b;
            bool const poppedA = before.Pop(a);
            bool const poppedB = after.Pop(b);
            if (poppedA != poppedB || a != b)
            {
                difference = "pop: " + a + " vs " + b;
                return false;
            }
            what = "pop";
        }
        else
        {
            before.EndOfTick();
            after.EndOfTick();
            what = "tick end";
        }

        std::list<Entry> const newEntries = after.Entries();
        if (before.entries != newEntries)
        {
            difference = "after op " + std::to_string(op) + " (" + what + "): old" + Describe(before.entries) +
                         " new" + Describe(newEntries);
            return false;
        }
    }
    return true;
}

// Ids: equal exactly for equal names, the same on every thread
void CheckIds()
{
    std::vector<std::vector<std::uint32_t>> seen(4);
    std::vector<std::thread> threads;
    for (std::size_t t = 0; t < seen.size(); ++t)
    {
        threads.emplace_back([t, &seen]() {
            std::vector<std::uint32_t>& ids = seen[t];
            ids.assign(Names.size(), 0);
            for (std::size_t n = 0; n < Names.size(); ++n)
            {
                std::size_t const index = (n * (t + 1) + t) % Names.size();
                ids[index] = NameIds::Of(Names[index]);
            }
            for (std::size_t n = 0; n < Names.size(); ++n)
                ids[n] = NameIds::Of(Names[n]);
        });
    }
    for (std::thread& thread : threads)
        thread.join();

    for (std::size_t t = 1; t < seen.size(); ++t)
        Check(seen[t] == seen[0], "ids differ between threads");
    for (std::size_t a = 0; a < Names.size(); ++a)
    {
        Check(seen[0][a] != 0, "id 0 for " + Names[a]);
        Check(NameIds::Of(std::string(Names[a])) == seen[0][a], "id changed for " + Names[a]);
        for (std::size_t b = a + 1; b < Names.size(); ++b)
            Check(seen[0][a] != seen[0][b], "one id for '" + Names[a] + "' and '" + Names[b] + "'");
    }
}
}  // namespace

int main(int argc, char** argv)
{
    std::uint32_t seed = 12;
    Mutant underTest = Mutant::None;
    for (int i = 1; i < argc; ++i)
    {
        if (!std::strcmp(argv[i], "--mutant") && i + 1 < argc)
        {
            ++i;
            for (int m = 0; m < static_cast<int>(Mutant::Count); ++m)
                if (!std::strcmp(argv[i], MutantNames[m]))
                    underTest = static_cast<Mutant>(m);
        }
        else
            seed = static_cast<std::uint32_t>(std::strtoul(argv[i], nullptr, 10));
    }

    CheckIds();

    int const runs = 400;
    int const ops = 300;
    for (int run = 0; run < runs; ++run)
    {
        std::string difference;
        bool const same = Run(seed + run, ops, underTest, difference);
        Check(same, "seed " + std::to_string(seed + run) + ": " + difference);
    }

    // Each mutant must be caught by the same runs
    if (underTest == Mutant::None)
    {
        for (int m = 1; m < static_cast<int>(Mutant::Count); ++m)
        {
            bool caught = false;
            for (int run = 0; run < runs && !caught; ++run)
            {
                std::string difference;
                caught = !Run(seed + run, ops, static_cast<Mutant>(m), difference);
            }
            Check(caught, std::string("mutant ") + MutantNames[m] + " not caught");
        }
    }

    std::cout << "engine-push selftest: " << (checks - failed) << "/" << checks << " checks passed\n";
    return failed ? 1 : 0;
}
