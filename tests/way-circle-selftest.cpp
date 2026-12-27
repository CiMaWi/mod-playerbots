/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// What the way round is asked with (src/Ai/Steering/WayCircleRules.h; awareness-supervised INTERFACE.md §1, *Input*):
// the circles from the awareness picture and the floor's points. Each wrong rule has to fail a check

#define WAY_CIRCLE_RULES_MUTANTS

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "WayCircleRules.h"

using namespace WayCircleRules;
using AwarenessRules::Busy;
using WayRoundRules::CELLS_MAX;

namespace
{
int passed = 0;
int failed = 0;
bool quiet = false;

void Check(bool ok, char const* text)
{
    ok ? ++passed : ++failed;
    if (!ok && !quiet)
        std::printf("FAILED: %s\n", text);
}

bool Near(float a, float b) { return std::abs(a - b) < 0.01f; }

bool At(Spot const& spot, float x, float y, float z) { return Near(spot.x, x) && Near(spot.y, y) && Near(spot.z, z); }

Seen Wolf()
{
    Seen seen;
    seen.guid = 7;
    seen.side = AwarenessRules::Side::Enemy;
    seen.x = 100.0f;
    seen.y = 50.0f;
    seen.z = 20.0f;
    seen.reachYards = 15.0f;
    seen.bandYards = 6.0f;
    return seen;
}

// 10 yd east, then 20 yd north uphill, at 2.5 yd/s: there after 4 and 12 s
Seen Patrol()
{
    Seen seen = Wolf();
    seen.busy = Busy::OnPath;
    seen.motion = AwarenessRules::Motion::Path;
    seen.aheadCount = 2;
    seen.aheadX[0] = seen.aheadX[1] = 110.0f;
    seen.aheadY[0] = 50.0f;
    seen.aheadY[1] = 70.0f;
    seen.aheadZ[0] = 20.0f;
    seen.aheadZ[1] = 28.0f;
    seen.aheadSpeed = 2.5f;
    return seen;
}

void TestCircles()
{
    Check(HasCircle(Wolf()) && HasCircle(Patrol()), "an idle creature and one on a path have a circle");
    for (Busy const busy : {Busy::Fighting, Busy::Evading, Busy::Dead})
    {
        Seen seen = Wolf();
        seen.busy = busy;
        Check(!HasCircle(seen), "a busy creature has no circle");
    }
    Seen tame = Wolf();
    tame.reachYards = 0.0f;
    Seen ally = Wolf();
    ally.side = AwarenessRules::Side::Ally;
    Check(!HasCircle(tame) && !HasCircle(ally), "one that starts no fight has no circle");

    Seen wanderer = Wolf();
    wanderer.wanderYards = 5.0f;
    Check(!Moves(Wolf()) && Moves(wanderer) && Moves(Patrol()),
          "a wanderer and a patrol move, a standing one does not");

    Circle const still = CircleOf(Wolf(), nullptr, 3.0f, 0.0f);
    Check(still.id == 7 && At(still.at, 100.0f, 50.0f, 20.0f) && still.radius == 15.0f && still.bandYards == 6.0f &&
              still.entry == WayRoundRules::Entry::Shut && !still.aheadCount,
          "a standing creature keeps its place, its reach and its band, not judged yet");
    Spot const moved{103.0f, 52.0f, 21.0f};
    Check(At(CircleOf(Wolf(), &moved, 3.0f, 0.0f).at, 103.0f, 52.0f, 21.0f),
          "the near picture's place is the circle's");
    Circle const wide = CircleOf(Wolf(), nullptr, 3.0f, 3.5f);
    Check(wide.radius == 18.5f && wide.bandYards == 6.0f, "a pet out widens the circle by the yards it follows at");

    Circle const fresh = CircleOf(Patrol(), nullptr, 0.0f, 0.0f);
    Check(fresh.aheadCount == 2 && Near(fresh.aheadSeconds[0], 4.0f) && Near(fresh.aheadSeconds[1], 12.0f) &&
              At(fresh.ahead[1], 110.0f, 70.0f, 28.0f),
          "a patrol's places ahead have the times its pace gives them");
    Circle const old = CircleOf(Patrol(), nullptr, 3.0f, 0.0f);
    Check(old.aheadCount == 2 && Near(old.aheadSeconds[0], 1.0f) && Near(old.aheadSeconds[1], 9.0f),
          "the times are less by the picture's age");
    Check(At(old.at, 107.5f, 50.0f, 20.0f), "a patrol not near went on along its path since the picture");
    Circle const turned = CircleOf(Patrol(), nullptr, 8.0f, 0.0f);
    Check(turned.aheadCount == 1 && Near(turned.aheadSeconds[0], 4.0f) && At(turned.at, 110.0f, 60.0f, 24.0f),
          "a place it has passed is gone");
    Circle const done = CircleOf(Patrol(), nullptr, 20.0f, 0.0f);
    Check(!done.aheadCount && At(done.at, 110.0f, 70.0f, 28.0f), "past the last place it stands there");
    // The same instant from any age: where it is t seconds from now
    for (float age : {0.0f, 1.0f, 3.0f, 5.0f, 11.0f})
    {
        Circle const circle = CircleOf(Patrol(), nullptr, age, 0.0f);
        Spot const then = WayRoundRules::PlaceAt(circle, 12.0f - age);
        Check(At(then, 110.0f, 70.0f, 28.0f), "every age says the same of one instant");
    }
    Seen paceless = Patrol();
    paceless.aheadSpeed = 0.0f;
    Check(!CircleOf(paceless, nullptr, 1.0f, 0.0f).aheadCount, "without a pace there are no times, so no places ahead");
}

// The search sees what the layer sees: from the bot's place or its way, and nobody asked is no sight
// A player of the near picture the bot keeps away from (INTERFACE.md §9)
void TestPlayers()
{
    SteeringRules::Unit player;
    player.id = 7;
    player.player = true;
    player.x = 10.0f;
    player.y = 20.0f;
    player.z = 5.0f;
    player.aggroReach = 25.0f;
    player.bandYards = 30.0f;
    Check(HasCircle(player), "a player the bot keeps away from has a circle");
    Circle const circle = CircleOf(player, 3.5f);
    Check(circle.id == 7 && circle.at.x == 10.0f && circle.at.y == 20.0f && circle.at.z == 5.0f &&
              circle.radius == 28.5f && circle.bandYards == 30.0f && !circle.aheadCount &&
              circle.entry == WayRoundRules::Entry::Shut,
          "its circle is shut, where it stands, its reach and the pet's distance wide");
    SteeringRules::Unit behindTree = player;
    behindTree.inSight = false;
    behindTree.unseenSeconds = 10.0f;
    Check(HasCircle(behindTree), "out of sight for a while it keeps its circle");
    behindTree.unseenSeconds = 60.0f;
    Check(!HasCircle(behindTree), "... not for ever");
    SteeringRules::Unit other = player;
    other.aggroReach = 0.0f;
    Check(!HasCircle(other), "any other player has none");
    SteeringRules::Unit above = player;
    above.heightToBot = 31.0f;
    Check(!HasCircle(above), "nor one out of the height band");
    SteeringRules::Unit creature = player;
    creature.player = false;
    Check(!HasCircle(creature), "a creature's circle is the picture's");
}

void TestSight()
{
    using SteeringRules::SightMemo;
    Seen seen = Wolf();
    seen.inSight = true;
    SightMemo blind{.known = true, .sight = false};
    Check(!Hidden(seen, nullptr) && !Hidden(seen, &blind), "one in the picture's sight is not hidden");
    seen.inSight = false;
    Check(Hidden(seen, nullptr) && Hidden(seen, &blind), "one nobody sees is hidden");
    SightMemo const never;
    Check(Hidden(seen, &never), "one the layer never asked about is hidden");
    SightMemo const here{.known = true, .sight = true};
    Check(!Hidden(seen, &here), "one the layer sees from the bot's place is not hidden");
    SightMemo ahead = blind;
    SteeringRules::TakeWaySight(ahead, true, 1000);
    Check(!Hidden(seen, &ahead), "one the layer sees from the bot's way is not hidden");
    SteeringRules::TakeWaySight(ahead, false, 2000);
    Check(Hidden(seen, &ahead), "one no longer in sight of the way is hidden again");
    // The layer's keep-out of a unit asked about and the search's sight never differ
    for (SightMemo const& memo : {blind, here, ahead})
    {
        SteeringRules::Unit unit;
        SteeringRules::SightInto(memo, 3000, unit);
        Check(unit.inSight != Hidden(seen, &memo), "the layer and the search differ on one creature");
    }
}

void TestLattice()
{
    for (float const centre : {0.0f, 1.0f, -1.0f, 3.999f, 4.0f, -8712.34f, 9999.99f, -0.0001f, 16000.001f})
    {
        float const offset = LatticeOffset(centre);
        double const at = (static_cast<double>(centre) + offset) / WayRoundRules::FLOOR_STEP_YARDS;
        Check(offset >= 0.0f && offset < WayRoundRules::FLOOR_STEP_YARDS && std::abs(at - std::round(at)) < 0.001,
              "the grid lies at whole multiples of its step, whatever the bot's place");
    }
}

void TestBehind()
{
    Check(WholeFromBehind(true, 24.9f, 21.3f, 24.9f, 20.2f), "a line whole from its far end has floor");
    Check(WholeFromBehind(true, 20.7f, 138.5f, 21.5f, 139.4f), "a bot beside the mesh stands on its edge");
    Check(!WholeFromBehind(true, 23.8f, 21.3f, 24.9f, 20.2f),
          "a line that falls short from its far end proves nothing");
    Check(!WholeFromBehind(true, 24.9f, 12.0f, 24.9f, 20.2f), "a line that ends under the start is another floor's");
    Check(!WholeFromBehind(false, 0.0f, 20.2f, 0.9f, 20.2f), "a short line whose far end stands on no floor has none");
}

void TestFloor()
{
    // A lower storey first, then the bot's own: the bot's stays whole
    std::vector<float> heights(1500, -40.0f);
    heights.insert(heights.end(), 1500, 10.0f);
    CutByHeight(heights, 10.0f, [](float z) { return z; });
    std::size_t own = 0;
    for (float const z : heights)
        own += z == 10.0f;
    Check(heights.size() == CELLS_MAX && own == 1500, "too many points: those at the bot's height stay");
    std::vector<float> few{1.0f, 90.0f, 2.0f};
    CutByHeight(few, 0.0f, [](float z) { return z; });
    Check(few == std::vector<float>{1.0f, 90.0f, 2.0f}, "points that fit stay as they are");

    // Polygons 10 to 19 are one piece, 20 to 29 another, the rest unknown to the table: each only itself
    auto const same = [](int a, int b) { return a >= 10 && b >= 10 && a < 30 && b < 30 && a / 10 == b / 10; };
    Pieces<int, decltype(same)> pieces(same);
    std::vector<std::uint32_t> numbers;
    for (int const ref : {12, 12, 25, 17, 3, 21, 4, 3, 10})
        numbers.push_back(pieces.Of(ref));
    Check(numbers == std::vector<std::uint32_t>{0, 0, 1, 0, 2, 1, 3, 2, 0},
          "a polygon has the number of the first one of its piece");
}

void All()
{
    TestCircles();
    TestPlayers();
    TestSight();
    TestLattice();
    TestBehind();
    TestFloor();
}
}  // namespace

int main()
{
    All();
    int const good = passed;
    int const bad = failed;
    int missed = 0;
    quiet = true;
    for (Mutant const one :
         {Mutant::BusyHasCircle, Mutant::PictureIsNew, Mutant::StaysBehind, Mutant::LatticeOfTheBot,
          Mutant::CutsTheLast, Mutant::OnePiece, Mutant::LandsBelow, Mutant::StandsNowhere, Mutant::PetForgotten,
          Mutant::WaySightLeftOut, Mutant::NotAskedIsSeen, Mutant::AnyPlayerHasCircle, Mutant::PlayerForgottenAtOnce})
    {
        mutant = one;
        failed = 0;
        All();
        if (!failed)
        {
            std::printf("FAILED: the wrong rule %d passes every check\n", static_cast<int>(one));
            ++missed;
        }
    }
    std::printf("way-circle: %d passed, %d failed\n", good + 13 - missed, bad + missed);
    return bad + missed ? 1 : 0;
}
