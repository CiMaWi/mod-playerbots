// awareness AV5a: what shut a walk's way (BlockedWayRules.h)
#define BLOCKED_WAY_MUTANTS
#include <cstdio>

#include "BlockedWayRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    ok ? ++passed : ++failed;
    if (!ok)
        std::printf("FAIL %s\n", what);
}

BlockedWay::Spot At(std::uint64_t id, float x, float y) { return {id, 0, x, y, 0.0f, 10.0f, 5.0f, 0}; }

bool Walk(BlockedWay::Spot const& spot, float ax, float ay, float bx, float by, float z = 0.0f)
{
    return BlockedWay::Passes(spot, 0, ax, ay, z, bx, by, z);
}

void Run()
{
    BlockedWay::Spot const spot = At(1, 50.0f, 0.0f);
    Check(Walk(spot, 0.0f, 0.0f, 100.0f, 0.0f), "a walk through the circle");
    Check(!Walk(spot, 0.0f, 20.0f, 100.0f, 20.0f), "a walk beside it");
    Check(!Walk(spot, 0.0f, 0.0f, 30.0f, 0.0f), "a walk that ends before it");
    Check(!Walk(spot, 0.0f, 0.0f, 100.0f, 0.0f, 20.0f), "a walk on a floor above it");
    Check(!BlockedWay::Passes(spot, 1, 0.0f, 0.0f, 0.0f, 100.0f, 0.0f, 0.0f), "another map");
    Check(!Walk(spot, 45.0f, 0.0f, 0.0f, 0.0f), "a walk out of the circle it begins in");
    Check(Walk(spot, 45.0f, 0.0f, 100.0f, 0.0f), "a walk on through it");

    BlockedWay::Notes notes;
    BlockedWay::Note(notes, spot, 1000);
    BlockedWay::Note(notes, At(1, 60.0f, 0.0f), 2000);
    Check(notes.count == 1 && notes.spots[0].x == 60.0f, "a creature noted again takes its place");
    Check(BlockedWay::Live(notes, 2000 + BlockedWay::NOTE_MS - 1).size() == 1, "a note lives ten minutes");
    Check(BlockedWay::Live(notes, 2000 + BlockedWay::NOTE_MS).empty(), "then it is gone");
    for (std::uint64_t id = 2; id <= BlockedWay::SPOTS_MAX + 1; ++id)
        BlockedWay::Note(notes, At(id, 0.0f, 0.0f), static_cast<std::uint32_t>(3000 + id));
    bool oldest = false;
    for (std::size_t i = 0; i < notes.count; ++i)
        oldest = oldest || notes.spots[i].id == 1;
    Check(notes.count == BlockedWay::SPOTS_MAX && !oldest, "a full list drops the oldest");
}
}  // namespace

int main()
{
    Run();
    int const clean = failed;
    int const checks = passed + failed;
    BlockedWay::mutant = BlockedWay::Mutant::NoLeaving;
    std::printf("mutant NoLeaving:\n");
    Run();
    bool const survived = failed == clean;
    std::printf("blocked-way: %d passed, %d failed, %d mutants survived\n", checks - clean, clean, survived ? 1 : 0);
    return clean || survived ? 1 : 0;
}
