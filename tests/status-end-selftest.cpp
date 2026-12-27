/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the status-end rules (consolidation CS14, design rpg-action-layer.md 2.6): every status has a
// row, the clean-up table equals design 2.3 cell by cell, Judged is false for exactly three outcomes, every outcome
// has its own word, the duration bit and the reset rule of design 6.2.
// Build (Git Bash, module root): clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg tests/status-end-selftest.cpp

#include <cstdio>
#include <cstring>

#include "GiverShutRules.h"
#include "StatusEndRules.h"

namespace
{
using StatusEnd::Outcome;

static_assert(StatusEnd::STATUS_COUNT == 14, "fourteen RPG statuses (RPG_STATUS_END)");
static_assert(StatusEnd::STATUS_DO_JOIN + 1 == StatusEnd::STATUS_COUNT, "do join is the last status");
static_assert(StatusEnd::OUTCOME_COUNT == static_cast<unsigned>(Outcome::Danger) + 1, "nine outcomes");
static_assert(!StatusEnd::CleansUp(StatusEnd::STATUS_COUNT, Outcome::Finished), "no row past the last status");

char const* const STATUS_NAMES[StatusEnd::STATUS_COUNT] = {
    "idle", "go_grind",    "go_camp",   "wander_random", "wander_npc", "do_quest", "travel_flight",
    "rest", "outdoor_pvp", "do_gather", "travel",        "errands",    "do_fish",  "do_join",
};

// Design 2.3, written out: the columns are Arrived Finished TimedOut Stuck Abandoned Interrupted Ordered Sick Danger
// (awareness AW38b: a judged end, cleaned up as every end is). The cells without a site (errands Arrived, travel
// Finished) follow the rule "the clean-up runs at every end".
constexpr bool EXPECTED_CLEAN_UP[StatusEnd::STATUS_COUNT][StatusEnd::OUTCOME_COUNT] = {
    {false, false, false, false, false, false, false, false, false},  // idle
    {false, false, false, false, false, false, false, false, false},  // go grind
    {false, false, false, false, false, false, false, false, false},  // go camp
    {false, false, false, false, false, false, false, false, false},  // wander random
    {false, false, false, false, false, false, false, false, false},  // wander npc
    {false, false, false, false, false, false, false, false, false},  // do quest
    {false, false, false, false, false, false, false, false, false},  // travel flight
    {false, false, false, false, false, false, false, false, false},  // rest
    {true, true, true, true, true, true, true, true, true},           // outdoor PvP (WOP13b)
    {false, false, false, false, false, false, false, false, false},  // do gather
    {true, true, true, true, true, true, true, true, true},           // travel: every end (PA101)
    {true, true, true, true, true, true, true, true, true},           // errands
    {true, true, true, true, true, true, true, true, true},           // do fish: the weapon back at every end (WR16b)
    {false, false, false, false, false, false, false, false, false},  // do join (WS12c)
};

constexpr bool EXPECTED_JUDGED[StatusEnd::OUTCOME_COUNT] = {true, true, true, true, true, false, false, false, true};

char const* const EXPECTED_WORDS[StatusEnd::OUTCOME_COUNT] = {
    "arrived", "finished", "timeout", "stuck", "abandoned", "interrupted", "order", "sick", "danger"};

constexpr bool EXPECTED_DURATION_NORMAL[StatusEnd::STATUS_COUNT] = {false, false, false, true,  true,  false, false,
                                                                    true,  true,  false, false, false, false, false};

// World PvP WP59: a bot sets out on every status but idle and a rest
constexpr bool EXPECTED_SETS_OUT[StatusEnd::STATUS_COUNT] = {false, true, true, true, true, true, true,
                                                             false, true, true, true, true, true, true};

struct Counts
{
    int passed = 0;
    int failed = 0;

    void Check(bool pass, char const* name, char const* detail)
    {
        std::printf("%s %s: %s\n", pass ? "PASS" : "FAIL", name, detail);
        (pass ? passed : failed)++;
    }
};
}  // namespace

int main()
{
    std::printf("status end selftest\n");
    Counts counts;
    char detail[128];

    for (std::uint32_t status = 0; status < StatusEnd::STATUS_COUNT; ++status)
    {
        for (std::uint32_t o = 0; o < StatusEnd::OUTCOME_COUNT; ++o)
        {
            Outcome const outcome = static_cast<Outcome>(o);
            bool const actual = StatusEnd::CleansUp(status, outcome);
            std::snprintf(detail, sizeof(detail), "%s x %s: %s", STATUS_NAMES[status], StatusEnd::Word(outcome),
                          actual ? "yes" : "no");
            counts.Check(actual == EXPECTED_CLEAN_UP[status][o], "clean-up", detail);
        }
    }

    for (std::uint32_t o = 0; o < StatusEnd::OUTCOME_COUNT; ++o)
    {
        Outcome const outcome = static_cast<Outcome>(o);
        char const* const word = StatusEnd::Word(outcome);
        bool unique = true;
        for (std::uint32_t other = 0; other < StatusEnd::OUTCOME_COUNT; ++other)
            if (other != o && std::strcmp(word, StatusEnd::Word(static_cast<Outcome>(other))) == 0)
                unique = false;
        std::snprintf(detail, sizeof(detail), "outcome %u is '%s'", static_cast<unsigned>(o), word);
        counts.Check(word[0] != '\0' && unique && std::strcmp(word, EXPECTED_WORDS[o]) == 0, "word", detail);

        bool const judged = StatusEnd::Judged(outcome);
        std::snprintf(detail, sizeof(detail), "%s: %s", word, judged ? "judged" : "not judged");
        counts.Check(judged == EXPECTED_JUDGED[o], "judged", detail);
    }

    for (std::uint32_t status = 0; status < StatusEnd::STATUS_COUNT; ++status)
    {
        bool const normal = StatusEnd::DurationIsNormalEnd(status);
        std::snprintf(detail, sizeof(detail), "%s: %s", STATUS_NAMES[status], normal ? "normal end" : "not done");
        counts.Check(normal == EXPECTED_DURATION_NORMAL[status], "timeout", detail);
        bool const setsOut = StatusEnd::SetsOut(status);
        std::snprintf(detail, sizeof(detail), "%s: %s", STATUS_NAMES[status], setsOut ? "sets out" : "stays");
        counts.Check(setsOut == EXPECTED_SETS_OUT[status], "sets out", detail);
    }
    counts.Check(!StatusEnd::SetsOut(StatusEnd::STATUS_COUNT), "sets out", "no status past the last");

    for (int farTeleport = 0; farTeleport < 2; ++farTeleport)
    {
        for (int isTravel = 0; isTravel < 2; ++isTravel)
        {
            bool const keeps = StatusEnd::KeepsStatus(farTeleport != 0, isTravel != 0);
            std::snprintf(detail, sizeof(detail), "far teleport %d, trip %d: %s", farTeleport, isTravel,
                          keeps ? "keeps the status" : "ends it");
            counts.Check(keeps == (farTeleport != 0 && isTravel != 0), "reset", detail);
        }
    }

    // The reset list (RpgStatus::Reset): the status starts over unless a far teleport keeps a trip, which keeps its
    // start, and the planner's view goes with the status (CN24f); the RPG memos start fresh; travel's record of failed
    // attempts, a test's constraints and the skill path stay (NR15b, CN24r)
    struct StatusModel
    {
        std::uint32_t startT{0};
        int data{0};
    };
    for (int farTeleport = 0; farTeleport < 2; ++farTeleport)
    {
        for (int isTravel = 0; isTravel < 2; ++isTravel)
        {
            StatusEnd::ResetList const list = StatusEnd::ResetOf(farTeleport != 0, isTravel != 0);
            StatusModel status{4000, 7};
            int planner = 3;
            int memos = 2;
            int failures = 4;
            std::uint64_t const testSet = 0x21 | (std::uint64_t{1} << 40);  // a test's set, a bit past 31 in it
            std::uint64_t constraints = testSet;
            int path = 5;
            StatusEnd::ApplyReset(list.status, status);
            StatusEnd::ApplyReset(list.planner, planner);
            StatusEnd::ApplyReset(list.rpgMemos, memos);
            StatusEnd::ApplyReset(list.failures, failures);
            StatusEnd::ApplyReset(list.testConstraints, constraints);
            StatusEnd::ApplyReset(list.skillPath, path);
            bool const kept = farTeleport != 0 && isTravel != 0;
            std::snprintf(detail, sizeof(detail), "far teleport %d, trip %d: status %s, start %u", farTeleport,
                          isTravel, kept ? "kept" : "fresh", static_cast<unsigned>(status.startT));
            counts.Check(kept ? status.startT == 4000 && status.data == 7 : status.startT == 0 && status.data == 0,
                         "reset list", detail);
            std::snprintf(detail, sizeof(detail), "far teleport %d, trip %d: planner %d, memos %d, constraints %llx",
                          farTeleport, isTravel, planner, memos, static_cast<unsigned long long>(constraints));
            counts.Check(planner == (kept ? 3 : 0) && memos == 0 && constraints == testSet, "reset list", detail);
            std::snprintf(detail, sizeof(detail), "far teleport %d, trip %d: skill path %d", farTeleport, isTravel,
                          path);
            counts.Check(path == 5, "reset list", detail);
            std::snprintf(detail, sizeof(detail), "far teleport %d, trip %d: failures %d", farTeleport, isTravel,
                          failures);
            counts.Check(failures == 4, "reset list", detail);
            // The held trip follows its holder's status (WT64f): kept with it, else ended as Interrupted
            StatusEnd::TripHold<int> hold;
            if (isTravel != 0)
                hold.Begin(StatusEnd::STATUS_TRAVEL, 5);
            StatusEnd::ResetEffect const tripEffect = hold.Reset(farTeleport != 0);
            std::snprintf(detail, sizeof(detail), "far teleport %d, trip %d: held trip %s", farTeleport, isTravel,
                          hold.Held() ? "kept" : "none");
            counts.Check(tripEffect == list.status && (hold.Held() != nullptr) == kept &&
                             hold.Holder() == (kept ? StatusEnd::STATUS_TRAVEL : StatusEnd::STATUS_IDLE),
                         "reset list", detail);
        }
    }

    for (std::uint32_t o = 0; o < StatusEnd::OUTCOME_COUNT; ++o)
    {
        Outcome const outcome = static_cast<Outcome>(o);
        char expected[32];
        std::snprintf(expected, sizeof(expected), "abort:%s", StatusEnd::Word(outcome));
        char const* const source = StatusEnd::TripAbortSource(outcome);
        std::snprintf(detail, sizeof(detail), "%s: %s", StatusEnd::Word(outcome), source);
        counts.Check(std::strcmp(source, expected) == 0, "trip abort source", detail);
    }

    for (std::uint32_t o = 0; o < StatusEnd::OUTCOME_COUNT; ++o)
    {
        Outcome const outcome = static_cast<Outcome>(o);
        bool const unnamed = StatusEnd::TripAbortLogsInfo(false, outcome);
        bool const named = StatusEnd::TripAbortLogsInfo(true, outcome);
        std::snprintf(detail, sizeof(detail), "%s: unnamed %s, named %s", StatusEnd::Word(outcome),
                      unnamed ? "info" : "debug", named ? "info" : "debug");
        counts.Check(named && unnamed == (outcome == Outcome::Ordered), "trip abort log level", detail);
    }

    // Change 3 (design 4.3): an ordered end of a trip (`rpg idle`, a bridge pause, a GM hold or stop) runs the trip's
    // abort arm: the Travel event abort:order (or the order's own source), the trip's abort decision and the INFO
    // line
    counts.Check(StatusEnd::CleansUp(StatusEnd::STATUS_TRAVEL, Outcome::Ordered) &&
                     std::strcmp(StatusEnd::TripAbortSource(Outcome::Ordered), "abort:order") == 0 &&
                     StatusEnd::TripAbortLogsInfo(false, Outcome::Ordered),
                 "ordered trip end", "travel x order: abort:order, the abort decision, an INFO line");
    counts.Check(StatusEnd::CleansUp(StatusEnd::STATUS_ERRANDS, Outcome::Ordered) && StatusEnd::Cut(Outcome::Ordered),
                 "ordered errand end", "errands x order: the clean-up runs, the trip cut");
    // Change 3 for starts (CS14f): a chat order's start or a GM trip order over a running trip ends it as Ordered
    // (the abort arm runs), and so does an Interrupted one (PA101: a trip never goes without its end row)
    counts.Check(StatusEnd::CleansUp(StatusEnd::STATUS_TRAVEL, Outcome::Ordered) &&
                     StatusEnd::CleansUp(StatusEnd::STATUS_TRAVEL, Outcome::Interrupted),
                 "ordered start over a trip", "Start(order) and Start(interrupted) over travel: the abort arm");

    // Change 2 for starts (CS14f): an errand or inn start ends a running status as Interrupted (errands end cut, a
    // trip with its row, PA101), a sick start as Sick (both clean up: one row errand_sick / abort:sick); the planner
    // judges neither
    counts.Check(StatusEnd::CleansUp(StatusEnd::STATUS_ERRANDS, Outcome::Interrupted) &&
                     StatusEnd::Cut(Outcome::Interrupted) &&
                     StatusEnd::CleansUp(StatusEnd::STATUS_TRAVEL, Outcome::Interrupted) &&
                     !StatusEnd::Judged(Outcome::Interrupted),
                 "interrupting start", "errand or inn start: the errands' and the trip's end row, not judged");
    counts.Check(StatusEnd::CleansUp(StatusEnd::STATUS_ERRANDS, Outcome::Sick) &&
                     StatusEnd::CleansUp(StatusEnd::STATUS_TRAVEL, Outcome::Sick) && !StatusEnd::Judged(Outcome::Sick),
                 "sick start", "sick rest over errands or a trip: their clean-up, not judged");

    // Change 1 (CS14d): a stuck errand walk runs the errand's clean-up; it was the one judged outcome that did not
    counts.Check(StatusEnd::CleansUp(StatusEnd::STATUS_ERRANDS, Outcome::Stuck), "stuck errand end",
                 "errands x stuck: the clean-up runs");
    int cuts = 0;
    for (std::uint32_t o = 0; o < StatusEnd::OUTCOME_COUNT; ++o)
        cuts += StatusEnd::Cut(static_cast<Outcome>(o)) ? 1 : 0;
    counts.Check(cuts == 2, "cut", "only an interruption and an order cut a status from outside");
    int falseCells = 0;
    for (std::uint32_t st = StatusEnd::STATUS_TRAVEL; st <= StatusEnd::STATUS_ERRANDS; ++st)  // the two with one
        for (std::uint32_t o = 0; o < StatusEnd::OUTCOME_COUNT; ++o)
            if (!StatusEnd::CleansUp(st, static_cast<Outcome>(o)))
                ++falseCells;
    std::snprintf(detail, sizeof(detail), "%d false cells", falseCells);
    counts.Check(falseCells == 0, "clean-up table: every end", detail);

    // Outdoor-pvp-objectives WOP14: a visit's clean-up gives up its wish for the PvP flag, so no end goes without it
    bool everyEnd = true;
    for (std::uint32_t end = 0; end < StatusEnd::OUTCOME_COUNT; ++end)
        everyEnd = everyEnd && StatusEnd::CleansUp(StatusEnd::STATUS_OUTDOOR_PVP, static_cast<Outcome>(end));
    bool everyReset = true;
    for (bool const far : {false, true})
        for (bool const trip : {false, true})
            everyReset = everyReset && StatusEnd::ResetCleansUp(StatusEnd::STATUS_OUTDOOR_PVP,
                                                                StatusEnd::ResetOf(far, trip)) != (far && trip);
    counts.Check(everyEnd && everyReset, "outdoor PvP: every end gives up the flag's wish",
                 "every outcome and every reset that does not keep the status");

    // WT64c: the errand status's deadline clock leaves out the time its trips ran, ended and held
    counts.Check(StatusEnd::NoTripMs(1200000, 0, 0) == 1200000, "errand clock: no trip, the status's age", "");
    counts.Check(StatusEnd::NoTripMs(1500000, 600000, 0) == 900000, "errand clock: an ended trip's time left out", "");
    counts.Check(StatusEnd::NoTripMs(1500000, 300000, 400000) == 800000,
                 "errand clock: the held trip's time left out too (mutant: only the ended ones)", "");
    counts.Check(StatusEnd::NoTripMs(1000, 900, 200) == 0, "errand clock: never below zero", "");
    counts.Check(StatusEnd::NoTripMs(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu) == 0, "errand clock: no overflow", "");

    // QT38, PT.2 (QS.6): a held trip's follower takes the givers it passes on foot on a walk, whatever the trip is for;
    // only outdoor PvP's trip, a group follow trip (past the last status), a ride, a flight or a dock's approach keep
    // going. Every status is asked on all three gates
    int takers = 0;
    for (std::uint32_t st = 0; st < StatusEnd::STATUS_COUNT; ++st)
    {
        bool const expected = st != StatusEnd::STATUS_OUTDOOR_PVP;
        takers += StatusEnd::FollowerTakesGivers(st, true, true) ? 1 : 0;
        std::snprintf(detail, sizeof(detail), "status %s (mutant: a list of holders that leaves it out)",
                      STATUS_NAMES[st]);
        counts.Check(StatusEnd::FollowerTakesGivers(st, true, true) == expected, "trip givers: on foot on a walk",
                     detail);
        counts.Check(!StatusEnd::FollowerTakesGivers(st, false, true), "trip givers: aboard",
                     "a ride, a flight or a route still asked for keeps going");
        counts.Check(!StatusEnd::FollowerTakesGivers(st, true, false), "trip givers: a dock",
                     "a leg that is no walk (a vessel's approach) keeps going");
    }
    std::snprintf(detail, sizeof(detail), "%d statuses", takers);
    counts.Check(takers == static_cast<int>(StatusEnd::STATUS_COUNT) - 1, "trip givers: every status but outdoor PvP",
                 detail);
    counts.Check(!StatusEnd::FollowerTakesGivers(StatusEnd::STATUS_COUNT, true, true), "trip givers: group follow",
                 "a follow trip (FOLLOW_HOLDER, past the last status) keeps cohesion, no errands");
    // Pathing-instances PI8: the follower steps every living bot's trip and a dead bot's only when it is its ghost's
    // own
    for (std::uint32_t holder = 0; holder <= StatusEnd::GHOST_HOLDER; ++holder)
    {
        bool const ghost = holder == StatusEnd::STATUS_COUNT + 1;
        counts.Check(StatusEnd::FollowerSteps(holder, true) == !ghost, "ghost trip: alive",
                     "a revived bot steps no ghost's trip, every other trip goes on");
        counts.Check(StatusEnd::FollowerSteps(holder, false) == ghost, "ghost trip: dead",
                     "a dead bot steps its ghost's trip and no other");
    }
    counts.Check(!StatusEnd::FollowerTakesGivers(StatusEnd::GHOST_HOLDER, true, true) &&
                     !StatusEnd::TripEndsHolder(StatusEnd::GHOST_HOLDER),
                 "ghost trip: its holder", "it takes no givers, and its end waits for its caller");
    // QT38 review: a giver whose stand is reached only by a trip of its own is skipped and the held trip steps on the
    // same tick; only an approach or a take that holds the bot turns the trip aside (its clocks pause)
    counts.Check(StatusEnd::FollowerGiver(false, false) == StatusEnd::TripGiver::Step, "trip givers: none in reach",
                 "no giver holds the bot: the trip steps");
    counts.Check(StatusEnd::FollowerGiver(true, false) == StatusEnd::TripGiver::Aside, "trip givers: an approach",
                 "the approach or the take holds the bot: the trip yields");
    counts.Check(StatusEnd::FollowerGiver(true, true) == StatusEnd::TripGiver::Skip, "trip givers: far round",
                 "an approach by a trip of its own skips the giver (mutant: the trip yields and stands still)");
    counts.Check(StatusEnd::FollowerGiver(false, true) == StatusEnd::TripGiver::Step,
                 "trip givers: a stale far-round walk", "no giver holds the bot: the trip steps");
    // PD.3: the trip's own goal is judged by the trip's end only (mutant: the goal is Other, as any giver)
    using StatusEnd::GiverWalk;
    using StatusEnd::GoalGiver;
    using StatusEnd::TripGoalGiver;
    counts.Check(TripGoalGiver(true, false, GiverWalk::Unasked) == GoalGiver::Step, "goal giver: far",
                 "the trip steps, and no approach can skip the giver");
    counts.Check(TripGoalGiver(true, true, GiverWalk::Unasked) == GoalGiver::Ask, "goal giver: near",
                 "the approach is asked before the trip ends");
    counts.Check(TripGoalGiver(true, true, GiverWalk::Feet) == GoalGiver::Arrive, "goal giver: near and walkable",
                 "the trip ends as arrived");
    counts.Check(TripGoalGiver(true, true, GiverWalk::ByTrip) == GoalGiver::Step, "goal giver: a floor away",
                 "a way that needs a trip: the held trip goes on to its end");
    counts.Check(TripGoalGiver(true, true, GiverWalk::Failed) == GoalGiver::Step, "goal giver: no way from here",
                 "the trip goes on to its end");
    for (GiverWalk const walk : {GiverWalk::Unasked, GiverWalk::Feet, GiverWalk::ByTrip, GiverWalk::Failed})
        counts.Check(TripGoalGiver(false, true, walk) == GoalGiver::Other, "goal giver: another giver on the way",
                     "not the goal: Aside or Skip as any giver");

    // Awareness-6 AY5: the walk to a giver gave up at a creature
    using StatusEnd::GiverShut;
    using StatusEnd::GiverShutOf;
    counts.Check(GiverShutOf(false, true, false) == GiverShut::No, "giver shut: no give-up", "the approach goes on");
    counts.Check(GiverShutOf(true, false, false) == GiverShut::Skip, "giver shut: one on the way",
                 "skipped, and the order goes on (mutant: nobody takes it and the bot stands to the net)");
    counts.Check(GiverShutOf(true, false, true) == GiverShut::Skip, "giver shut: beside a trip",
                 "skipped, and the trip steps");
    counts.Check(GiverShutOf(true, true, false) == GiverShut::EndsOrder, "giver shut: the order's ender",
                 "the order ends danger (mutant: it ends no_ender)");
    counts.Check(GiverShutOf(true, true, true) == GiverShut::Skip, "giver shut: the ender on a trip",
                 "the trip goes on, and its end judges the ender");

    std::printf("status end selftest: %d passed, %d failed\n", counts.passed, counts.failed);
    return counts.failed ? 1 : 0;
}
