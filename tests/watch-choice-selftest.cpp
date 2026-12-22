// Standalone check of the login watch's choice (src/Bot/Debug/WatchChoice.h, global progression GP38): the first
// bot at a login, the same one at a relog, the next one when it is gone or asked for, round the list, and none.
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "WatchChoice.h"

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
}  // namespace

int main()
{
    using WatchChoice::CountOf;
    using WatchChoice::Pick;
    using WatchChoice::PlaceOf;

    std::vector<uint32_t> const none;
    std::vector<uint32_t> const bots = {40, 7, 19, 7};

    // None of the watcher's race and class online: no bot, whatever was asked
    Check(Pick(none, 0, true) == 0, "no candidate, first login: none");
    Check(Pick(none, 19, true) == 0, "no candidate, bot gone: none");
    Check(Pick(none, 19, false) == 0, "no candidate, next: none");

    // The first login: the lowest guid counter, whatever the order
    Check(Pick(bots, 0, true) == 7, "first login: the lowest");
    Check(Pick(bots, 0, false) == 7, "next while alone: the lowest");

    // A relog with the bot still online: the same one
    Check(Pick(bots, 19, true) == 19, "relog: the same bot");
    Check(Pick(bots, 40, true) == 40, "relog: the same bot, the last one");

    // The bot gone: the next one after it, round to the lowest
    Check(Pick(bots, 10, true) == 19, "gone: the next after it");
    Check(Pick(bots, 41, true) == 7, "gone after the last: round to the lowest");

    // The rotation: every bot once, back to the first
    uint32_t at = Pick(bots, 0, true);
    std::vector<uint32_t> seen = {at};
    for (int i = 0; i < 3; ++i)
    {
        at = Pick(bots, at, false);
        seen.push_back(at);
    }
    Check(seen == std::vector<uint32_t>({7, 19, 40, 7}), "rotation: 7, 19, 40, then 7 again");

    // One bot: the next is itself (the caller says so)
    Check(Pick({5}, 5, false) == 5, "one bot: next is itself");
    Check(Pick({5}, 0, true) == 5, "one bot: first login");

    // The place and the count of the answer line, repeats counted once
    Check(CountOf(bots) == 3, "count: 3 distinct");
    Check(PlaceOf(bots, 7) == 1 && PlaceOf(bots, 19) == 2 && PlaceOf(bots, 40) == 3, "place: 1, 2, 3");
    Check(PlaceOf(bots, 8) == 0, "place: not a candidate");
    Check(CountOf(none) == 0 && PlaceOf(none, 7) == 0, "none: count and place 0");

    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
