/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Who may take an arena team (src/Bot/TeamActivityRules.h): every state against every use, and the two claims in both
// orders.
// clang++ -std=c++20 -Isrc/Bot tests/team-activity-selftest.cpp

#include <array>
#include <iostream>
#include <string>

#include "TeamActivityRules.h"

using namespace TeamActivityRules;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    ++(ok ? passed : failed);
    if (!ok)
        std::cout << "FAIL " << what << "\n";
}

Facts With(State state)
{
    Facts facts;
    facts.Moving = state == State::Moving;
    facts.Playing = state == State::Playing;
    facts.Reserved = state == State::Reserved;
    facts.Queued = state == State::Queued;
    facts.Pinned = state == State::Pinned;
    return facts;
}

void TestUses()
{
    struct Row
    {
        State Does;
        bool Match;
        bool Depart;
        bool Members;
    };
    std::array<Row, 6> const rows = {{{State::Free, true, true, true},
                                      {State::Moving, false, false, false},
                                      {State::Playing, false, true, false},
                                      {State::Reserved, false, false, false},
                                      {State::Queued, false, true, false},
                                      {State::Pinned, false, false, true}}};
    for (Row const& row : rows)
    {
        std::string const name = "state " + std::to_string(static_cast<int>(row.Does));
        Facts const facts = With(row.Does);
        Check(StateOf(facts) == row.Does, name + " is told as itself");
        Check((Obstacle(facts, Use::Match) == State::Free) == row.Match, name + ": a match");
        Check((Obstacle(facts, Use::Depart) == State::Free) == row.Depart, name + ": a depart");
        Check((Obstacle(facts, Use::Members) == State::Free) == row.Members, name + ": a change of members");
        if (!row.Match)
            Check(Obstacle(facts, Use::Match) == row.Does, name + ": the obstacle is named");
    }
}

void TestMixed()
{
    // A match the matchmaker made: reserved while it is played, so no depart although playing alone would only wait
    Facts matchmade;
    matchmade.Reserved = matchmade.Playing = true;
    Check(StateOf(matchmade) == State::Playing, "a matchmade match reads as playing");
    Check(Obstacle(matchmade, Use::Depart) == State::Reserved, "no depart out of a matchmade match");

    Facts pinnedQueue;
    pinnedQueue.Pinned = pinnedQueue.Queued = true;
    Check(Obstacle(pinnedQueue, Use::Depart) == State::Pinned, "a pin stops a depart that a queue would not");
    Check(Obstacle(pinnedQueue, Use::Members) == State::Queued, "a queue stops a change that a pin would not");
}

void TestClaims()
{
    using Kind = Claims::Kind;
    for (Kind const first : {Kind::Match, Kind::Move})
    {
        for (Kind const second : {Kind::Match, Kind::Move})
        {
            std::string const name =
                std::to_string(static_cast<int>(first)) + " then " + std::to_string(static_cast<int>(second));
            Claims claims;
            Check(claims.Empty() && claims.Take(7, first), name + ": a free team is taken");
            Check(claims.Take(7, second) == (first == second), name + ": only the same kind gets it again");
            Check(claims.Holds(7, first) && claims.Holds(7, second) == (first == second),
                  name + ": the first holds it");
            Check(claims.Take(8, second), name + ": another team is free");
            if (first != second)
            {
                claims.Release(7, second);
                Check(claims.Holds(7, first), name + ": the other kind cannot release it");
            }

            claims.Release(7, first);
            Check(!claims.IsHeld(7) && claims.IsHeld(8), name + ": released");
            Check(claims.Take(7, second), name + ": then the second gets it");
        }
    }
}
}  // namespace

int main()
{
    TestUses();
    TestMixed();
    TestClaims();
    std::cout << "team-activity: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
