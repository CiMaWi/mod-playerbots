/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_GOTORULES_H
#define PLAYERBOTS_GOTORULES_H

// How a status walks to a place (WT64b; PLAN 3.20 (1)-(5), INTERFACE 1), engine-free. A status calls GoTo(place,
// reach) every tick its executor runs and gets one of three answers: There (within reach: do the work), Going (a local
// piece or a trip is under way) or Failed (an end to read: its outcome and cause word). Five steps, in this order:
//   1. within reach: There;
//   2. a live refusal of this place: Failed with its cause, no path query, no request;
//   3. an end of this place's trip waits unread: There (arrived) or Failed, read once. An arrived end counts only while
//      the bot is still where the trip left it (ArrivalHolds); once it has left, the end says nothing and is dropped;
//   4. the place is on the bot's map within the local range and the mesh carries the path to it: order it, Going;
//   5. else a trip to the place (farther, another map, or near but not carried): Going, and no move is ordered. While
//      an arrival holds there is no second trip: Failed NO_SECOND_TRIP.
// Each step is O(1) but one path query, asked only when the place or the bot's last move changed (State). A refusal
// is never repaired by another move: it is a typed end. Nothing here names a status kind or a place: the holder passes
// its place and reach, and the caller hands its status id to travel. tests/go-to-selftest.cpp drives every rule.
// The same judge serves the other orders of the statuses and of following (WT64g, PLAN 3.20 (8)): an approach of an
// object (step 4 at any distance, no trip: a stand point not carried is a typed end), each roam sample (RoamCarried)
// and the route follower's order on its leg (Carried).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string_view>

#include "MeshMoveRules.h"
#include "SearchBound.h"
#include "StatusEndRules.h"

namespace GoTo
{
// A local piece is at most this far (the far walk's pathFinderDis; WT.40: a tuning value, revisable)
constexpr float LOCAL_RANGE_YARDS = 70.0f;
// An approach (WT64g) is one judged order at any distance on the map: the path's own length decides (a path longer
// than the engine's point limit is not carried)
constexpr float APPROACH_RANGE_YARDS = 1000.0f;
// An approach's search and a local piece's judge take no way dearer than APPROACH_STRETCH times the straight distance,
// or APPROACH_FLOOR_YARDS where that is more (pathing PA115e): a way far round (across a lift, round a wall) is the
// travel graph's, and the search ends at the bound instead of flooding the floor. The floor is the yards a trip leaves
// or joins its route by on foot (TravelLegs::LEAVE_YARDS), so a way that walk takes is walked here too (pathing
// PA196); beyond it the bound is the core's CostBound (SearchBound.h, pathing PA158). A chase's, follow's and fight's
// search take a flat bound of their own (FIGHT_COST_BOUND_YARDS)
constexpr float APPROACH_STRETCH = Acore::CornerPath::APPROACH_STRETCH;
constexpr float APPROACH_FLOOR_YARDS = 150.0f;
inline float ApproachBound(float straightYards)
{
    return std::max(APPROACH_FLOOR_YARDS, Acore::CornerPath::CostBound(straightYards));
}
// A roam sample is carried when its path ends this close to it (WT.40: a tuning value)
constexpr float ROAM_REACH_YARDS = 5.0f;
// A roam's order goes at least this far from the bot: the ray to a sample can end at an edge beside it
constexpr float ROAM_STEP_YARDS = 1.0f;
// The follower's order beyond the local range: its carried path's end gains this much on the place (the old far walk's
// primary order)
constexpr float LEG_GAIN_YARDS = 5.0f;
// The cause word of an approach whose stand point the mesh does not carry
constexpr char const* NOT_CARRIED = "no_path";
// The cause word of a place whose trip arrived and whose last yards the mesh does not carry
constexpr char const* NO_SECOND_TRIP = "unreachable_poi";
// The follower's reached distance at a route's end (TravelLegs::GOAL_YARDS): this close, a bot is still where a trip
// arrived
constexpr float ARRIVED_YARDS = 10.0f;
// The follower ends a trip as its bot walks onto the last point, which may lie this far from the place
constexpr float ARRIVED_DRIFT_YARDS = 1.0f;

enum class Answer : std::uint8_t
{
    There,
    Going,
    Failed
};

// The step that answered, in the order they are tried
enum class Step : std::uint8_t
{
    There,
    Refused,
    EndRead,
    Local,
    Trip
};

struct Place
{
    std::uint32_t map{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};

    constexpr bool operator==(Place const& other) const
    {
        return map == other.map && x == other.x && y == other.y && z == other.z;
    }
};

// A move is carried when the mesh answers it with a path of class Carried (NORMAL or INCOMPLETE) whose end lies within
// the order's reach of the place asked for or, for a place beyond the local range (yards: how far the order goes; 0 for
// a local one), gains LEG_GAIN_YARDS on it. No path, the engine's line, a shortcut, an end far from a polygon and an
// incomplete path that ends short of the reach are not carried (PLAN 3.20 (1)). The route follower's order on its leg
// is this one (WT64g, site 11): anything else is refused, the leg fails, and no other move is tried
inline bool Carried(std::uint32_t pathType, float endToPlaceYards, float reach, float yards = 0.0f)
{
    if (MeshMove::Classify(pathType) != MeshMove::Class::Carried)
        return false;
    return yards <= LOCAL_RANGE_YARDS ? endToPlaceYards <= reach : endToPlaceYards + LEG_GAIN_YARDS < yards;
}

// A place order the mesh does not carry to the place itself (pathing PA129: a vendor's spawn on floor behind its
// counter, which the mesh joins to none of the bots' floor): the local piece searches the region round the place
// within the order's reach (StandRules::ForPlace, as the trip's goal walk asks it) from the bot, and a region end
// taken is the walk's, instead of a trip to the same place. Not where the region's search cannot answer better: no
// floor under the bot (no_start), the search's node limit, or no way within the bound (too long: a way far round is
// the trip's, whose goal walk asks the same region). An approach (no trip) has searched its region already
inline bool AsksPlaceRegion(bool trips, bool carried, TravelWalk::ProbeWhy why)
{
    return trips && !carried && why != TravelWalk::ProbeWhy::NoStart && why != TravelWalk::ProbeWhy::Nodes &&
           why != TravelWalk::ProbeWhy::TooLong;
}

// A roam sample (WT64g, site 15): carried as any order, its path ending within ROAM_REACH_YARDS of the sample; one that
// is not is dropped and the next drawn. No end far from a polygon and no incomplete path that ends short. stepYards:
// how far the order takes the bot; one under leastYards is dropped as well, or the turn would end where it began
inline bool RoamCarried(std::uint32_t pathType, float endToSampleYards, float stepYards, float leastYards)
{
    return stepYards >= leastYards && Carried(pathType, endToSampleYards, ROAM_REACH_YARDS);
}

// A walk off the graph's probe (TravelWalk::ProbePiece; WT64i, WT.59), the one reader of the engine's answer: the
// follower's order from the walk's start to its end, aim (Carried, TravelWalk::REACH_YARDS as the follower's), on an
// answer with points. The probe asks the order's own call (one search since pathing PA115b), so an end the follower's
// order would refuse refuses the piece before the bot sets out (WT64i round 4: a way that stops more than REACH_YARDS
// short within the local range)
inline bool ProbeCarried(TravelWalk::ProbeAnswer const& answer, TravelWalk::ProbePoint const& start,
                         TravelWalk::ProbePoint const& aim)
{
    return answer.result && !answer.points.empty() &&
           Carried(answer.type, TravelWalk::Distance(answer.points.back(), aim), TravelWalk::REACH_YARDS,
                   TravelWalk::Distance(start, aim));
}

// A walk a bounded search measured (pathing PA.26 item 2: a route's direct walk, a trip's leave and join): the walked
// yards of the answer's way where it reaches the aim (carried to within TravelWalk::REACH_YARDS of it, at any length),
// none where it does not: no way, a way that stops short, or none within the search's cost limit (TooLong)
inline std::optional<float> WalkWithin(TravelWalk::StepAnswer const& answer, TravelWalk::ProbePoint const& aim)
{
    if (!answer.result || answer.points.size() < 2 || answer.why == TravelWalk::ProbeWhy::TooLong ||
        !Carried(answer.type, TravelWalk::Distance(answer.points.back(), aim), TravelWalk::REACH_YARDS))
        return std::nullopt;

    float yards = 0.0f;
    for (std::size_t index = 1; index < answer.points.size(); ++index)
        yards += TravelWalk::Distance(answer.points[index - 1], answer.points[index]);
    return yards;
}

// An approach's stand point (WT64g; pathing PA47: the stand rule's, StandRules.h): asked once per object and reach,
// since a point asked each tick would make each tick a new place and ask the mesh each tick. Asked again for another
// object, another reach, or an object that moved beyond the reach of where the point was asked
inline bool RepickStand(bool sameObject, float pickedReach, float reach, float objectMovedYards)
{
    return !sameObject || pickedReach != reach || objectMovedYards > reach;
}

// An approach whose region search found no way while the status's own trip is under way to the target (pathing PA188:
// an object behind a static portal, before the bot has crossed it) answers Going, and asks its search again when that
// trip is over; the search's answer then stands. Under way: held by this status, the bot not yet at its end. To the
// target: it ends within LOCAL_RANGE_YARDS of it across the floor (a portal's far side holds several floors)
inline bool AwaitsTrip(bool heldByStatus, bool sameMap, float botToEndYards, float endToTargetYards)
{
    return heldByStatus && sameMap && botToEndYards > ARRIVED_YARDS + ARRIVED_DRIFT_YARDS &&
           endToTargetYards <= LOCAL_RANGE_YARDS;
}

// A status's trip to a quest giver ends as arrived once the bot itself is by the giver, not merely in sight of it
// (pathing PA199c, G544: a giver 76 yd below a walking bot ended its trip from the wrong floor)
inline bool ArrivedAtGiver(bool tripEndsOnGiver, float botToGiverYards)
{
    return tripEndsOnGiver && botToGiverYards <= ARRIVED_YARDS;
}

// The bound an approach's judge takes (pathing PA199c, G538, PB13j): the region search's rule, ApproachBound of the
// straight line to the target, for the farther of the search's place and the bot's now. So a shorter line to the end
// found, or to the target along a way round, does not refuse the way found, and a bot taken farther off keeps a way
// back. Without a search (searchBound 0): the line judged
inline float JudgeBound(float searchBound, float targetYards, float straightYards)
{
    return searchBound > 0.0f ? std::max(searchBound, ApproachBound(targetYards)) : ApproachBound(straightYards);
}

// Whether a failed end writes its marks (WT64i): the Stuck row and the place refused for a while (step 2). A quiet
// order (an errand's sight step: a step toward an object out of sight, whose failure its caller passes over) writes
// none of its own marks; a trip that it takes marks as any trip
inline bool MarksFailure(bool quiet) { return !quiet; }

// Pathing PA199e: a spawn on the list of unreached spawns (UnreachedSpawns::CauseOf: PA199d's cause word) whose unit
// stands within LISTED_SPAWN_YARDS of its spawn point is refused before the approach's search, with unreachable_poi
// (INTERFACE 5: its place entry then refuses the object for a while); one that wandered off its point, onto floor a
// bot may reach, is searched as any other
constexpr float LISTED_SPAWN_YARDS = 5.0f;
constexpr char const* LISTED_WORD = "unreachable_poi";

inline char const* ListedRefusal(std::string_view cause, float yardsFromSpawn)
{
    return !cause.empty() && yardsFromSpawn <= LISTED_SPAWN_YARDS ? LISTED_WORD : nullptr;
}

// The approach's answer before its search (pathing PA199c, PA199e), in this order: a live entry of the record of
// failed attempts (its word, no row of its own), then the list at the spawn point (listed: its rows and entry are
// written); no word: the search runs
struct BeforeSearch
{
    char const* word{nullptr};
    bool listed{false};
};

inline BeforeSearch RefusedBeforeSearch(std::string_view recorded, std::string_view listedCause, float yardsFromSpawn)
{
    if (!recorded.empty())
        return {recorded.data(), false};
    if (char const* const word = ListedRefusal(listedCause, yardsFromSpawn))
        return {word, true};
    return {};
}

// A local piece's give-up (its record's stall or no way, WalkRules.h; WT64i round 5):
// giveUp() -> its word is the mover's give-up (its Stuck
// row with the classified cause, the avoid, the off-mesh recovery); a quiet order skips it and ends with no word of its
// own, so its failure marks nothing, as any of its failed ends (MarksFailure)
template <class GiveUp>
char const* GiveUpWord(bool quiet, GiveUp const& giveUp)
{
    return MarksFailure(quiet) ? giveUp() : nullptr;
}

// The outcome of an end's cause word (INTERFACE 1), one table for every holder. A trip's word comes as its abort
// source ("abort:no_route") or bare; a local move's as its Stuck word (WorldTravel::StuckCauseWord); a holder's own end
// as its outcome's word (StatusEnd::Word)
struct CauseRow
{
    std::string_view word;
    StatusEnd::Outcome outcome;
};

inline constexpr CauseRow CAUSES[] = {
    {"arrived", StatusEnd::Outcome::Arrived},
    {"finished", StatusEnd::Outcome::Finished},
    {"deadline", StatusEnd::Outcome::TimedOut},
    {"timeout", StatusEnd::Outcome::TimedOut},
    {"stalled", StatusEnd::Outcome::Stuck},
    {"stuck", StatusEnd::Outcome::Stuck},
    {"no_progress", StatusEnd::Outcome::Stuck},
    {"door_or_elevator", StatusEnd::Outcome::Stuck},
    {"off_mesh", StatusEnd::Outcome::Stuck},
    {"stuck_aboard", StatusEnd::Outcome::Stuck},
    {"on_transport", StatusEnd::Outcome::Stuck},
    {"fell_or_swimming", StatusEnd::Outcome::Stuck},
    {"other", StatusEnd::Outcome::Stuck},  // a local give-up with no named cause: the walk's stuck end, as today
    {"abandoned", StatusEnd::Outcome::Abandoned},
    {"no_path", StatusEnd::Outcome::Abandoned},
    {"no_walk", StatusEnd::Outcome::Abandoned},
    // a trip whose bot was teleported away, out of replans (PA115e); a follow trip whose master moved away
    // (FollowFar::Reask, pathing PA170) uses the word too and names its own outcome (Interrupted)
    {"moved", StatusEnd::Outcome::Abandoned},
    {"gather_no_walk", StatusEnd::Outcome::Abandoned},  // a walk a gather stop's entry refuses (professions WPC9)
    {"no_route", StatusEnd::Outcome::Abandoned},
    {"no_start", StatusEnd::Outcome::Abandoned},  // a trip asked where no route starts (pathing PA160)
    {"shut_in", StatusEnd::Outcome::Abandoned},   // a trip asked where every way out is refused (planner-8 PQ14)
    {"unreachable_poi", StatusEnd::Outcome::Abandoned},
    {"dive_blocked", StatusEnd::Outcome::Abandoned},  // a place under water no way leads to (water-movement WM8b)
    {"dive_deep", StatusEnd::Outcome::Abandoned},     // or none that one breath allows
    {"no_water", StatusEnd::Outcome::Abandoned},      // or in water without boxes
    {"no_answer", StatusEnd::Outcome::Abandoned},
    {"no_service", StatusEnd::Outcome::Abandoned},
    {"death", StatusEnd::Outcome::Abandoned},
    {"trip_deaths", StatusEnd::Outcome::Abandoned},  // a goal whose trip ended on its third death
    {"portal", StatusEnd::Outcome::Abandoned},
    {"no_arrival", StatusEnd::Outcome::Abandoned},      // a portal leg that did not put the bot at its arrival (PA164)
    {"way_blocked", StatusEnd::Outcome::Danger},        // awareness AS18c: no way round a creature, out of replans
    {"portal_refused", StatusEnd::Outcome::Abandoned},  // dungeons-4 WJ16b: an instance's door refused the bot
    {"taxi", StatusEnd::Outcome::Abandoned},
    {"fare", StatusEnd::Outcome::Abandoned},
    {"landing", StatusEnd::Outcome::Abandoned},
    {"hearth", StatusEnd::Outcome::Abandoned},
    {"teleport", StatusEnd::Outcome::Abandoned},  // a class teleport leg (PA117g)
    {"takeoff", StatusEnd::Outcome::Abandoned},
    {"transport_lost", StatusEnd::Outcome::Abandoned},
    {"no_exit", StatusEnd::Outcome::Abandoned},
    {"no_crossing", StatusEnd::Outcome::Abandoned},
    {"crossing_failed", StatusEnd::Outcome::Abandoned},
    {"wrong_map", StatusEnd::Outcome::Abandoned},
    {"not_bound", StatusEnd::Outcome::Abandoned},
    {"unsupported", StatusEnd::Outcome::Abandoned},  // a leg type the follower does not run (none since WT19)
    {"interrupted", StatusEnd::Outcome::Interrupted},
    {"held", StatusEnd::Outcome::Interrupted},
    {"reset", StatusEnd::Outcome::Interrupted},    // TripHold::Reset
    {"status", StatusEnd::Outcome::Interrupted},   // a follow trip a status's trip replaced (RpgStatus::BeginTrip)
    {"ghost", StatusEnd::Outcome::Interrupted},    // a trip a ghost's trip replaced (RpgStatus::BeginGhostTrip)
    {"revived", StatusEnd::Outcome::Interrupted},  // a ghost's trip, at the revive (RpgStatus::GhostRevived)
    {"near", StatusEnd::Outcome::Finished},        // a follow trip dropped for a near way (FollowFar::AfterSearch)
    {"order", StatusEnd::Outcome::Ordered},
    {"stopped", StatusEnd::Outcome::Ordered},
    {"sick", StatusEnd::Outcome::Sick},
    {"danger", StatusEnd::Outcome::Danger},  // awareness: a refused way (AW37b), the leaving after a rise (AW38b)
};

constexpr std::string_view ABORT_PREFIX = "abort:";

// The prefix of a place or start the record of failed attempts refuses (pathing-2 PB18): tried before, waits
constexpr std::string_view REFUSED_PREFIX = "refused:";

// The word without a trip's "abort:" or the record's "refused:" prefix
constexpr std::string_view CauseOf(char const* word)
{
    std::string_view bare = word ? std::string_view(word) : std::string_view();
    for (std::string_view const prefix : {ABORT_PREFIX, REFUSED_PREFIX})
        if (bare.substr(0, prefix.size()) == prefix)
            bare.remove_prefix(prefix.size());
    return bare;
}

// The record's words that are no GoTo cause (an inn trip's own, FailedAttempts::CAUSES)
inline constexpr std::string_view RECORD_ONLY_WORDS[] = {"inn_failed", "inn_no_walk"};
inline constexpr std::size_t REFUSED_WORD_COUNT = std::size(CAUSES) + std::size(RECORD_ONLY_WORDS);

struct RefusedText
{
    char text[32]{};
};

// "refused:<cause>" for every word the record can hold, built at compile time: a row's word is a literal
constexpr std::array<RefusedText, REFUSED_WORD_COUNT> MakeRefusedWords()
{
    std::array<RefusedText, REFUSED_WORD_COUNT> words{};
    for (std::size_t i = 0; i < REFUSED_WORD_COUNT; ++i)
    {
        std::string_view const cause =
            i < std::size(CAUSES) ? CAUSES[i].word : RECORD_ONLY_WORDS[i - std::size(CAUSES)];
        std::size_t n = 0;
        for (char const c : REFUSED_PREFIX)
            words[i].text[n++] = c;
        for (char const c : cause)
            words[i].text[n++] = c;
    }
    return words;
}

inline constexpr std::array<RefusedText, REFUSED_WORD_COUNT> REFUSED_WORDS = MakeRefusedWords();

// The end word of an order the record refuses with that cause; a word it cannot hold comes back as it is
constexpr char const* RefusedWord(std::string_view cause)
{
    for (RefusedText const& word : REFUSED_WORDS)
        if (CauseOf(word.text) == cause)
            return word.text;
    return cause.data();
}

// The cause of a RefusedWord, any other word as it is: a quest's refused use ends "refused:<cause>" too, with causes of
// its own, and is a give-up (Pursuit::GIVE_UP_PREFIXES), which a place the record refuses is not
constexpr char const* WithoutRefusal(char const* word)
{
    if (word)
        for (RefusedText const& refused : REFUSED_WORDS)
            if (std::string_view(refused.text) == word)
                return refused.text + REFUSED_PREFIX.size();
    return word;
}

// The table's outcome of a word; none for a word the table lacks (a bug: the selftest lists every source's words)
constexpr std::optional<StatusEnd::Outcome> KnownOutcome(char const* word)
{
    std::string_view const cause = CauseOf(word);
    for (CauseRow const& row : CAUSES)
        if (row.word == cause)
            return row.outcome;
    return std::nullopt;
}

// An unknown word is a failure, not progress: Abandoned
constexpr StatusEnd::Outcome OutcomeOf(char const* word)
{
    return KnownOutcome(word).value_or(StatusEnd::Outcome::Abandoned);
}

// What the holder knows this tick, all O(1)
struct Facts
{
    Place place;
    bool sameMap{false};  // the place is on the bot's map
    float yards{0.0f};    // the bot to the place (same map only)
    float reach{0.0f};    // the holder's reach: within it the work begins
    float localRange{LOCAL_RANGE_YARDS};
    char const* refused{nullptr};  // a live entry of the record of failed attempts: its cause word (a literal)
    bool tripHeld{false};          // the holder's trip is held or asked for: the follower is its one stepper
    std::uint32_t moveStamp{0};    // the caller's stamp of the bot's last move: it changes when the bot's motion is no
                                   // longer the local order GoTo gave (another action moved it, the motion ended)
    bool tripAllowed{true};        // false: an approach (WT64g), whose place not carried is Failed NOT_CARRIED, no trip
    // A live entry that refuses only a start asking a route where the bot stands (no_start, pathing PA160): the trip's
    // ask fails with its cause word; what the local mesh carries goes on
    char const* routeRefused{nullptr};
};

// The holder's GoTo memory: in its status data, fresh with each status
struct State
{
    Place tripPlace;        // the place the last trip was asked for
    bool tripAsked{false};  // its end is still to be read
    Place judgedPlace;      // the judge's last answer, for this place and this move stamp
    std::uint32_t judgedMove{0};
    bool judged{false};
    bool carried{false};
    bool arrived{false};    // a trip to tripPlace arrived and the bot has not left
    float leftYards{0.0f};  // where that trip left it: the yards to the place
};

struct Decision
{
    Step step{Step::There};
    Answer answer{Answer::There};
    StatusEnd::Outcome outcome{StatusEnd::Outcome::Arrived};  // Failed: the holder's end
    char const* word{nullptr};                                // Failed: the cause word (a literal); EndRead: the end's
    bool orderLocal{false};  // order the local piece now (a fresh judgement); else the ordered move goes on
    bool askTrip{false};     // ask travel for a trip to the place, with the holder's status as its goal word
    bool pathAsked{false};   // the judge ran this tick
};

// The bot has not left where a trip to the place arrived: on the place's map, within the holder's reach, ARRIVED_YARDS
// or the distance the trip left it at (an arrival off a vessel can be farther; judged by the place alone, such a bot
// would be sent on one trip after another)
inline bool ArrivalHolds(Facts const& facts, float leftYards)
{
    return facts.sameMap && facts.yards <= std::max({facts.reach, ARRIVED_YARDS, leftYards + ARRIVED_DRIFT_YARDS});
}

// One tick of GoTo. takeEnd() -> std::optional<StatusEnd::TripEnd>: the holder's unread trip end, once
// (TripHold::TakeEnd); judge() -> bool: the mesh carries the local piece (a path query and Carried). Each is called at
// most once, and only by the step that needs it
template <class TakeEnd, class Judge>
Decision Decide(Facts const& facts, State& state, TakeEnd&& takeEnd, Judge&& judge)
{
    Decision decision;
    if (!(facts.place == state.tripPlace))
    {
        state.tripAsked = false;  // another place: the old trip's end is not this place's
        state.arrived = false;
    }
    if (facts.sameMap && facts.yards <= facts.reach)
    {
        state.tripAsked = false;
        state.arrived = false;
        return decision;
    }
    state.arrived = state.arrived && ArrivalHolds(facts, state.leftYards);
    if (facts.refused)
    {
        decision.step = Step::Refused;
        decision.answer = Answer::Failed;
        decision.outcome = OutcomeOf(facts.refused);
        decision.word = facts.refused;
        return decision;
    }
    if (state.tripAsked && !facts.tripHeld)
    {
        if (std::optional<StatusEnd::TripEnd> const end = takeEnd())
        {
            state.tripAsked = false;
            bool const arrived = end->outcome == StatusEnd::Outcome::Arrived;
            // An arrival read after the bot has left is no answer for where it stands now: the walk goes on below
            if (!arrived || ArrivalHolds(facts, end->yards))
            {
                state.arrived = arrived;
                state.leftYards = end->yards;
                decision.step = Step::EndRead;
                decision.word = end->word;
                decision.outcome = end->outcome;
                decision.answer = arrived ? Answer::There : Answer::Failed;
                return decision;
            }
        }
    }
    decision.answer = Answer::Going;
    if (facts.tripHeld)
    {
        decision.step = Step::Trip;  // one stepper: the follower walks the held trip
        return decision;
    }
    if (facts.sameMap && facts.yards <= facts.localRange)
    {
        bool const fresh = !state.judged || !(state.judgedPlace == facts.place) || state.judgedMove != facts.moveStamp;
        if (fresh)
        {
            state.carried = judge();
            state.judged = true;
            state.judgedPlace = facts.place;
            state.judgedMove = facts.moveStamp;
            decision.pathAsked = true;
        }
        if (state.carried)
        {
            decision.step = Step::Local;
            decision.orderLocal = fresh;
            return decision;
        }
    }
    if (!facts.tripAllowed)
    {
        // An approach asks no trip (PLAN 3.20 (8)): the last yards to an object the mesh does not carry are a typed end
        decision.step = Step::Local;
        decision.answer = Answer::Failed;
        decision.outcome = OutcomeOf(NOT_CARRIED);
        decision.word = NOT_CARRIED;
        return decision;
    }
    decision.step = Step::Trip;
    if (state.arrived)
    {
        // The mesh does not carry the last yards from where the trip arrived
        decision.answer = Answer::Failed;
        decision.outcome = OutcomeOf(NO_SECOND_TRIP);
        decision.word = NO_SECOND_TRIP;
        return decision;
    }
    if (facts.routeRefused)
    {
        // Step 2 for a trip (pathing PA160): where no route starts, the ask is Failed with the entry's cause and no
        // request; a walk the mesh carries within the local range, an approach and a place in reach went on above
        decision.step = Step::Refused;
        decision.answer = Answer::Failed;
        decision.outcome = OutcomeOf(facts.routeRefused);
        decision.word = facts.routeRefused;
        return decision;
    }
    decision.askTrip = true;
    state.tripAsked = true;
    state.tripPlace = facts.place;
    return decision;
}

// A trip that is asked for and that travel does not begin (another holder's trip is held) is an end with a cause
// word, at once: a wait for it would have no bound. The holder ends with the word's outcome, and that end ends the
// held trip (the status core's replacing step), so the next status begins its own
constexpr char const* BEGIN_REFUSED = "held";

// The decision of a tick that asked a trip, after the begin: begun, it stands (Going, the end still to be read);
// refused, it is Failed with BEGIN_REFUSED, asks no trip, orders no move and leaves no end to read
inline Decision AfterBegin(Decision decision, State& state, bool begun)
{
    if (begun || !decision.askTrip)
        return decision;
    state.tripAsked = false;
    decision.answer = Answer::Failed;
    decision.outcome = OutcomeOf(BEGIN_REFUSED);
    decision.word = BEGIN_REFUSED;
    decision.askTrip = false;
    return decision;
}
}  // namespace GoTo

#endif
