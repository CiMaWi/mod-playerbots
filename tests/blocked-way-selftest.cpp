// awareness AV5a: what shut a walk's way (BlockedWayRules.h)
#define BLOCKED_WAY_MUTANTS
#include <cstdio>
#include <utility>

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
    Check(BlockedWay::Live(notes, 1000 + BlockedWay::NOTE_MS - 1).size() == 1, "a note lives ten minutes");
    Check(BlockedWay::Live(notes, 1000 + BlockedWay::NOTE_MS).empty(), "from the first time it was noted");
    BlockedWay::Note(notes, spot, 1000 + BlockedWay::NOTE_MS);
    Check(notes.spots[0].notedMs == 1000 + BlockedWay::NOTE_MS, "noted anew once it is gone");
    for (std::uint64_t id = 2; id <= BlockedWay::SPOTS_MAX + 1; ++id)
        BlockedWay::Note(notes, At(id, 0.0f, 0.0f), static_cast<std::uint32_t>(3000 + id));
    bool oldest = false;
    for (std::size_t i = 0; i < notes.count; ++i)
        oldest = oldest || notes.spots[i].id == 1;
    Check(notes.count == BlockedWay::SPOTS_MAX && !oldest, "a full list drops the oldest");
}

// What the bot sees of a note
void Sights()
{
    BlockedWay::Spot spot = At(1, 50.0f, 0.0f);
    spot.notedMs = 1000;
    BlockedWay::Sight moved;
    moved.seen = true;
    moved.x = 80.0f;
    BlockedWay::Spot now = spot;
    Check(BlockedWay::Seen(now, moved) && now.x == 80.0f && now.notedMs == 1000, "moved: the note goes with it");
    BlockedWay::Sight dead;
    dead.dead = true;
    now = spot;
    Check(!BlockedWay::Seen(now, dead), "dead");
    BlockedWay::Sight beatable = moved;
    beatable.beatable = true;
    now = spot;
    Check(!BlockedWay::Seen(now, beatable), "beatable now");
    BlockedWay::Sight still = moved;
    still.x = 50.0f;
    now = spot;
    Check(BlockedWay::Seen(now, still) && now.x == 50.0f, "still there");

    BlockedWay::Sight empty;
    empty.placeInSight = true;
    empty.placeYards = 40.0f;
    empty.sightYards = 60.0f;
    now = spot;
    Check(!BlockedWay::Seen(now, empty), "its place in sight and empty");
    BlockedWay::Sight unsure = empty;
    unsure.maybeThere = true;
    Check(BlockedWay::Seen(now, unsure), "out of sight: the picture still holds it");
    BlockedWay::Sight walled = empty;
    walled.placeInSight = false;
    Check(BlockedWay::Seen(now, walled), "out of sight: a wall before its place");
    BlockedWay::Sight far = empty;
    far.placeYards = 75.0f;
    Check(BlockedWay::Seen(now, far), "empty place seen from too far");
    far.placeYards = 65.0f;
    Check(!BlockedWay::Seen(now, far), "the circle's near edge is within sight");

    BlockedWay::Notes notes;
    BlockedWay::Note(notes, At(1, 0.0f, 0.0f), 1000);
    BlockedWay::Note(notes, At(2, 0.0f, 0.0f), 1000);
    BlockedWay::Note(notes, At(3, 0.0f, 0.0f), 1000);
    BlockedWay::Reconsider(notes,
                           [&dead, &unsure](BlockedWay::Spot const& one) { return one.id == 2 ? dead : unsure; });
    Check(notes.count == 2 && notes.spots[0].id == 1 && notes.spots[1].id == 3, "the notes that stay");
}
}  // namespace

int main()
{
    Run();
    Sights();
    int const clean = failed;
    int const checks = passed + failed;
    int survived = 0;
    for (auto const [mutant, name] : {std::pair{BlockedWay::Mutant::NoLeaving, "NoLeaving"},
                                      std::pair{BlockedWay::Mutant::SightIgnored, "SightIgnored"},
                                      std::pair{BlockedWay::Mutant::TimeRenewed, "TimeRenewed"}})
    {
        BlockedWay::mutant = mutant;
        std::printf("mutant %s:\n", name);
        int const before = failed;
        Run();
        Sights();
        survived += failed == before;
    }
    std::printf("blocked-way: %d passed, %d failed, %d mutants survived\n", checks - clean, clean, survived);
    return clean || survived ? 1 : 0;
}
