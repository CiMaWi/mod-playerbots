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
// must fail it.
// Logic cost LG14: the trigger pass (TriggerPass.h, the code Engine::ProcessTriggers runs) against the pass before
// LG14 (ProcessTriggers at module 772476db8, transcribed below as OldPass) over random trigger lists: triggers under
// several nodes, chat command and packet triggers with commands pending or not, nodes that get their trigger late or
// never, minimal passes, test mode, a list made anew. Both write the same log of context asks, interval tests, checks,
// fires, pushes and (doing) resets in the same order. Each mutant (pushes in fired order, the walk without chat
// commands while one is pending, no second check of a trigger under a later node, lists not made again after a node
// got its trigger, one reset per trigger) must fail it. Usage: engine-push-selftest [seed] [--mutant <name>]

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <list>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "NameIds.h"
#include "QueueRules.h"
#include "SpecTable.h"
#include "TriggerPass.h"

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
    FiredOrder,
    PlainAlways,
    NoRecheck,
    StaleLists,
    ResetOnce,
    Count
};

char const* const MutantNames[] = {"none",       "ties-last",   "no-merge",    "out-of-order",
                                   "id-collide", "peek-kept",   "fired-order", "plain-always",
                                   "no-recheck", "stale-lists", "reset-once"};

bool IsPassMutant(Mutant mutant) { return mutant >= Mutant::FiredOrder && mutant < Mutant::Count; }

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

// The trigger pass. A world: triggers (plain ones fire by a hash of their check count; chat command and packet
// triggers fire while set and override Reset), nodes naming a trigger (or none) the context gives from a pass on,
// the pending chat command count and the log both passes write
struct FakeTrigger
{
    bool chat = false;
    bool overridesReset = false;
    bool buff = false;
    bool set = false;
    std::uint32_t salt = 0;
    std::uint32_t needCalls = 0;
    std::uint32_t checkCalls = 0;
};

struct FakeNode
{
    int named = -1;
    int givenFrom = 0;
    float firstRelevance = 0.0f;
    int trigger = -1;
    bool chat = false;
};

std::uint32_t Mix(std::uint32_t a, std::uint32_t b)
{
    std::uint32_t h = a * 0x9E3779B1u ^ (b + 0x7F4A7C15u + (a << 6) + (a >> 2));
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    return h;
}

struct World
{
    std::vector<FakeTrigger> triggers;
    std::vector<FakeNode> nodes;
    std::uint32_t pending = 0;
    int pass = 0;
    std::vector<std::string> log;

    int Resolve(std::size_t index)
    {
        FakeNode& node = nodes[index];
        log.push_back("R" + std::to_string(index));
        node.trigger = (node.named >= 0 && pass >= node.givenFrom) ? node.named : -1;
        node.chat = node.trigger >= 0 && triggers[node.trigger].chat;
        return node.trigger;
    }

    bool NeedCheck(int id)
    {
        FakeTrigger& trigger = triggers[id];
        log.push_back("N" + std::to_string(id));
        return Mix(trigger.salt, ++trigger.needCalls) % 4 != 0;
    }

    std::string CheckTrigger(int id, std::size_t index)
    {
        FakeTrigger& trigger = triggers[id];
        ++trigger.checkCalls;
        log.push_back("C" + std::to_string(id) + "@" + std::to_string(index));
        bool const fires = trigger.overridesReset ? trigger.set : Mix(trigger.salt + 1, trigger.checkCalls) % 3 == 0;
        return fires ? "e" + std::to_string(id) + "." + std::to_string(trigger.checkCalls) : std::string();
    }

    void Fired(int id)
    {
        if (triggers[id].buff)
            log.push_back("B" + std::to_string(id));
        log.push_back("L" + std::to_string(id));
    }

    // The base Reset() is empty: only the overriding triggers do (and log) something
    void Reset(int id)
    {
        FakeTrigger& trigger = triggers[id];
        if (!trigger.overridesReset)
            return;
        log.push_back("X" + std::to_string(id));
        if (trigger.chat && trigger.set)
            --pending;
        trigger.set = false;
    }

    // ChatCommandTrigger::ExternalEvent and WorldPacketTrigger::ExternalEvent
    void External(int id)
    {
        FakeTrigger& trigger = triggers[id];
        if (trigger.chat && !trigger.set)
            ++pending;
        trigger.set = true;
    }
};

// Engine::ProcessTriggers at module 772476db8
void OldPass(World& w, bool minimal, bool testMode)
{
    std::unordered_map<int, std::string> fires;
    bool const skipChatCommands = w.pending == 0;
    for (std::size_t i = 0; i < w.nodes.size(); ++i)
    {
        FakeNode& node = w.nodes[i];
        int trigger = node.trigger;
        if (trigger < 0)
            trigger = w.Resolve(i);
        if (trigger < 0)
            continue;
        if (skipChatCommands && node.chat)
            continue;
        if (fires.find(trigger) != fires.end())
            continue;
        if (testMode || w.NeedCheck(trigger))
        {
            if (minimal && node.firstRelevance < 100)
                continue;
            std::string const event = w.CheckTrigger(trigger, i);
            if (event.empty())
                continue;
            fires[trigger] = event;
            w.Fired(trigger);
        }
    }

    if (!fires.empty())
    {
        for (std::size_t i = 0; i < w.nodes.size(); ++i)
        {
            auto const fired = fires.find(w.nodes[i].trigger);
            if (fired == fires.end())
                continue;
            w.log.push_back("P" + std::to_string(i) + ":" + fired->second);
        }
    }

    for (std::size_t i = 0; i < w.nodes.size(); ++i)
    {
        if (skipChatCommands && w.nodes[i].chat)
            continue;
        if (w.nodes[i].trigger >= 0)
            w.Reset(w.nodes[i].trigger);
    }
}

struct PassOps
{
    using TriggerType = FakeTrigger*;
    using EventType = std::string;

    World& w;
    bool minimal;
    bool testMode;

    int IdOf(FakeTrigger* trigger) const { return static_cast<int>(trigger - w.triggers.data()); }
    FakeTrigger* At(int id) const { return id >= 0 ? &w.triggers[id] : nullptr; }

    std::size_t Count() const { return w.nodes.size(); }
    bool HasNode(std::size_t) const { return true; }
    FakeTrigger* TriggerOf(std::size_t index) const { return At(w.nodes[index].trigger); }
    FakeTrigger* Resolve(std::size_t index) const { return At(w.Resolve(index)); }
    bool IsChat(std::size_t index) const { return w.nodes[index].chat; }
    static bool OverridesReset(FakeTrigger* trigger) { return trigger->overridesReset; }
    void Reset(FakeTrigger* trigger) const { w.Reset(IdOf(trigger)); }

    bool Check(std::size_t index, FakeTrigger* trigger, std::string& event) const
    {
        int const id = IdOf(trigger);
        if (!testMode && !w.NeedCheck(id))
            return false;
        if (minimal && w.nodes[index].firstRelevance < 100)
            return false;
        event = w.CheckTrigger(id, index);
        if (event.empty())
            return false;
        w.Fired(id);
        return true;
    }

    void Push(std::size_t index, std::string const& event) const
    {
        w.log.push_back("P" + std::to_string(index) + ":" + event);
    }
};

// TriggerPass::Run with one deliberate fault each
void MutantPass(PassOps& ops, TriggerPass::Lists& lists, TriggerPass::Fired<FakeTrigger*, std::string>& fired,
                bool skipChat, Mutant mutant)
{
    std::size_t const count = ops.Count();
    if (lists.made && lists.size != count)
        lists.Clear();
    fired.clear();
    bool resolved = false;
    std::vector<FakeTrigger*> seen;
    auto const checkNode = [&](std::size_t index)
    {
        FakeTrigger* trigger = ops.TriggerOf(index);
        if (!trigger)
        {
            trigger = ops.Resolve(index);
            resolved = resolved || trigger != nullptr;
        }
        if (!trigger || (skipChat && ops.IsChat(index)) || TriggerPass::FiredEvent(fired, trigger))
            return;
        if (mutant == Mutant::NoRecheck)
        {
            for (FakeTrigger* before : seen)
                if (before == trigger)
                    return;
            seen.push_back(trigger);
        }
        std::string event;
        if (ops.Check(index, trigger, event))
            fired.emplace_back(trigger, std::move(event));
    };
    if ((skipChat || mutant == Mutant::PlainAlways) && lists.made)
        for (std::uint32_t const index : lists.plain)
            checkNode(index);
    else
        for (std::size_t index = 0; index < count; ++index)
            checkNode(index);

    if (!lists.made || (resolved && mutant != Mutant::StaleLists))
        TriggerPass::Make(ops, lists);

    if (mutant == Mutant::FiredOrder)
    {
        for (auto const& entry : fired)
            for (std::size_t index = 0; index < count; ++index)
                if (ops.TriggerOf(index) == entry.first)
                    ops.Push(index, entry.second);
    }
    else
    {
        for (std::size_t index = 0; index < count; ++index)
            if (FakeTrigger* trigger = ops.TriggerOf(index))
                if (std::string const* event = TriggerPass::FiredEvent(fired, trigger))
                    ops.Push(index, *event);
    }

    std::vector<FakeTrigger*> reset;
    for (std::uint32_t const index : lists.resets)
    {
        if (skipChat && ops.IsChat(index))
            continue;
        FakeTrigger* trigger = ops.TriggerOf(index);
        if (mutant == Mutant::ResetOnce)
        {
            bool done = false;
            for (FakeTrigger* before : reset)
                done = done || before == trigger;
            if (done)
                continue;
            reset.push_back(trigger);
        }
        ops.Reset(trigger);
    }
}

// Nodes naming the world's triggers (some none), some given by the context only from a later pass
std::vector<FakeNode> MakeNodes(std::mt19937& random, std::size_t triggers, int pass)
{
    auto pick = [&random](std::size_t n) { return static_cast<int>(random() % n); };
    std::vector<FakeNode> nodes(3 + pick(24));
    for (FakeNode& node : nodes)
    {
        node.named = pick(12) == 0 ? -1 : pick(triggers);
        node.givenFrom = pick(4) == 0 ? pass + 1 + pick(4) : 0;
        node.firstRelevance = pick(3) == 0 ? 50.0f : 100.0f + pick(3);
    }
    return nodes;
}

World MakeWorld(std::mt19937& random)
{
    auto pick = [&random](std::size_t n) { return static_cast<int>(random() % n); };
    World w;
    w.triggers.resize(2 + pick(9));
    for (FakeTrigger& trigger : w.triggers)
    {
        int const kind = pick(10);
        trigger.chat = kind < 3;
        trigger.overridesReset = kind < 5;
        trigger.buff = pick(5) == 0;
        trigger.salt = static_cast<std::uint32_t>(random());
    }
    w.nodes = MakeNodes(random, w.triggers.size(), 0);
    return w;
}

std::string Tail(std::vector<std::string> const& log, std::size_t from)
{
    std::string out;
    for (std::size_t i = from; i < log.size(); ++i)
        out += " " + log[i];
    return out;
}

// One sequence of passes over one world (made anew now and then, as Init does), old and new side by side
bool PassRun(std::uint32_t seed, Mutant mutant, std::string& difference)
{
    std::mt19937 random(seed);
    auto pick = [&random](std::size_t n) { return static_cast<int>(random() % n); };
    World before = MakeWorld(random);
    World after = before;
    TriggerPass::Lists lists;
    TriggerPass::Fired<FakeTrigger*, std::string> fired;
    bool const testMode = pick(5) == 0;
    for (int pass = 0; pass < 16; ++pass)
    {
        if (pass == 8 && pick(2) == 0)
        {
            // Init: a new list of nodes over the same triggers; the owner clears its lists
            before.nodes = MakeNodes(random, before.triggers.size(), pass);
            after.nodes = before.nodes;
            lists.Clear();
        }
        for (std::size_t id = 0; id < before.triggers.size(); ++id)
        {
            if (before.triggers[id].overridesReset && pick(4) == 0)
            {
                before.External(static_cast<int>(id));
                after.External(static_cast<int>(id));
            }
        }
        before.pass = pass;
        after.pass = pass;
        bool const minimal = pick(4) == 0;
        std::size_t const fromBefore = before.log.size();
        std::size_t const fromAfter = after.log.size();
        OldPass(before, minimal, testMode);
        PassOps ops{after, minimal, testMode};
        bool const skipChat = after.pending == 0;
        if (IsPassMutant(mutant))
            MutantPass(ops, lists, fired, skipChat, mutant);
        else
            TriggerPass::Run(ops, lists, fired, skipChat);
        if (before.log != after.log || before.pending != after.pending)
        {
            difference = "pass " + std::to_string(pass) + ": old" + Tail(before.log, fromBefore) + " | new" +
                         Tail(after.log, fromAfter);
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
    int const passRuns = 2000;
    for (int run = 0; run < runs; ++run)
    {
        std::string difference;
        bool const same = Run(seed + run, ops, underTest, difference);
        Check(same, "seed " + std::to_string(seed + run) + ": " + difference);
    }
    for (int run = 0; run < passRuns; ++run)
    {
        std::string difference;
        bool const same = PassRun(seed + run, underTest, difference);
        Check(same, "trigger pass, seed " + std::to_string(seed + run) + ": " + difference);
    }

    // Each mutant must be caught by the same runs
    if (underTest == Mutant::None)
    {
        for (int m = 1; m < static_cast<int>(Mutant::Count); ++m)
        {
            Mutant const mutant = static_cast<Mutant>(m);
            bool caught = false;
            for (int run = 0; run < (IsPassMutant(mutant) ? passRuns : runs) && !caught; ++run)
            {
                std::string difference;
                caught = IsPassMutant(mutant) ? !PassRun(seed + run, mutant, difference)
                                              : !Run(seed + run, ops, mutant, difference);
            }
            Check(caught, std::string("mutant ") + MutantNames[m] + " not caught");
        }
    }

    std::cout << "engine-push selftest: " << (checks - failed) << "/" << checks << " checks passed\n";
    return failed ? 1 : 0;
}
