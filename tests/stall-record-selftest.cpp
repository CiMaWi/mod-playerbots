// Standalone check of the stall record (src/Bot/Debug/StallRecord.h, test tools TT27b): the longest operation per
// kind, the limit, nested scopes (an inner one that wrote silences the outer), a wrapper (a stall scope inside another,
// whose own row names nothing), and the operations that count nowhere: begun before the scope, ended on another
// thread, ended after a later scope opened at the same address.
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>

#include "StallRecord.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    if (condition)
    {
        ++passed;
        return;
    }

    ++failed;
    std::cout << "FAIL: " << name << "\n";
}

bool Same(char const* a, char const* b) { return a && b && std::strcmp(a, b) == 0; }

// PerformanceMetric's order
constexpr std::size_t VALUE = 1;
constexpr std::size_t ACTION = 2;
constexpr std::size_t TOTAL = 5;

constexpr uint64_t MS = 1000;
}  // namespace

int main()
{
    using StallRecord::Cause;
    using StallRecord::Close;
    using StallRecord::Note;
    using StallRecord::Open;
    using StallRecord::Record;

    int botA = 1;
    int botB = 2;

    // The longest per kind; the cause is the longest of all kinds
    {
        Record record;
        Open(record, "bot update", &botA, 1000);
        Record const* const begun = StallRecord::innermost;
        Note(begun, ACTION, "attack", 1100, 5 * MS);
        Note(begun, ACTION, "move to", 1200, 9 * MS);
        Note(begun, ACTION, "loot", 1300, 2 * MS);
        Note(begun, VALUE, "nearest npcs", 1400, 3 * MS);
        Check(Same(record.longest[ACTION].name, "move to") && record.longest[ACTION].us == 9 * MS,
              "the longest action is kept");
        Check(Same(record.longest[VALUE].name, "nearest npcs"), "each kind keeps its own longest");
        Check(!record.longest[TOTAL].name, "a kind without an operation stays empty");
        Check(Same(Cause(record), "move to"), "the cause is the longest of all kinds");
        Check(Close(record, 1000 + 300 * MS, 250), "over the limit: writes");
        Check(StallRecord::innermost == nullptr, "closing pops the record");
    }

    // The limit: strictly over, in whole ms
    {
        Record record;
        Open(record, "bot update", nullptr, 0);
        Check(!Close(record, 250 * MS + 999, 250), "250.999 ms at 250: no write");
        Open(record, "bot update", nullptr, 0);
        Check(Close(record, 251 * MS, 250), "251 ms at 250: writes");
        Open(record, "bot update", nullptr, 0);
        Check(!Close(record, 1 * MS + 500, 1), "1.5 ms at 1: no write");
        Open(record, "bot update", nullptr, 0);
        Check(Close(record, 2 * MS, 1), "2 ms at 1: writes");
    }

    // No operation inside: the scope's own name is the cause
    {
        Record record;
        Open(record, "WorldHook total", nullptr, 0);
        Close(record, 400 * MS, 250);
        Check(Same(Cause(record), "WorldHook total"), "no operation: the scope names itself");
    }

    // Operations that count nowhere
    {
        Record record;
        Open(record, "bot update", nullptr, 10 * MS);
        Note(nullptr, TOTAL, "PlayerbotAIBase::FullTick", 0, 900 * MS);
        Check(!record.longest[TOTAL].name, "begun outside any scope: not counted");

        Record elsewhere;
        Note(&elsewhere, ACTION, "from another thread", 11 * MS, 500 * MS);
        Check(!record.longest[ACTION].name, "begun in a record not open on this thread: not counted");

        // The same address, a later scope: the operation began before this record opened
        Note(&record, TOTAL, "RandomPlayerbotMgr::FullTick", 5 * MS, 700 * MS);
        Check(!record.longest[TOTAL].name, "begun before the record at its address opened: not counted");

        Note(&record, TOTAL, "begun inside", 10 * MS, 7 * MS);
        Check(Same(record.longest[TOTAL].name, "begun inside"), "begun at the opening: counted");
        Close(record, 20 * MS, 250);

        Note(&record, ACTION, "after the close", 15 * MS, 5 * MS);
        Check(!record.longest[ACTION].name, "ended after the scope closed: not counted");
    }

    // Nested: the inner scope over the limit writes, the outer one stays silent and keeps the inner's longest
    {
        Record outer;
        Open(outer, "PlayerbotAI::UpdateAI", &botA, 0);
        Record inner;
        Open(inner, "Engine tick", nullptr, 1 * MS);
        Check(inner.owner == &botA, "an inner scope without an owner takes the outer's");
        Note(&inner, ACTION, "rpg go far", 2 * MS, 300 * MS);
        Check(Close(inner, 310 * MS, 250), "inner over the limit: writes");
        Check(Same(Cause(inner), "rpg go far"), "inner's cause is its action");
        Check(StallRecord::innermost == &outer, "the outer is innermost again");
        Check(!Close(outer, 320 * MS, 250), "outer over the limit after an inner wrote: silent");
        Check(Same(outer.longest[ACTION].name, "rpg go far"), "the outer keeps the inner's longest");
    }

    // Nested: an inner scope under the limit writes nothing; the outer over it names the longest of both
    {
        Record outer;
        Open(outer, "PlayerbotAI::UpdateAI", &botB, 0);
        Note(StallRecord::innermost, TOTAL, "PlayerbotAI::UpdateAI orders", 0, 90 * MS);
        Record inner;
        Open(inner, "PlayerbotAI::UpdateAIInternal", nullptr, 100 * MS);
        Note(&inner, TOTAL, "PlayerbotAI::UpdateAIInternal commands", 100 * MS, 150 * MS);
        Check(!Close(inner, 260 * MS, 250), "inner at 160 ms: no write");
        Check(Close(outer, 270 * MS, 250), "outer at 270 ms: writes");
        Check(Same(Cause(outer), "PlayerbotAI::UpdateAIInternal commands"), "the outer names the inner's longest");
        Check(outer.owner == &botB, "the outer keeps its own owner");
    }

    // Three deep: the innermost writes; neither outer scope writes
    {
        Record a;
        Record b;
        Record c;
        Open(a, "a", nullptr, 0);
        Open(b, "b", nullptr, 0);
        Open(c, "c", nullptr, 0);
        Check(Close(c, 300 * MS, 250), "c writes");
        Check(!Close(b, 300 * MS, 250), "b silent");
        Check(!Close(a, 300 * MS, 250), "a silent: the inner write passes through b");
    }

    // A wrapper (the world hook's UpdateAI) is a stall scope inside the hook's; an operation begun in the outer scope
    // that ends inside the wrapper counts in the outer one
    {
        Record hook;
        Open(hook, "WorldHook total", nullptr, 0);
        Note(&hook, TOTAL, "WorldHook UpdateSessions", 0, 40 * MS);
        Record const* const begunInHook = StallRecord::innermost;
        Record manager;
        Open(manager, "WorldHook UpdateAI", nullptr, 50 * MS);
        Note(&manager, TOTAL, "RandomPlayerbotMgr count", 50 * MS, 60 * MS);
        Note(begunInHook, TOTAL, "begun in the hook", 45 * MS, 55 * MS);
        Check(Same(hook.longest[TOTAL].name, "begun in the hook"), "begun outside the wrapper: the outer counts it");
        Check(!Close(manager, 170 * MS, 250), "the wrapper under the limit: no write");
        Check(Close(hook, 300 * MS, 250), "the hook over the limit: writes");
        Check(Same(Cause(hook), "RandomPlayerbotMgr count"), "the cause is a part inside the wrapper, not the wrapper");
    }

    // The record is the thread's own
    {
        Record record;
        Open(record, "main", nullptr, 0);
        bool otherEmpty = false;
        std::thread([&otherEmpty]() { otherEmpty = StallRecord::innermost == nullptr; }).join();
        Check(otherEmpty, "another thread has no open record");
        Close(record, 0, 250);
    }

    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
