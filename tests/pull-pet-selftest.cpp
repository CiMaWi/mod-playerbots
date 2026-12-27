/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the pet's part in a pull (src/Ai/Awareness/PullPetRules.h, awareness-6 AY7), on the places of the
// red pulls of 2026-12-27: a creature held 14 yd from its nearest neighbour, the pet by the hunter 30 yd off. The pet
// waits there and goes once the creature has come out; a creature that stays brings whoever notices the pet. A mutant
// per clause that the cases refuse. Exit code 1 on a failed check.
#include <functional>
#include <iostream>
#include <string>
#include <vector>

#define PULL_PET_MUTANTS
#include "PullPetRules.h"

namespace
{
using namespace PullPetRules;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

constexpr float REACH = 20.0f;
constexpr std::int16_t TARGET = 0;
constexpr Place BOT{0.0f, 0.0f, 0.0f};
constexpr Place PET{2.0f, 1.0f, 0.0f};

Seen Enemy(std::uint64_t guid, float x, float y = 0.0f)
{
    Seen unit;
    unit.guid = guid;
    unit.side = AwarenessRules::Side::Enemy;
    unit.x = unit.homeX = x;
    unit.y = unit.homeY = y;
    unit.reachYards = REACH;
    return unit;
}

// The target 30 yd ahead, its three neighbours behind it
Picture Camp()
{
    Picture picture;
    picture.units[0] = Enemy(1, 30.0f);
    picture.units[1] = Enemy(2, 44.0f);
    picture.units[2] = Enemy(3, 48.0f, 3.0f);
    picture.units[3] = Enemy(4, 48.0f, -3.0f);
    picture.count = 4;
    return picture;
}

void Fight(Seen& unit)
{
    unit.busy = AwarenessRules::Busy::Fighting;
    unit.fightsGuid = 99;
}

struct Case
{
    std::string name;
    std::function<bool()> right;
};

std::vector<Case> Cases()
{
    auto const waitsAt = [](float x) { return Waits(Camp(), TARGET, BOT, PET, {x, 0.0f, 0.0f}); };
    return {
        {"held at its place, 14 yd from its neighbour: the pet waits", [=] { return waitsAt(30.0f); }},
        {"on its way out, 20 yd from the neighbour: it waits", [=] { return waitsAt(24.0f); }},
        {"22 yd from it, the pet would go behind the creature: it waits", [=] { return waitsAt(20.0f); }},
        {"come out, 30 yd from it: the pet goes", [=] { return !waitsAt(14.0f); }},
        {"no neighbours: it goes at once",
         []
         {
             Picture alone = Camp();
             alone.count = 1;
             return !Waits(alone, TARGET, BOT, PET, {30.0f, 0.0f, 0.0f});
         }},
        {"the neighbours fight already: it goes",
         []
         {
             Picture picture = Camp();
             for (std::size_t i = 1; i < picture.count; ++i)
                 Fight(picture.units[i]);
             return !Waits(picture, TARGET, BOT, PET, {30.0f, 0.0f, 0.0f});
         }},
        {"a neighbour beside the pet's way, far from its end: it waits",
         []
         {
             Picture picture = Camp();
             picture.units[1] = Enemy(2, 15.0f, 21.0f);
             picture.count = 2;
             return Waits(picture, TARGET, BOT, PET, {40.0f, 0.0f, 0.0f});
         }},
        {"the creature has come up to the bot: the pet goes, whoever stands near",
         []
         {
             Picture picture = Camp();
             picture.units[1] = Enemy(2, 15.0f);
             return !Waits(picture, TARGET, BOT, PET, {4.0f, 0.0f, 0.0f});
         }},
        {"a creature that stays brings its three neighbours, itself not among them",
         []
         {
             AwarenessRules::UnitList const list = Noticing(Camp(), TARGET, WayAt(PET, {30.0f, 0.0f, 0.0f}));
             return list.size == 3 && list.refs[0] == 1 && list.refs[1] == 2 && list.refs[2] == 3;
         }},
        {"one that fights hand to hand comes", [] { return Comes(false, false, false); }},
        {"one that shoots stays", [] { return !Comes(true, false, false); }},
        {"... and comes round a corner", [] { return Comes(true, true, false); }},
        {"one that cannot move stays, corner or not",
         [] { return !Comes(false, false, true) && !Comes(false, true, true); }},
    };
}
}  // namespace

int main()
{
    std::vector<Case> const cases = Cases();
    for (Case const& c : cases)
        Check(c.right(), c.name);

    std::vector<std::pair<Mutant, std::string>> const mutants = {
        {Mutant::NeverWaits, "never waits"},
        {Mutant::WaitsForEver, "waits for ever"},
        {Mutant::OnlyItsPlace, "only the pet's own place is asked"},
        {Mutant::StopsAtTheTarget, "the pet stops before its target"},
        {Mutant::FightersNotice, "who fights already counts"},
        {Mutant::TargetNotices, "the creature itself counts"},
        {Mutant::ShooterComes, "one that shoots comes"},
        {Mutant::RootedComes, "one that cannot move comes"},
    };
    for (auto const& [which, name] : mutants)
    {
        mutant = which;
        bool refused = false;
        for (Case const& c : cases)
            refused = refused || !c.right();
        mutant = Mutant::None;
        Check(refused, "mutant refused: " + name);
    }
    std::cout << "pull-pet: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
