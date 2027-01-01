/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WALKCHOICERULES_H
#define _PLAYERBOT_WALKCHOICERULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#include "WayRoundRules.h"

// What a walking bot does about the creatures on its way: go round, fight one, wait and watch, run past or give up
// (awareness-supervised INTERFACE.md §2). One question about the whole situation. The caller judges the creatures,
// asks the ground and moves the bot.
namespace WalkChoiceRules
{
constexpr std::uint32_t WATCH_MS = 500;  // between two looks
constexpr std::uint32_t WAIT_ALL_MS = 30000;
constexpr std::uint32_t UNIT_WAIT_MS = 10000;  // a party member in an instance waits no longer behind its leader
constexpr float WITH_UNIT_YARDS = 10.0f;       // this near to its leader it is with it
constexpr float WAIT_PLACE_YARDS = 10.0f;      // a follower this near to the last open place stands at it
constexpr float WAIT_ANEW_YARDS = 25.0f;       // all waits count anew once the least cost left fell by this
constexpr float WAIT_KEEP_YARDS = 5.0f;        // a waiting bot stands this far outside every circle; the layer keeps it
constexpr float UNIT_PLACE_YARDS = 3.0f;       // this near to the last open place before its unit a follower waits
constexpr float BESIDE_YARDS = 1.0f;  // so near a creature to fight counts as in its circle; no other is, at a fight
constexpr float NEARER_YARDS = 0.1f;  // a way that leads on by this much leads nearer to a circle
constexpr std::uint32_t PROGRESS_MS = 20000;
constexpr float PROGRESS_YARDS = 10.0f;
// So often a way round a player may turn the bot back where it came from before it stands (INTERFACE.md §9)
constexpr std::uint8_t ROUND_TURNS = 4;
// This many searches cut short in a row are no way; "none" while a way round is walked counts with them
constexpr std::uint8_t CUT_SHORT_MAX = 4;
// A run past (INTERFACE.md §4) looks at this much of the route, or at all of it when it ends before
constexpr float PAST_YARDS = 85.0f;
constexpr float PAST_BESIDE_YARDS = 3.0f;  // every other circle is this far off it, and the creature's own from its end

#ifdef WALK_CHOICE_RULES_MUTANTS
// One wrong rule each, for the selftest
enum class Mutant : std::uint8_t
{
    None,
    SearchesTwice,
    NothingStruck,
    StruckLeastRises,
    ForgottenGivenBack,
    WaitsForStayer,
    NoWaitClock,
    GivesUpCutShort,
    DropsRoundOnOneLook,
    LostForever,
    StruckForever,
    RunsBeforeWait,
    CountsOutsideTheWalk,
    AskedByTheClockOnly,
    ForgetsTheHidden,
    StruckRoundEnds,
    RouteThroughShut,
    RouteNoClock,
    RouteOpensAll,
    EntersAtTheEdge,
    NextInThePlane,
    FollowsAPlace,
    AnyUnitIsTheSame,
    UnitYardsLeftOut,
    AnewWhenGivenBack,
    EveryStirCounts,
    RouteNotAsked,
    RouteNotCut,
    CutYardsLeftOut,
    UnitWaitEnds,
    AnyWalkIsCut,
    RouteNamesTheSecond,
    PastBesideAnother,
    PastEndsInside,
    PastShortRoute,
    PastNotStruck,
    PastNoClock,
    PastLiftedByProgress,
    PastMustEnter,
    HeldNever,
    HeldThoughClosed,
    HeldWithoutClock,
    HeldToTheEdge,
    HeldThoughStruck,
    PlayerUnseen,
    PlayerClocksRun,
    PlayerNoReason,
    PlayerRoundStruck,
    PlayerTimeCounts,
    PlayerAtUnitLeftOut,
    PassHeld,
    PassNeverStraight,
    StraightWhenCutShort,
    FightsInReach,
    PastInReach,
    PastThePlayer,
    AnyCircleIsAPlayer,
    PlayerStandsAtTheRim,
    GivenBackInSight,
    RoundWithoutEnd,
    RoundShutForGood,
    RowNamesTheNearest,
    KeptThoughClosed,
    KeptIsProgress,
    KeptWithoutEnd,
    KeptThoughStruck,
    KeptAtAPlayer,
    WaitsBesideStruck,
    WayNotJudged,
    QuestionNotJudged,
    OpenRouteGivenUp,
    OpenThroughShut,
    OpenNoClock,
    OpenThoughStruck,
    OpenNotWatched,
    OpenRouteNotJudged,
    InstanceNotAsked,
    UnitWaitNotAsked
};
inline Mutant mutant = Mutant::None;
inline bool Is(Mutant one) { return mutant == one; }
inline std::uint8_t outside = 0;
#endif

enum class Answer : std::uint8_t
{
    Nothing,  // no creature is near the route, or none shuts it and no way was found: the bot walks it
    Round,
    Fight,
    Wait,
    RunPast,
    GiveUp,
    WalkOn  // a party member in an instance goes its own route after its leader, past what shuts it (awareness-9 BE.1)
};

enum class Why : std::uint8_t
{
    Clear,      // nothing: no circle near the route
    Busy,       // the bot fights or eats
    Free,       // round: the cheapest way enters no circle
    Enters,     // fight: it enters this creature's circle first
    CutShort,   // wait: the search ran out of its limits
    Moves,      // wait: this creature shuts the route and moves
    Passes,     // run past: the caller's conditions hold
    WaitedAll,  // give up: the waits of this walk are over
    StaysPut,   // give up: nothing that shuts the route moves
    UnitShut,   // wait: no way to the unit the bot follows, or it stands at the last open place before it
    Struck,     // give up: the way there is was tried without getting on
    Threat,     // round, fight, wait: a player the bot keeps away from shuts the route (INTERFACE.md §9)
    Pull,       // wait, the caller's: the plan to pull this creature is begun and not answered (§5, AV.53)
    Ground      // give up: nothing shuts the route, the ground falls short before its next point
};

// Why the bot does not run past: the first condition that fails, in this order. A give-up's row holds the number
// (world-log/decision-words.md, `no_past`)
enum class NoPast : std::uint8_t
{
    None,     // the conditions hold
    Unasked,  // an answer above holds
    Struck,   // tried here already
    Clear,    // no known circle at all
    Second,   // another circle on the route or beside it, or a player's reach over the creature
    Short,    // too little of the route is known
    Ends,     // it ends in the creature's circle or beside it
    Ground,   // the ground falls short before the route's next point
    // The caller's
    Helper,  // one of the creature's side stands near it or near the route (MayHelp)
    Health,  // the forecast leaves too little health
    Off      // the caller lets no bot run past
};

enum class Busy : std::uint8_t
{
    No,
    Fights,
    Eats
};

struct WalkIn
{
    std::uint32_t nowMs = 0;  // may wrap
    // The bot, the route's rest and the circles, each marked before: a fight with its price when the judgement takes
    // the creature, else shut. No circle: one that is busy, or the order's target
    WayRoundRules::Input way;
    std::uint32_t hidden = 0;  // bit i: the bot does not see circle i's creature now
    std::uint32_t moves = 0;   // bit i: circle i wanders or has a path, also in a pause, or cannot be judged
    Busy busy = Busy::No;
    std::uint64_t attacker = 0;
    std::uint64_t unit = 0;  // the unit a follower walks to: its walk is the unit, not way.goal. 0: none
    bool follows = false;    // the unit is a member of the bot's party, and the bot follows it
    bool instance = false;   // the bot is in a dungeon or raid
    bool unitFights = false;
    float unitYards = 0.0f;  // from the bot to the unit
    // Bit i: circle i is a player the bot keeps away from (INTERFACE.md §9). It is shut and stands before the creatures
    std::uint32_t players = 0;
    bool passes = false;  // the bot's patience with them is over: it goes past, their circles are small
};

// Lasts as long as the walk to the same end, also while no circle is near
struct WalkState
{
    bool begun = false;
    bool on = false;  // the walk source: from the first circle on the route until none is near it
    std::uint32_t lastMs = 0;
    std::uint32_t lookMs = 0;  // until the next look and the next question
    std::uint32_t askMs = 0;
    WayRoundRules::Spot goal;
    std::uint64_t unit = 0;
    // The unit's own way counts as progress (AV.31): the yards it went, in pieces of PROGRESS_YARDS or more
    WayRoundRules::Spot unitAt;  // where the last piece ended
    float unitYards = 0.0f;

    Answer answer = Answer::Nothing;
    Why why = Why::Clear;
    std::uint64_t creature = 0;
    WayRoundRules::Walk walk;
    WayRoundRules::Answer found;  // the last question's
    std::size_t ahead = 0;        // the way's next point
    std::array<std::uint64_t, WayRoundRules::CIRCLES_MAX> unseen{};
    std::size_t unseenCount = 0;
    std::uint8_t cutShort = 0;  // in a row
    bool round = false;         // the last question's answer, looks cut short aside, was a way round
    // The creatures seen on this walk that the caller still gives: out of sight they keep their circle
    std::array<std::uint64_t, WayRoundRules::CIRCLES_MAX> known{};
    std::size_t knownCount = 0;

    float leastCost = WayRoundRules::NO_WAY;
    float markCost = WayRoundRules::NO_WAY;  // the least when the progress clock began
    std::uint32_t triedMs = 0;
    float triedYards = 0.0f;     // what the bot went while that clock ran
    WayRoundRules::Spot stepAt;  // where it was at the last step
    Answer tried = Answer::Nothing;
    std::uint8_t struck = 0;  // bit: an Answer
    // The clock of the last strike: the least it compared with, and the yards the bot went
    float strikeLeast = WayRoundRules::NO_WAY;
    float strikeWalked = 0.0f;

    // Run past's own measure (AV.44): the yards of the route left
    NoPast noPast = NoPast::Unasked;          // at the last question
    float pastLeast = WayRoundRules::NO_WAY;  // the least under any run past, a flight from one among them
    float pastMark = WayRoundRules::NO_WAY;   // the yards when its clock began
    std::uint32_t pastMs = 0;

    // The route itself, walked where the search has no way: to a fight (AX.16) or open (awareness-8 BA8). It has no
    // cost: its clock measures the yards of the route left
    float routeMark = WayRoundRules::NO_WAY;  // the yards when its clock began
    std::uint32_t routeMs = 0;

    std::uint32_t waitAllMs = 0;
    float waitCost = WayRoundRules::NO_WAY;  // the least at the first of the waits that count

    bool held = false;  // at the last question a player shut the route and the bot did not pass: every clock stands
    // The ways round that player since the hold began: the least they cost where the bot last got on, how often they
    // turned it back since, and where it stood when one did. At ROUND_TURNS it waits, while a player stands at
    // `roundAt`
    float roundCost = WayRoundRules::NO_WAY;
    std::uint8_t roundTurns = 0;
    WayRoundRules::Spot roundFrom;
    WayRoundRules::Spot roundAt;
    std::uint8_t passCuts = 0;  // the searches cut short since it passes that player
};

// The answer and the numbers that decided it. The way of `round`, `fight` and `run_past`, its edges and the cost of the
// first two: WalkState::found
struct WalkOut
{
    Answer answer = Answer::Nothing;
    Why why = Why::Clear;
    std::uint64_t creature = 0;
    bool asked = false;  // a new question, not an answer that holds
    bool kept = false;   // it was cut short: way and answer are the last question's, leastEdge by its circles
    WayRoundRules::Spot aim;
    float cost = WayRoundRules::NO_WAY;
    float leastCost = WayRoundRules::NO_WAY;
    std::uint32_t triedMs = 0;
    std::uint32_t waitAllMs = 0;
    std::uint8_t cutShort = 0;
    std::uint8_t struck = 0;
    float strikeLeast = WayRoundRules::NO_WAY;
    float strikeWalked = 0.0f;
    NoPast noPast = NoPast::Unasked;
    float pastLeast = WayRoundRules::NO_WAY;
    std::uint32_t pastMs = 0;
    // The bot passes the players and gets no way past them: from now on the caller gives no circle for them, so that it
    // walks straight on, and acts on no give-up here
    bool straight = false;
};

inline char const* WordOf(Answer answer)
{
    constexpr std::array<char const*, 7> WORDS{"nothing", "round", "fight", "wait", "run_past", "give_up", "on"};
    return WORDS[static_cast<std::size_t>(answer)];
}

inline char const* WordOf(Why why)
{
    constexpr std::array<char const*, 14> WORDS{"clear",  "busy",   "free",       "enters",    "cut_short",
                                                "moves",  "passes", "waited_all", "stays_put", "unit_shut",
                                                "struck", "threat", "pull",       "ground"};
    return WORDS[static_cast<std::size_t>(why)];
}

inline char const* WordOf(NoPast refused)
{
    constexpr std::array<char const*, 11> WORDS{"none", "unasked", "struck", "clear",  "second", "short",
                                                "ends", "ground",  "helper", "health", "off"};
    return WORDS[static_cast<std::size_t>(refused)];
}

// The creature a row names: the answer's own. A give-up's: the first of `shuts` (the circles that shut the route), none
// when the ground did, else the nearest shut circle the route passes beside. Else the nearest circle that meets the
// route
inline std::uint64_t RowCreature(WalkOut const& out, WayRoundRules::Input const& in, std::uint32_t shuts)
{
    if (out.creature || out.why == Why::Ground)
        return out.creature;
    bool gaveUp = out.answer == Answer::GiveUp;
#ifdef WALK_CHOICE_RULES_MUTANTS
    gaveUp = gaveUp && !Is(Mutant::RowNamesTheNearest);
#endif
    std::size_t const count = std::min(in.circleCount, WayRoundRules::CIRCLES_MAX);
    if (gaveUp)
        for (std::size_t c = 0; c < count; ++c)
            if (shuts >> c & 1u)
                return in.circles[c].id;
    auto const nearest = [&](float margin, bool shutOnly)
    {
        std::uint64_t named = 0;
        float least = 0.0f;
        for (std::size_t c = 0; c < count; ++c)
        {
            float const yards = WayRoundRules::EdgeAt(in.circles[c], in.bot, 0.0f);
            if ((shutOnly && in.circles[c].entry != WayRoundRules::Entry::Shut) || (named && yards >= least) ||
                !WayRoundRules::Meets(in, margin, in.numbers.sightYards, 1u << c))
                continue;
            named = in.circles[c].id;
            least = yards;
        }
        return named;
    };
    if (gaveUp)
        if (std::uint64_t const beside = nearest(BESIDE_YARDS, true))
            return beside;
    return nearest(WayRoundRules::MEET_YARDS, false);
}

constexpr std::uint8_t Bit(Answer answer) { return static_cast<std::uint8_t>(1u << static_cast<unsigned>(answer)); }

// The first point of a way that is still ahead of the bot
inline std::size_t NextOn(WayRoundRules::Way const& way, WayRoundRules::Spot const& bot)
{
    std::size_t next = way.count ? way.count - 1 : 0;
    float least = WayRoundRules::NO_WAY;
    for (std::size_t i = 0; i + 1 < way.count; ++i)
    {
        WayRoundRules::Spot const& a = way.points[i];
        WayRoundRules::Spot const& b = way.points[i + 1];
        WayRoundRules::Spot const at = WayRoundRules::Between(a, b, WayRoundRules::ShareNearest(a, b, bot));
        float off = WayRoundRules::Apart(at, bot);
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::NextInThePlane))
            off = WayRoundRules::Yards(at, bot);
#endif
        if (off < least)
        {
            least = off;
            next = i + 1;
        }
    }
    while (next + 1 < way.count && WayRoundRules::Yards(way.points[next], bot) < WayRoundRules::SAME_PLACE_YARDS)
        ++next;
    return next;
}

// Where a creature's height counts for the layer while the walk source holds the bot (INTERFACE.md §3, 2b): the bot's
// place and, when it walks, the rest of its way. As many as fit in `out`; returns their number
inline std::size_t PlacesAhead(WalkState const& state, WayRoundRules::Spot const& bot,
                               std::span<WayRoundRules::Spot> out)
{
    if (out.empty())
        return 0;
    std::size_t count = 0;
    out[count++] = bot;
    if (state.answer == Answer::Round || state.answer == Answer::Fight || state.answer == Answer::RunPast)
        for (std::size_t i = state.ahead; i < state.found.way.count && count < out.size(); ++i)
            out[count++] = state.found.way.points[i];
    return count;
}

// Whether a walk to `goal`, or after `unit`, is the one the state is of
inline bool SameWalk(WalkState const& state, WayRoundRules::Spot const& goal, std::uint64_t unit)
{
#ifdef WALK_CHOICE_RULES_MUTANTS
    if (Is(Mutant::FollowsAPlace))
        unit = 0;
    else if (Is(Mutant::AnyUnitIsTheSame) && unit)
        return true;
    if (!Is(Mutant::FollowsAPlace))
#endif
        if (unit || state.unit)
            return unit == state.unit;
    return WayRoundRules::Yards(state.goal, goal) <= WayRoundRules::SAME_GOAL_YARDS;
}

// The walk of a party member after its leader in an instance
inline bool AfterUnit(WalkIn const& in)
{
    bool instance = in.instance;
#ifdef WALK_CHOICE_RULES_MUTANTS
    instance = instance || Is(Mutant::InstanceNotAsked);
#endif
    return in.unit && in.follows && instance;
}

// It walks on until it is with its leader, whatever shuts its route: nothing is asked meanwhile
inline bool GoesOn(WalkState const& state, WalkIn const& in)
{
    return state.answer == Answer::WalkOn && state.unit == in.unit && AfterUnit(in) && in.unitYards > WITH_UNIT_YARDS;
}

// The follow is over, by a fight too
inline void EndOn(WalkState& state)
{
    if (state.answer != Answer::WalkOn)
        return;
    state.answer = Answer::Nothing;
    state.why = Why::Clear;
    state.creature = 0;
    state.waitAllMs = state.lookMs = state.askMs = 0;
    state.cutShort = 0;
}

struct Entered
{
    bool shut = false;
    std::uint64_t fight = 0;  // the first
};

// The circles that the way enters from the bot on. One the bot stands in is left, not entered, save the creature it
// goes to fight. A creature to fight counts from BESIDE_YARDS on (AV.28), as the search prices it: the layer keeps that
// far off, so a bot told to go round past a nearer one would stand. A bot already that near enters where the way leads
// nearer. passes: the creature the bot runs past, whose circle does not count; then only the next PAST_YARDS do
inline Entered EnteredBy(WayRoundRules::Input const& in, WayRoundRules::Way const& way, std::size_t ahead,
                         std::uint64_t fights, std::uint64_t passes = 0)
{
    using WayRoundRules::Entry;

    std::uint32_t among = 0;
    std::array<float, WayRoundRules::CIRCLES_MAX> within{};
    for (std::size_t c = 0; c < in.circleCount; ++c)
    {
        WayRoundRules::Circle const& circle = in.circles[c];
        float const here = WayRoundRules::EdgeAt(circle, in.bot, 0.0f);
        bool const stands = here < 0.0f;
        if (circle.entry == Entry::Fight)
            within[c] = std::max(0.0f, std::min(BESIDE_YARDS, here - NEARER_YARDS));
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::EntersAtTheEdge))
            within[c] = 0.0f;
#endif
        if (circle.entry != Entry::Unseen && (!passes || circle.id != passes) && WayRoundRules::InSight(in, circle) &&
            (!stands || (circle.entry == Entry::Fight && circle.id == fights)))
            among |= 1u << c;
    }
    Entered entered;
    WayRoundRules::Spot from = in.bot;
    float yards = 0.0f;
    for (std::size_t i = std::max<std::size_t>(ahead, 1); among && i < way.count; ++i)
    {
        float const length = WayRoundRules::Yards(from, way.points[i]);
        int const steps = std::max(1, static_cast<int>(std::ceil(length)));
        for (int k = 0; k <= steps; ++k)
        {
            float const share = static_cast<float>(k) / static_cast<float>(steps);
            WayRoundRules::Spot const spot = WayRoundRules::Between(from, way.points[i], share);
            float const along = yards + length * share;
            if (passes && along > PAST_YARDS)
                return entered;
            for (std::size_t c = 0; c < in.circleCount; ++c)
            {
                WayRoundRules::Circle const& circle = in.circles[c];
                if (!(among >> c & 1u) || WayRoundRules::EdgeAt(circle, spot, along / in.speed) >= within[c])
                    continue;
                if (circle.entry == Entry::Shut)
                {
                    entered.shut = true;
                    return entered;
                }
                if (!entered.fight && along < in.numbers.sightYards)
                    entered.fight = circle.id;
            }
        }
        yards += length;
        from = way.points[i];
    }
    return entered;
}

// Room for what the bot and a creature go while the marks hold
constexpr float JUDGED_SLACK_YARDS = 3.0f;
constexpr std::uint32_t EVERY_CIRCLE = 0xFFFFFFFFu;

// Whether the circle may come within `margin` of the first `within` yards of a way that leads from `from` to
// points[next] and on: no where it does not, for one that stands without looking at each yard
inline bool MayMeet(WayRoundRules::Input const& in, WayRoundRules::Circle const& circle, WayRoundRules::Spot from,
                    std::span<WayRoundRules::Spot const> points, std::size_t next, float within, float margin)
{
    constexpr float ROUNDING_YARDS = 0.01f;
    float const band = circle.bandYards + WayRoundRules::BAND_MARGIN_YARDS + ROUNDING_YARDS;
    float yards = 0.0f;
    for (std::size_t i = next; i < points.size() && yards < within; ++i)
    {
        float const length = WayRoundRules::Yards(from, points[i]);
        WayRoundRules::Spot const to =
            yards + length > within ? WayRoundRules::Between(from, points[i], (within - yards) / length) : points[i];
        if (!circle.aheadCount)
        {
            bool const inBand =
                std::min(from.z, to.z) <= circle.at.z + band && std::max(from.z, to.z) >= circle.at.z - band;
            WayRoundRules::Spot const nearest =
                WayRoundRules::Between(from, to, WayRoundRules::ShareNearest(from, to, circle.at));
            if (inBand && WayRoundRules::Yards(nearest, circle.at) - circle.radius < margin + ROUNDING_YARDS)
                return true;
        }
        else
        {
            // As Meets and EnteredBy step over the whole piece
            int const steps = std::max(1, static_cast<int>(std::ceil(length)));
            for (int k = 0; k <= steps; ++k)
            {
                float const share = static_cast<float>(k) / static_cast<float>(steps);
                float const along = yards + length * share;
                if (along <= within && WayRoundRules::EdgeAt(circle, WayRoundRules::Between(from, points[i], share),
                                                             along / in.speed) < margin)
                    return true;
            }
        }
        yards += length;
        from = points[i];
    }
    return false;
}

// Bit i: the judgement on circle i is read by the coming step, or may be by a later one while the marks hold, `leftMs`
// from now: on the route, where a pull is asked about, and on all of it where the bot walks it open, on the way that is
// walked, or all of them for a question whose time comes. The question a look brings forward has the rest judged first
// (Asks::JudgeAll)
inline std::uint32_t Reads(WalkState const& state, WalkIn const& in, std::uint32_t leftMs)
{
    if (!state.begun || !SameWalk(state, in.way.goal, in.unit))
        return EVERY_CIRCLE;
    std::uint32_t const passed = in.nowMs - state.lastMs;
    auto const comes = [&](std::uint32_t clockMs) { return clockMs <= passed || clockMs - passed < leftMs; };
    // While the walk source is off, the marks are dropped after the step
    if (!state.on ? state.lookMs <= passed
                  : comes(state.askMs) || (state.held && in.passes) || state.answer == Answer::GiveUp)
        return EVERY_CIRCLE;
    float const slack = state.on ? JUDGED_SLACK_YARDS : 0.0f;
    std::uint64_t const fights = state.answer == Answer::Fight ? state.creature : 0;
    std::uint64_t const passes = state.answer == Answer::RunPast ? state.creature : 0;
    bool walks = state.on && comes(state.lookMs) && (state.answer == Answer::Round || fights || passes);
#ifdef WALK_CHOICE_RULES_MUTANTS
    walks = walks && !Is(Mutant::WayNotJudged);
#endif
    WayRoundRules::Way const& way = state.found.way;
    std::size_t const ahead = walks ? std::max<std::size_t>({state.ahead, NextOn(way, in.way.bot), 1}) : 0;
    std::span const route(in.way.route, in.way.routeCount);
    bool open = state.on && state.answer == Answer::Nothing;
#ifdef WALK_CHOICE_RULES_MUTANTS
    open = open && !Is(Mutant::OpenRouteNotJudged);
#endif
    float const routeYards = open ? WayRoundRules::NO_WAY : in.way.numbers.sightYards + slack;
    std::uint32_t reads = 0;
    for (std::size_t c = 0; c < in.way.circleCount; ++c)
    {
        WayRoundRules::Circle const& circle = in.way.circles[c];
        // Of those EnteredBy counts, whatever they are judged
        bool const enters = walks && circle.id != passes && WayRoundRules::InSight(in.way, circle) &&
                            WayRoundRules::EdgeAt(circle, in.way.bot, 0.0f) >= 0.0f;
        if ((fights && circle.id == fights) ||
            (!route.empty() &&
             MayMeet(in.way, circle, route[0], route, 1, routeYards, WayRoundRules::MEET_YARDS + slack)) ||
            (enters && MayMeet(in.way, circle, in.way.bot, std::span(way.points).first(way.count), ahead,
                               passes ? PAST_YARDS : WayRoundRules::NO_WAY, BESIDE_YARDS)))
            reads |= 1u << c;
    }
    return reads;
}

// Calls see(spot, yards) at each yard of the way's pieces that begin within `within`, until it says false
template <class See>
inline bool EachYard(WayRoundRules::Way const& way, float within, See&& see)
{
    float yards = 0.0f;
    for (std::size_t i = 0; i + 1 < way.count && yards < within; ++i)
    {
        float const length = WayRoundRules::Yards(way.points[i], way.points[i + 1]);
        int const steps = std::max(1, static_cast<int>(std::ceil(length)));
        for (int k = 0; k <= steps; ++k)
        {
            float const share = static_cast<float>(k) / static_cast<float>(steps);
            if (!see(WayRoundRules::Between(way.points[i], way.points[i + 1], share), yards + length * share))
                return false;
        }
        yards += length;
    }
    return true;
}

inline float LengthOf(WayRoundRules::Spot const* points, std::size_t count)
{
    float yards = 0.0f;
    for (std::size_t i = 0; i + 1 < count; ++i)
        yards += WayRoundRules::Yards(points[i], points[i + 1]);
    return yards;
}

// The way's first yards, the whole way when it is shorter
inline WayRoundRules::Way FirstYards(WayRoundRules::Way const& way, float yards)
{
    WayRoundRules::Way first;
    for (std::size_t i = 0; i < way.count; ++i)
    {
        float const length = i ? WayRoundRules::Yards(way.points[i - 1], way.points[i]) : 0.0f;
        if (length > yards)
        {
            first.points[first.count++] = WayRoundRules::Between(way.points[i - 1], way.points[i], yards / length);
            break;
        }
        yards -= length;
        first.points[first.count++] = way.points[i];
    }
    return first;
}

// How near the way comes to a place. The nearest pass of a creature is what it runs to catch the bot
inline float YardsTo(WayRoundRules::Way const& way, WayRoundRules::Spot const& at)
{
    float least = way.count ? WayRoundRules::Yards(way.points[0], at) : WayRoundRules::NO_WAY;
    for (std::size_t i = 0; i + 1 < way.count; ++i)
    {
        WayRoundRules::Spot const& a = way.points[i];
        WayRoundRules::Spot const& b = way.points[i + 1];
        least = std::min(least,
                         WayRoundRules::Yards(WayRoundRules::Between(a, b, WayRoundRules::ShareNearest(a, b, at)), at));
    }
    return least;
}

// A player's circle moves on at the player's present velocity, for as long as the bot needs for the rest of its route
// and at least for its sight. Were it to stand before, one that walks ahead would shut the route behind the sight
inline void MovesOn(WayRoundRules::Circle& circle, float yardsX, float yardsY, WayRoundRules::Input const& in)
{
    circle.aheadCount = 0;
    if (yardsX == 0.0f && yardsY == 0.0f)
        return;
    float yards = in.routeCount
                      ? LengthOf(in.route, in.routeCount) + WayRoundRules::Yards(in.route[in.routeCount - 1], in.goal)
                      : WayRoundRules::Yards(in.bot, in.goal);
#ifdef WALK_CHOICE_RULES_MUTANTS
    if (Is(Mutant::PlayerStandsAtTheRim))
        yards = 0.0f;
#endif
    float const seconds = std::max(yards, in.numbers.sightYards) / in.speed;
    circle.aheadCount = 1;
    circle.ahead[0] = {circle.at.x + yardsX * seconds, circle.at.y + yardsY * seconds, circle.at.z};
    circle.aheadSeconds[0] = seconds;
}

// Whether one of the creature's side stands where its call may bring it, now or while it runs after the bot on `way`
inline bool MayHelp(WayRoundRules::Way const& way, WayRoundRules::Spot const& creature,
                    WayRoundRules::Spot const& other, float callYards)
{
    return std::min(WayRoundRules::Yards(creature, other), YardsTo(way, other)) < callYards + PAST_BESIDE_YARDS;
}

template <class Asks>
class Stepper
{
public:
    // asks.Way(input, walk): WayRoundRules::Ask with the caller's floor and ground.
    // asks.Ground(from, to): how far the straight line goes, as the ground of Way tells it
    // asks.RunPast(creature, way): the caller's conditions for a run past it on `way`, the route's next PAST_YARDS;
    // NoPast::None when they hold
    // asks.JudgeAll(): has the circles judged that Reads left out; returns those of them that count as moving
    Stepper(WalkState& state, WalkIn const& in, Asks& asks) : _s(state), _given(in), _in(in.way), _asks(asks)
    {
        _in.players = in.players;
    }

    WalkOut Step()
    {
        Clocks();
        Remember();
        if (_given.busy != Busy::No)
        {
            // It noticed the bot, or another did: one spot sees one run past
            if (_given.busy == Busy::Fights && _s.answer == Answer::RunPast)
#ifdef WALK_CHOICE_RULES_MUTANTS
                if (!Is(Mutant::PastNotStruck))
#endif
                    _s.struck |= Bit(Answer::RunPast);
            if (_given.busy == Busy::Fights)
                EndOn(_s);
            // The answer is over once the bot is free again
            _s.lookMs = _s.askMs = 0;
            WalkOut out = Out();
            out.answer = _given.busy == Busy::Fights ? Answer::Fight : Answer::Nothing;
            out.why = Why::Busy;
            out.creature = _given.busy == Busy::Fights ? _given.attacker : 0;
            out.aim = _in.bot;
            return out;
        }
        if (GoesOn(_s, _given))
            return Out();
        bool const look = !_s.lookMs;
        if (look || (_s.on && !_s.askMs))
        {
            Mark();
            if (look)
                Look();
            if (_s.on && !_s.askMs)
            {
                if (Held())
#ifdef WALK_CHOICE_RULES_MUTANTS
                    if (!Is(Mutant::HeldWithoutClock))
#endif
                        PastGoes(RouteLeft());  // no question keeps its clock here; it may strike
                if (Held())
                    _s.askMs = WATCH_MS;
                else
                {
                    JudgeAll();
                    Ask();
                }
            }
        }
        return Out();
    }

private:
    static bool Found(WayRoundRules::Answer const& answer)
    {
        return answer.result == WayRoundRules::Result::Clear || answer.result == WayRoundRules::Result::Round;
    }

    bool Walks() const
    {
        return _s.answer == Answer::Round || _s.answer == Answer::Fight || _s.answer == Answer::RunPast;
    }

    std::uint64_t Fights() const { return _s.answer == Answer::Fight ? _s.creature : 0; }

    std::uint64_t Passes() const { return _s.answer == Answer::RunPast ? _s.creature : 0; }

    // It fights on the route itself, where the search has no way
    bool FightsWithoutWay() const { return _s.answer == Answer::Fight && !Found(_s.found); }

    // The search has no way, and nothing shuts the route: the source stays on and asks on
    bool WalksOpenRoute() const { return _s.on && _s.answer == Answer::Nothing; }

    void Clocks()
    {
        if (_s.begun && !SameWalk(_s, _in.goal, _given.unit))
            _s = WalkState{};
        if (_given.unit)
            UnitGoes();
        std::uint32_t const passed = _s.begun && _given.busy == Busy::No ? _given.nowMs - _s.lastMs : 0;
        float const walked = passed ? WayRoundRules::Yards(_s.stepAt, _in.bot) : 0.0f;
        _s.begun = true;
        _s.lastMs = _given.nowMs;
        _s.stepAt = _in.bot;
        _s.goal = _in.goal;  // the place of a creature moves on with it
        _s.unit = _given.unit;
        _s.lookMs -= std::min(_s.lookMs, passed);
        _s.askMs -= std::min(_s.askMs, passed);
        if (_s.held && _given.passes)
            _s.askMs = 0;  // the patience is over
        bool held = _s.held;
#ifdef WALK_CHOICE_RULES_MUTANTS
        held = (held && !Is(Mutant::PlayerClocksRun)) || (Is(Mutant::PassHeld) && _s.why == Why::Threat);
#endif
        if (!AfterUnit(_given))
            EndOn(_s);
        if (held || _s.answer == Answer::WalkOn || (WaitsForUnit() && !AfterUnit(_given)))
            return;
        if (_s.answer == Answer::Wait)
            _s.waitAllMs += passed;
        else if (_s.answer == Answer::RunPast)
        {
            _s.pastMs += passed;
            _s.pastLeast = std::min(_s.pastLeast, RouteLeft());
        }
        else if (FightsWithoutWay() || WalksOpenRoute())
            _s.routeMs += passed;
        else
        {
            _s.triedMs += passed;
            _s.triedYards += walked;
        }
    }

    void UnitGoes()
    {
        if (!_s.begun)
            _s.unitAt = _in.goal;
        float const gone = WayRoundRules::Yards(_s.unitAt, _in.goal);
        float least = PROGRESS_YARDS;
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::UnitYardsLeftOut))
            return;
        if (Is(Mutant::EveryStirCounts))
            least = 0.0f;
#endif
        if (gone < least)
            return;
        _s.unitYards += gone;
        _s.unitAt = _in.goal;
    }

    // Which creatures it knows, never a place: one that is no longer given is forgotten
    void Remember()
    {
        _in.circleCount = std::min(_in.circleCount, WayRoundRules::CIRCLES_MAX);
        auto const before = _s.known;
        auto const end = before.begin() + static_cast<std::ptrdiff_t>(_s.knownCount);
        _s.knownCount = 0;
        for (std::size_t c = 0; c < _in.circleCount; ++c)
        {
            bool hidden = (_given.hidden & ~Players()) >> c & 1u;
#ifdef WALK_CHOICE_RULES_MUTANTS
            if (Is(Mutant::PlayerUnseen))
                hidden = _given.hidden >> c & 1u;
#endif
#ifdef WALK_CHOICE_RULES_MUTANTS
            if (hidden && Is(Mutant::ForgetsTheHidden))
            {
                _unknown |= 1u << c;
                continue;
            }
#endif
            if (hidden && std::find(before.begin(), end, _in.circles[c].id) == end)
                _unknown |= 1u << c;
            else
                _s.known[_s.knownCount++] = _in.circles[c].id;
        }
    }

    std::uint32_t Players() const
    {
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::AnyCircleIsAPlayer))
            return 0xFFFFFFFFu;
#endif
        return _given.players;
    }

    bool IsPlayer(std::size_t circle) const { return Players() >> circle & 1u; }

    // A creature here stands in a player's reach: the bot leaves it alone (INTERFACE.md §9)
    bool InReach(WayRoundRules::Spot const& at) const
    {
        for (std::size_t c = 0; c < _in.circleCount; ++c)
            if (IsPlayer(c) && WayRoundRules::EdgeAt(_in.circles[c], at, 0.0f) < 0.0f)
                return true;
        return false;
    }

    void JudgeAll()
    {
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::QuestionNotJudged))
            return;
#endif
        _judgedMoves = _asks.JudgeAll();
        _in.circles = _given.way.circles;
        Mark();
    }

    // Without `fight` every creature is shut, one in a player's reach always; one never seen is no more than its rim
    void Mark()
    {
        bool const noFights = _s.struck & Bit(Answer::Fight);
        bool bars = Players() != 0;
#ifdef WALK_CHOICE_RULES_MUTANTS
        bars = bars && !Is(Mutant::FightsInReach);
#endif
        if (!noFights && !_unknown && !bars)
            return;
        std::copy_n(_in.circles, _in.circleCount, _marked.begin());
        for (std::size_t c = 0; c < _in.circleCount; ++c)
            if (_unknown >> c & 1u)
                _marked[c].entry = WayRoundRules::Entry::Unseen;
            else if (_marked[c].entry == WayRoundRules::Entry::Fight && (noFights || (bars && InReach(_marked[c].at))))
                _marked[c].entry = WayRoundRules::Entry::Shut;
        _in.circles = _marked.data();
    }

    void Look()
    {
        _s.lookMs = WATCH_MS;
        float const sight = _in.numbers.sightYards;
        if (!_s.on)
        {
            _s.on = WayRoundRules::Meets(_in, WayRoundRules::MEET_YARDS, sight);
            _s.askMs = 0;
            return;
        }
        // Over the whole rest: far aside of it, the bot would be sent back to what it goes round (AV.51)
        float rest = WayRoundRules::NO_WAY;
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::GivenBackInSight))
            rest = sight;
#endif
        if (!WayRoundRules::Meets(_in, WayRoundRules::LEAVE_YARDS, rest, Counted()))
        {
#ifdef WALK_CHOICE_RULES_MUTANTS
            if (Is(Mutant::ForgottenGivenBack))
            {
                std::uint32_t const lastMs = _s.lastMs;
                _s = WalkState{};
                _s.begun = true;
                _s.lastMs = lastMs;
                _s.goal = _in.goal;
                _s.unit = _given.unit;
                _s.unitAt = _in.goal;
                return;
            }
            if (Is(Mutant::AnewWhenGivenBack) && _given.unit)
            {
                _s.leastCost = _s.markCost = WayRoundRules::NO_WAY;
                _s.triedMs = 0;
                _s.tried = Answer::Nothing;
                _s.struck = 0;
            }
#endif
            _s.on = false;
            if (AfterUnit(_given))
                _s.waitAllMs = 0;
            Hold(false);
            _s.walk = {};
            _s.unseenCount = 0;
            _s.answer = Answer::Nothing;
            _s.why = Why::Clear;
            _s.creature = 0;
            return;
        }
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::AskedByTheClockOnly))
            return;
#endif
        bool closed = WalksOpenRoute() ? !RouteClear() : Walks() && Closed();
#ifdef WALK_CHOICE_RULES_MUTANTS
        closed = closed && !(Is(Mutant::OpenNotWatched) && WalksOpenRoute());
#endif
        if (SeenNow() || closed)
            _s.askMs = 0;
    }

    // The circles that count (WayRoundRules::Walk::counted): in sight, or once so on this walk
    std::uint32_t Counted() const
    {
        std::uint32_t mask = 0;
        auto const end = _s.walk.counted.begin() + static_cast<std::ptrdiff_t>(_s.walk.countedCount);
        for (std::size_t c = 0; c < _in.circleCount; ++c)
            if (WayRoundRules::InSight(_in, _in.circles[c]) ||
                std::find(_s.walk.counted.begin(), end, _in.circles[c].id) != end)
                mask |= 1u << c;
        return mask;
    }

    bool SeenNow() const
    {
        auto const end = _s.unseen.begin() + static_cast<std::ptrdiff_t>(_s.unseenCount);
        for (std::size_t c = 0; c < _in.circleCount; ++c)
            if (_in.circles[c].entry != WayRoundRules::Entry::Unseen &&
                std::find(_s.unseen.begin(), end, _in.circles[c].id) != end)
                return true;
        return false;
    }

    // The way that is walked enters a shut circle, or another creature first than the answer says
    bool Closed() const
    {
        std::size_t const ahead = std::max(_s.ahead, NextOn(_s.found.way, _in.bot));
        Entered const entered = EnteredBy(_in, _s.found.way, ahead, Fights(), Passes());
        return entered.shut || entered.fight != Fights();
    }

    // Inside the circle of the creature it runs past, or within the margin the search counts as inside, the bot asks
    // nothing until it is noticed, out, or another circle comes in: a way found there is only the way out (INTERFACE.md
    // §2, AV.48)
    bool Held() const
    {
        bool struck = _s.struck & Bit(Answer::RunPast);
        float margin = WayRoundRules::CELL_MARGIN_YARDS;
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::HeldNever))
            return false;
        if (Is(Mutant::HeldThoughStruck))
            struck = false;
        if (Is(Mutant::HeldToTheEdge))
            margin = 0.0f;
#endif
        if (_s.answer != Answer::RunPast || struck)
            return false;
        bool inside = false;
        for (std::size_t c = 0; c < _in.circleCount; ++c)
        {
            WayRoundRules::Circle const& circle = _in.circles[c];
            if (circle.entry == WayRoundRules::Entry::Unseen || WayRoundRules::EdgeAt(circle, _in.bot, 0.0f) >= margin)
                continue;
            if (circle.id != _s.creature)
                return false;
            inside = true;
        }
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::HeldThoughClosed))
            return inside;
#endif
        return inside && !Closed();
    }

    void Ask()
    {
        float const left = RouteLeft();
        PastGoes(left);
        _s.noPast = NoPast::Unasked;
        float const cut = CutRoute();
        if (cut < 0.0f)
        {
            _asked = true;
            _s.found = {};
            _s.walk = {};
            _s.ahead = 0;
            _s.unseenCount = 0;
            _s.cutShort = 0;
            _s.round = false;
            _s.askMs = WayRoundRules::ASK_MS;
            Lead(false);
            if (_s.held)
                Take(Answer::Wait, Why::Threat, _leader);
            else
                WaitForUnit();
            GoStraight(false);
            return;
        }
        // Below the return: a look that asks nothing keeps the strike for the next one
        std::uint8_t strikes = RouteGoes(left);
        WayRoundRules::Answer before = _s.found;
        std::size_t const ahead = _s.ahead;
        bool const had = _s.walk.has;
        _s.found = _asks.Way(_in, _s.walk);
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::SearchesTwice) && _s.found.result == WayRoundRules::Result::Bounds)
            _s.found = _asks.Way(_in, _s.walk);
#endif
        _asked = true;
        _s.ahead = 0;
        _s.unseenCount = 0;
        for (std::size_t c = 0; c < _in.circleCount; ++c)
            if (_in.circles[c].entry == WayRoundRules::Entry::Unseen)
                _s.unseen[_s.unseenCount++] = _in.circles[c].id;

        bool const cutShort = CutShort();
        // An answer struck now is struck from the next look on: one look, one search
        Lead(Found(_s.found));
        if (Found(_s.found))
            strikes |= Progress(_s.found.cost + cut - _s.unitYards);
        if (_s.held && Found(_s.found))
            RoundGoes(_s.found.cost + cut - _s.unitYards);
        bool keeps = cutShort;
#ifdef WALK_CHOICE_RULES_MUTANTS
        keeps = keeps || (Is(Mutant::KeptWithoutEnd) && !Found(_s.found));
#endif
        _kept = keeps && KeepsWay(before, ahead);
        if (_kept)
            _s.walk.has = had;  // the next search still prefers it
        else
            Choose(cutShort);
        if (_s.why != Why::CutShort)
            _s.round = _s.answer == Answer::Round;
        if (Walks() && AfterUnit(_given))
            _s.waitAllMs = 0;
        _s.struck |= strikes;
        _s.askMs = WayRoundRules::ASK_MS;
        if (strikes || _kept || _s.why == Why::CutShort)
            _s.askMs = WATCH_MS;
        else if (_s.answer == Answer::Wait && !WaitsForUnit() && !_s.held)
            _s.askMs = std::min(_s.askMs, WAIT_ALL_MS - _s.waitAllMs);
        if ((_s.answer == Answer::Round || _s.answer == Answer::Fight) && !FightsWithoutWay())
            _s.tried = _s.answer;
        if (_s.answer == Answer::RunPast && !_s.pastMs)
            _s.pastMark = std::min(_s.pastMark, left);
        if ((FightsWithoutWay() || WalksOpenRoute()) && !_s.routeMs)
            _s.routeMark = std::min(_s.routeMark, left);
        GoStraight(strikes);
    }

    // A search cut short says nothing against the way the bot walks: it goes on along it until the next look while no
    // circle of now lies on it (AZ.13). Not before a player, who holds the walk, nor on an answer that is struck.
    // `before` and `ahead`: that way as it was before the search
    bool KeepsWay(WayRoundRules::Answer& before, std::size_t ahead)
    {
        bool keeps = _s.answer == Answer::Round || _s.answer == Answer::Fight;
        bool player = _leader || _s.why == Why::Threat;
        bool struck = _s.struck & Bit(_s.answer);
#ifdef WALK_CHOICE_RULES_MUTANTS
        player = player && !Is(Mutant::KeptAtAPlayer);
        struck = struck && !Is(Mutant::KeptThoughStruck);
#endif
        keeps = keeps && Found(before) && !player && !struck;
        if (!keeps)
            return false;
        std::swap(_s.found, before);
        _s.ahead = ahead;
        bool closed = Closed();
#ifdef WALK_CHOICE_RULES_MUTANTS
        closed = closed && !Is(Mutant::KeptThoughClosed);
        if (Is(Mutant::KeptIsProgress))
            _s.triedMs = 0;
#endif
        if (closed)
        {
            std::swap(_s.found, before);
            _s.ahead = 0;
            return false;
        }
        // By the circles of now, as the caller reads it; leastEdge stays by those of the look that found the way
        _s.found.shuts = before.shuts;
        return true;
    }

    // Who leads the walk: the first player whose circle shuts the route or, without a way, in whose circle the unit
    // stands that a follower walks to
    void Lead(bool found)
    {
        _leader = 0;
        for (std::size_t c = 0; c < _in.circleCount && !_leader; ++c)
            if (IsPlayer(c) && (_s.found.shuts >> c & 1u))
                _leader = _in.circles[c].id;
        bool atUnit = _playerAtUnit && !found;
#ifdef WALK_CHOICE_RULES_MUTANTS
        atUnit = atUnit && !Is(Mutant::PlayerAtUnitLeftOut);
#endif
        if (!_leader && atUnit)
            _leader = _atUnit;
        Hold(_leader && !_given.passes);
    }

    // While a player holds the walk its clocks stand; what the bot got on before is no measure for the way after it
    void Hold(bool holds)
    {
        bool anew = _s.held && !holds;
#ifdef WALK_CHOICE_RULES_MUTANTS
        anew = anew && !Is(Mutant::PlayerTimeCounts);
#endif
        if (anew)
        {
            _s.triedMs = 0;
            _s.triedYards = 0.0f;
        }
        if (holds && !_s.held)
        {
            _s.roundCost = WayRoundRules::NO_WAY;
            _s.roundTurns = _s.roundTurns < ROUND_TURNS ? 0 : ROUND_TURNS;
            _s.roundFrom = _in.bot;
        }
        _s.held = holds;
    }

    // Under a hold no clock runs; the ways round are measured by what a watcher sees. One that costs PROGRESS_YARDS
    // less than any before gets on; without one the bot turns back ROUND_TURNS times at most, then it waits. The
    // player's leaving its place opens them again
    void RoundGoes(float cost)
    {
        if (_s.roundTurns >= ROUND_TURNS && !StandsAt(_s.roundAt))
        {
            _s.roundCost = WayRoundRules::NO_WAY;
            _s.roundTurns = 0;
        }
        if (_s.roundTurns >= ROUND_TURNS)
            return;
        if (cost <= _s.roundCost - PROGRESS_YARDS || _s.roundCost >= WayRoundRules::NO_WAY)
        {
            _s.roundCost = cost;
            _s.roundTurns = 0;
            _s.roundFrom = _in.bot;
            return;
        }
        if (_s.found.way.count < 2 || WayRoundRules::Yards(_s.roundFrom, _in.bot) < WayRoundRules::FLOOR_STEP_YARDS)
            return;
        WayRoundRules::Spot const& next = _s.found.way.points[1];
        bool const back = !_s.found.kept && (_in.bot.x - _s.roundFrom.x) * (next.x - _in.bot.x) +
                                                    (_in.bot.y - _s.roundFrom.y) * (next.y - _in.bot.y) <
                                                0.0f;
        _s.roundFrom = _in.bot;
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::RoundWithoutEnd))
            return;
#endif
        if (!back || ++_s.roundTurns < ROUND_TURNS)
            return;
        for (std::size_t c = 0; c < _in.circleCount; ++c)
            if (_in.circles[c].id == _leader)
                _s.roundAt = _in.circles[c].at;
    }

    // Whether a player that shuts the route stands here
    bool StandsAt(WayRoundRules::Spot const& at) const
    {
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::RoundShutForGood))
            return true;
#endif
        for (std::size_t c = 0; c < _in.circleCount; ++c)
            if (IsPlayer(c) && (_s.found.shuts >> c & 1u) &&
                WayRoundRules::Yards(_in.circles[c].at, at) < PROGRESS_YARDS)
                return true;
        return false;
    }

    // The bot passes the players that shut the route, and the way past them is none or leads nowhere. A search cut
    // short says neither: it is asked again, but CUT_SHORT_MAX of them in one pass are no way
    void GoStraight(bool struck)
    {
        if (!_given.passes)
            _s.passCuts = 0;
        bool unknown = _given.passes && _leader && _s.why == Why::CutShort && ++_s.passCuts < CUT_SHORT_MAX;
#ifdef WALK_CHOICE_RULES_MUTANTS
        unknown = unknown && !Is(Mutant::StraightWhenCutShort);
#endif
        _straight = _given.passes && _leader && !unknown &&
                    (struck || _s.answer == Answer::Wait || _s.answer == Answer::GiveUp);
#ifdef WALK_CHOICE_RULES_MUTANTS
        _straight = _straight && !Is(Mutant::PassNeverStraight);
#endif
        if (!_straight)
            return;
        // The next step looks at the route without them, and what failed before them is no strike there
        _s.lookMs = _s.askMs = 0;
        _s.struck &= Bit(Answer::RunPast);
    }

    // The whole route's yards: of a follower's that is cut they count too, less those its unit went
    float RouteLeft() const
    {
        if (!_given.way.routeCount)
            return WayRoundRules::Yards(_given.way.bot, _given.way.goal) - _s.unitYards;
        return LengthOf(_given.way.route, _given.way.routeCount) +
               WayRoundRules::Yards(_given.way.route[_given.way.routeCount - 1], _given.way.goal) - _s.unitYards;
    }

    // Run past is struck when it got no 10 yd on in 20 s. The strike falls once the bot is 10 yd farther than any run
    // past brought it
    void PastGoes(float left)
    {
        float const from = _s.struck & Bit(Answer::RunPast) ? _s.pastLeast : _s.pastMark;
        if (left <= from - PROGRESS_YARDS)
        {
            _s.pastMark = left;
            _s.pastMs = 0;
            _s.struck &= static_cast<std::uint8_t>(~Bit(Answer::RunPast));
        }
        else if (_s.pastMs >= PROGRESS_MS)
#ifdef WALK_CHOICE_RULES_MUTANTS
            if (!Is(Mutant::PastNoClock))
#endif
                _s.struck |= Bit(Answer::RunPast);
    }

    // The route walked without a way, to a fight or open, is struck when it got no 10 yd on in 20 s; returns the
    // strike. It falls with the ways' (Progress), the open route's also once the bot is 10 yd on
    std::uint8_t RouteGoes(float left)
    {
        bool const goesOn = left <= _s.routeMark - PROGRESS_YARDS;
        if (!goesOn && _s.routeMs < PROGRESS_MS)
            return 0;
        _s.routeMark = std::min(_s.routeMark, left);
        _s.routeMs = 0;
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::RouteNoClock))
            return 0;
#endif
        if (goesOn)
        {
            _s.struck &= static_cast<std::uint8_t>(~Bit(Answer::Nothing));
            return 0;
        }
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::OpenNoClock) && WalksOpenRoute())
            return 0;
#endif
        return Bit(WalksOpenRoute() ? Answer::Nothing : Answer::Fight);
    }

    // This wait has no bound: no clock runs in it (AV.32), save for a party member in an instance (MayGoOn)
    bool WaitsForUnit() const { return _s.answer == Answer::Wait && _s.why == Why::UnitShut; }

    // The same while a player's circle is what the unit stands in
    bool WaitsAtUnit() const
    {
        return WaitsForUnit() || (_given.unit && _s.answer == Answer::Wait && _s.why == Why::Threat);
    }

    // A party member in an instance does not stand for a creature its leader has passed, unless the leader fights
    bool MayGoOn() const { return AfterUnit(_given) && !_given.unitFights; }

    // The searches find no end. A way round that is lost (CutShort) is no way instead: that waits
    bool FindsNoEnd() const { return _s.cutShort >= CUT_SHORT_MAX && _s.found.result == WayRoundRules::Result::Bounds; }

    // ... once it waited long enough, or the searches find no end
    bool WaitedForUnit() const
    {
        bool over = _s.waitAllMs >= UNIT_WAIT_MS || FindsNoEnd();
#ifdef WALK_CHOICE_RULES_MUTANTS
        over = over || Is(Mutant::UnitWaitNotAsked);
#endif
        return MayGoOn() && over;
    }

    void WaitForUnit()
    {
        if (WaitedForUnit())
            return Take(Answer::WalkOn, FindsNoEnd() ? Why::CutShort : Why::UnitShut, _atUnit);
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::UnitWaitEnds))
        {
            _s.waitAllMs += WaitsForUnit() ? WayRoundRules::ASK_MS : 0;
            if (_s.waitAllMs >= WAIT_ALL_MS)
                return Take(Answer::GiveUp, Why::WaitedAll, _atUnit);
        }
#endif
        Take(Answer::Wait, Why::UnitShut, _atUnit);
    }

    // Whether the unit stands where no way may end: within BESIDE_YARDS of a shut circle or of two to fight
    bool UnitShutIn()
    {
        int fights = 0;
        for (std::size_t c = 0; c < _in.circleCount; ++c)
        {
            WayRoundRules::Circle const& circle = _in.circles[c];
            if (circle.entry == WayRoundRules::Entry::Unseen ||
                WayRoundRules::EdgeAt(circle, _in.goal, 0.0f) >= BESIDE_YARDS)
                continue;
            _atUnit = circle.id;
            _playerAtUnit = IsPlayer(c);
            if (circle.entry == WayRoundRules::Entry::Shut || ++fights > 1)
                return true;
        }
        _atUnit = 0;
        _playerAtUnit = false;
        return false;
    }

    bool Open(WayRoundRules::Spot const& at) const
    {
        for (std::size_t c = 0; c < _in.circleCount; ++c)
            if (_in.circles[c].entry != WayRoundRules::Entry::Unseen &&
                WayRoundRules::EdgeAt(_in.circles[c], at, 0.0f) < WAIT_KEEP_YARDS)
                return false;
        return true;
    }

    // A follower's question ends at the last open place of its route when its unit stands where no way may end.
    // Returns the yards cut off; below 0: there is no such place, or the bot stands at it
    float CutRoute()
    {
        bool cuts = _given.unit != 0;
#ifdef WALK_CHOICE_RULES_MUTANTS
        cuts = cuts || Is(Mutant::AnyWalkIsCut);
        if (Is(Mutant::RouteNotCut))
            return 0.0f;
#endif
        if (!cuts || !UnitShutIn())
            return 0.0f;
        std::size_t const count = std::min(_in.routeCount, _route.size());
        float cut = count ? WayRoundRules::Yards(_in.route[count - 1], _in.goal) : 0.0f;
        for (std::size_t i = count; i-- > 1;)
        {
            WayRoundRules::Spot const& from = _in.route[i];
            WayRoundRules::Spot const& to = _in.route[i - 1];
            float const length = WayRoundRules::Yards(from, to);
            int const steps = std::max(1, static_cast<int>(std::ceil(length)));
            for (int k = 0; k <= steps; ++k)
            {
                float const share = static_cast<float>(k) / static_cast<float>(steps);
                WayRoundRules::Spot const at = WayRoundRules::Between(from, to, share);
                if (!Open(at))
                    continue;
                if (WayRoundRules::Apart(at, _in.bot) <= (WaitsAtUnit() ? WAIT_PLACE_YARDS : UNIT_PLACE_YARDS))
                    return -1.0f;
                std::copy_n(_in.route, i, _route.begin());
                _route[i] = at;
                _in.route = _route.data();
                _in.routeCount = i + 1;
                _in.goal = at;
                _in.final = true;
#ifdef WALK_CHOICE_RULES_MUTANTS
                if (Is(Mutant::CutYardsLeftOut))
                    return 0.0f;
#endif
                return cut + length * share;
            }
            cut += length;
        }
        return -1.0f;
    }

    // "None" while a way round is walked proves as little as a search cut short (AY.3): the old way stands
    bool CutShort()
    {
        bool const bounds = _s.found.result == WayRoundRules::Result::Bounds;
        // Before a player who shuts the route it waits anyway, with the player's reason
        bool lost = _s.round && !Found(_s.found) && !(_s.found.shuts & _in.players);
#ifdef WALK_CHOICE_RULES_MUTANTS
        lost = lost && !Is(Mutant::DropsRoundOnOneLook);
        if (Is(Mutant::LostForever) && lost)
            return true;
#endif
        bool const unsure = bounds || lost;
        _s.cutShort =
            unsure ? static_cast<std::uint8_t>(std::min(_s.cutShort + 1, int{CUT_SHORT_MAX})) : std::uint8_t{0};
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::GivesUpCutShort))
            return false;
        if (Is(Mutant::CountsOutsideTheWalk))
        {
            outside = bounds ? static_cast<std::uint8_t>(outside + 1) : std::uint8_t{0};
            return bounds && outside < CUT_SHORT_MAX;
        }
#endif
        return unsure && _s.cutShort < CUT_SHORT_MAX;
    }

    // The cost left of a way, less the yards a follower's unit went. The strikes fall when the bot got on; returns the
    // answer to strike when it did not. Run past's strike is not its own (PastGoes)
    std::uint8_t Progress(float cost)
    {
        _s.leastCost = std::min(_s.leastCost, cost);
        if (_s.markCost == WayRoundRules::NO_WAY || cost <= _s.markCost - PROGRESS_YARDS)
        {
            _s.markCost = _s.leastCost;
            _s.triedMs = 0;
            _s.triedYards = 0.0f;
#ifdef WALK_CHOICE_RULES_MUTANTS
            if (Is(Mutant::StruckForever))
                return 0;
#endif
#ifdef WALK_CHOICE_RULES_MUTANTS
            if (Is(Mutant::PastLiftedByProgress))
                _s.struck = 0;
#endif
            _s.struck &= Bit(Answer::RunPast);
            return 0;
        }
        if (_s.held || _s.triedMs < PROGRESS_MS || _s.tried == Answer::Nothing)
            return 0;
        _s.strikeLeast = _s.markCost;
        _s.strikeWalked = _s.triedYards;
        _s.markCost = _s.leastCost;
        _s.triedMs = 0;
        _s.triedYards = 0.0f;
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::NothingStruck))
            return 0;
        if (Is(Mutant::StruckLeastRises))
            _s.markCost = _s.leastCost = WayRoundRules::NO_WAY;
#endif
        return Bit(_s.tried);
    }

    // The first answer that holds
    void Choose(bool cutShort)
    {
        bool const found = Found(_s.found);
        bool held = _s.held;
#ifdef WALK_CHOICE_RULES_MUTANTS
        held = held && !Is(Mutant::PlayerNoReason);
#endif
        // The ways round a player only turned it back: it stands, whatever the search says now
        if (held && _s.roundTurns >= ROUND_TURNS)
            return Take(Answer::Wait, Why::Threat, _leader);
        if (found)
        {
            if (std::uint64_t const fight = EnteredBy(_in, _s.found.way, 1, Fights()).fight)
                return Take(Answer::Fight, _leader ? Why::Threat : Why::Enters, fight);
            // A strike from before the player came says nothing about the way round the player
            bool struck = !held && (_s.struck & Bit(Answer::Round));
#ifdef WALK_CHOICE_RULES_MUTANTS
            if (Is(Mutant::PlayerRoundStruck))
                struck = _s.struck & Bit(Answer::Round);
#endif
            if (!struck)
                return Take(Answer::Round, _leader ? Why::Threat : Why::Free, _leader);
            if (std::uint64_t const fight = RouteFight())
                return Take(Answer::Fight, _leader ? Why::Threat : Why::Enters, fight);
        }
        else if (!cutShort && !_leader)
            // Nothing else leads on: who may be fought is the judgement's alone (AX.16)
            if (std::uint64_t const fight = RouteFight())
                return Take(Answer::Fight, Why::Enters, fight);
        std::uint64_t const mover = Mover();
        if ((cutShort || mover) && !held)
            CountAnew();
        if (cutShort)
            return Take(Answer::Wait, Why::CutShort, 0);
        if (held)
            return Take(Answer::Wait, Why::Threat, _leader);
        // A way that was found and is not walked was tried in vain: only a follower still waits beside it (AZ.14)
        bool beside = found && !_given.unit;
#ifdef WALK_CHOICE_RULES_MUTANTS
        beside = beside && !Is(Mutant::WaitsBesideStruck);
#endif
        bool waits = mover && !beside && _s.waitAllMs < WAIT_ALL_MS && !WaitedForUnit();
#ifdef WALK_CHOICE_RULES_MUTANTS
        waits = waits || (mover && Is(Mutant::NoWaitClock));
        if (Is(Mutant::RunsBeforeWait))
            if (std::uint64_t const past = RoutePast())
                return Take(Answer::RunPast, Why::Passes, past);
#endif
        if (waits)
            return Take(Answer::Wait, Why::Moves, mover);
        if (std::uint64_t const past = RoutePast())
            return Take(Answer::RunPast, Why::Passes, past);
        if (_given.unit && !found)
            return WaitForUnit();
        if (!found && RouteOpen())
            return Take(Answer::Nothing, Why::Clear, 0);
        Why why = mover && !beside ? Why::WaitedAll : found ? Why::Struck : Why::StaysPut;
        if (why == Why::StaysPut && !_s.found.shuts && !GroundAhead())
            why = Why::Ground;
        // A party member behind a leader that fights waits for the end of the fight
        if (AfterUnit(_given) && !MayGoOn())
            return WaitForUnit();
        Take(MayGoOn() ? Answer::WalkOn : Answer::GiveUp, why, mover);
    }

    // Of the creatures to fight on the route, one of them `entered` by it (0: none): the one in whose circle the bot
    // stands already comes first, else the fight would be the second out of the first one's circle
    std::uint64_t FirstOnRoute(std::uint64_t entered) const
    {
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::RouteNamesTheSecond))
            return entered;
#endif
        WayRoundRules::Circle const* const end = _in.circles + _in.circleCount;
        WayRoundRules::Circle const* const next =
            std::find_if(_in.circles, end, [entered](auto const& circle) { return circle.id == entered; });
        std::uint64_t first = entered;
        float least = WayRoundRules::NO_WAY;
        for (WayRoundRules::Circle const* circle = _in.circles; circle != end; ++circle)
        {
            float const yards = WayRoundRules::Yards(circle->at, _in.bot);
            if (circle == next || circle->entry != WayRoundRules::Entry::Fight || yards >= least ||
                !WayRoundRules::InSight(_in, *circle) || WayRoundRules::EdgeAt(*circle, _in.bot, 0.0f) >= 0.0f ||
                (next != end && (WayRoundRules::EdgeAt(*next, _in.bot, 0.0f) < 0.0f ||
                                 WayRoundRules::Yards(circle->at, next->at) >= circle->radius + next->radius)))
                continue;
            least = yards;
            first = circle->id;
        }
        return first;
    }

    // No way leads on, or round is struck: the first creature to fight on the route itself, which becomes the way.
    // Another to fight beside it does not matter: the judgement counted it (AX.16), and it keeps its circle until the
    // fight begins. None when a shut circle lies on the route, or within BESIDE_YARDS of it while it is in that
    // creature's, or where the ground falls short before its next point
    std::uint64_t RouteFight()
    {
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::StruckRoundEnds))
            return 0;
#endif
        WayRoundRules::Way const way = RouteWay();
        Entered const entered = EnteredBy(_in, way, 1, Fights());
        bool shut = entered.shut;
#ifdef WALK_CHOICE_RULES_MUTANTS
        shut = shut && !Is(Mutant::RouteThroughShut);
#endif
        std::uint64_t const fight = shut ? 0 : FirstOnRoute(entered.fight);
        if (!fight)
            return 0;
        std::array<float, WayRoundRules::CIRCLES_MAX> least;
        least.fill(WayRoundRules::NO_WAY);
        bool begins = false;  // the route entered the first one's circle
        auto const open = [&](WayRoundRules::Spot const& spot, float yards)
        {
            bool inside = false;
            bool beside = false;
            bool const before = !begins;
            for (std::size_t c = 0; c < _in.circleCount; ++c)
            {
                WayRoundRules::Circle const& circle = _in.circles[c];
                float const edge = WayRoundRules::EdgeAt(circle, spot, yards / _in.speed);
                bool counts = before || circle.id == fight || circle.entry != WayRoundRules::Entry::Fight;
#ifdef WALK_CHOICE_RULES_MUTANTS
                counts = counts || Is(Mutant::RouteOpensAll);
#endif
                if (counts)
                    least[c] = std::min(least[c], edge);
                if (circle.id == fight)
                    inside = edge < 0.0f;
                else if (circle.entry == WayRoundRules::Entry::Shut)
                    beside = beside || edge < BESIDE_YARDS;
            }
            begins = begins || inside;
#ifdef WALK_CHOICE_RULES_MUTANTS
            if (Is(Mutant::RouteThroughShut))
                beside = false;
#endif
            return !inside || !beside;
        };
        if (!EachYard(way, _in.numbers.sightYards, open) || !GroundTo(way.points[NextOn(way, _in.bot)]))
            return 0;
        _s.found.way = way;
        _s.found.leastEdge = least;
        return fight;
    }

    WayRoundRules::Way RouteWay() const
    {
        WayRoundRules::Way way;
        way.count = std::min(_in.routeCount, way.points.size());
        std::copy_n(_in.route, way.count, way.points.begin());
        return way;
    }

    // The creature to run past on the route itself, which becomes the way (AV.44); 0: _s.noPast says why
    std::uint64_t RoutePast()
    {
        WayRoundRules::Way const way = RouteWay();
        std::array<float, WayRoundRules::CIRCLES_MAX> least;
        least.fill(WayRoundRules::NO_WAY);
        std::uint64_t past = 0;
        _s.noPast = PastOn(way, least, past);
        if (_s.noPast != NoPast::None)
            return 0;
        _s.found.way = way;
        _s.found.leastEdge = least;
        return past;
    }

    NoPast PastOn(WayRoundRules::Way const& way, std::array<float, WayRoundRules::CIRCLES_MAX>& least,
                  std::uint64_t& past)
    {
        if (_s.struck & Bit(Answer::RunPast))
            return NoPast::Struck;
        WayRoundRules::Way const next = FirstYards(way, PAST_YARDS);
        std::array<float, WayRoundRules::CIRCLES_MAX> atEnd;
        atEnd.fill(WayRoundRules::NO_WAY);
        EachYard(next, PAST_YARDS,
                 [&](WayRoundRules::Spot const& spot, float yards)
                 {
                     for (std::size_t c = 0; c < _in.circleCount; ++c)
                     {
                         atEnd[c] = WayRoundRules::EdgeAt(_in.circles[c], spot, yards / _in.speed);
                         least[c] = std::min(least[c], atEnd[c]);
                     }
                     return true;
                 });
        // A player is never the one run past, refuses it beside the route, and bars the creatures in its reach
        bool barred = false;
        // The known circle the way comes nearest to, entered or not: with *round* struck a route that enters none is as
        // open (AV.46)
        std::size_t nearest = _in.circleCount;
        std::size_t beside = 0;
        for (std::size_t c = 0; c < _in.circleCount; ++c)
        {
            if (_in.circles[c].entry == WayRoundRules::Entry::Unseen || least[c] >= WayRoundRules::NO_WAY)
                continue;
            bool player = IsPlayer(c);
#ifdef WALK_CHOICE_RULES_MUTANTS
            player = player && !Is(Mutant::PastThePlayer);
#endif
            if (player)
            {
                barred = barred || least[c] < PAST_BESIDE_YARDS;
                continue;
            }
            beside += least[c] < PAST_BESIDE_YARDS ? 1 : 0;
            if (nearest == _in.circleCount || least[c] < least[nearest])
                nearest = c;
        }
        if (nearest == _in.circleCount)
            return barred ? NoPast::Second : NoPast::Clear;
        bool inReach = InReach(_in.circles[nearest].at);
#ifdef WALK_CHOICE_RULES_MUTANTS
        inReach = inReach && !Is(Mutant::PastInReach) && !Is(Mutant::PastThePlayer);
#endif
        barred = barred || inReach;
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::PastMustEnter) && least[nearest] >= 0.0f)
            return NoPast::Clear;
        if (Is(Mutant::PastBesideAnother))
            beside = 1;
        if (Is(Mutant::PastEndsInside))
            atEnd[nearest] = WayRoundRules::NO_WAY;
#endif
        if (beside > 1 || barred)
            return NoPast::Second;
        bool tooShort = !_in.final && LengthOf(way.points.data(), way.count) < PAST_YARDS;
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::PastShortRoute))
            tooShort = false;
#endif
        if (tooShort)
            return NoPast::Short;
        if (atEnd[nearest] < PAST_BESIDE_YARDS)
            return NoPast::Ends;
        if (!GroundTo(way.points[NextOn(way, _in.bot)]))
            return NoPast::Ground;
        past = _in.circles[nearest].id;
        return _asks.RunPast(past, next);
    }

    // Whether the ground leads on to the route's next point
    bool GroundAhead() const
    {
        WayRoundRules::Way const way = RouteWay();
        return GroundTo(way.points[NextOn(way, _in.bot)]);
    }

    // No circle the bot knows shuts the route or waits on it for a fight, the ground leads on, and nothing was tried
    // here in vain. One it never saw or only noted shuts nothing: it walks on until it sees the place (awareness-8
    // BA.2)
    bool RouteOpen() const
    {
        std::uint8_t struck = _s.struck & (Bit(Answer::Nothing) | Bit(Answer::Round) | Bit(Answer::Fight));
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::OpenRouteGivenUp))
            return false;
        if (Is(Mutant::OpenThroughShut))
            return GroundAhead();
        if (Is(Mutant::OpenThoughStruck))
            struck = 0;
#endif
        if (struck || _s.found.shuts)
            return false;
        return RouteClear() && GroundAhead();
    }

    // No circle of a creature the bot knows lies on the route, shut or to fight
    bool RouteClear() const
    {
        Entered const entered = EnteredBy(_in, RouteWay(), 1, 0);
        return !entered.shut && !entered.fight;
    }

    // As the search asks its way: no farther than GROUND_AHEAD_YARDS
    bool GroundTo(WayRoundRules::Spot const& aim) const
    {
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::RouteNotAsked))
            return true;
#endif
        float const length = WayRoundRules::Yards(_in.bot, aim);
        WayRoundRules::Spot const until =
            length > WayRoundRules::GROUND_AHEAD_YARDS
                ? WayRoundRules::Between(_in.bot, aim, WayRoundRules::GROUND_AHEAD_YARDS / length)
                : aim;
        return _asks.Ground(_in.bot, until) + WayRoundRules::REACH_SLACK_YARDS >= WayRoundRules::Yards(_in.bot, until);
    }

    void Take(Answer answer, Why why, std::uint64_t creature)
    {
        _s.answer = answer;
        _s.why = why;
        _s.creature = creature;
    }

    // The first creature that shuts the route and moves
    std::uint64_t Mover() const
    {
        std::uint32_t moves = _given.moves | _judgedMoves;
#ifdef WALK_CHOICE_RULES_MUTANTS
        if (Is(Mutant::WaitsForStayer))
            moves = 0xFFFFFFFFu;
#endif
        for (std::size_t c = 0; c < _in.circleCount; ++c)
            if (_s.found.shuts & moves & (1u << c))
                return _in.circles[c].id;
        return 0;
    }

    // Before a wait begins or goes on: the waits of the walk count anew once it got so far on
    void CountAnew()
    {
        if (_s.leastCost <= _s.waitCost - WAIT_ANEW_YARDS && _s.waitCost < WayRoundRules::NO_WAY)
            _s.waitAllMs = 0;
        // Before the first way there is no cost to count from
        if (!_s.waitAllMs || _s.waitCost == WayRoundRules::NO_WAY)
            _s.waitCost = _s.leastCost;
    }

    WalkOut Out()
    {
        WalkOut out;
        out.answer = _s.answer;
        out.why = _s.why;
        out.creature = _s.creature;
        out.asked = _asked;
        out.kept = _kept;
        out.aim = _in.bot;
        if (Walks() && _s.found.way.count)
        {
            _s.ahead = std::max(_s.ahead, NextOn(_s.found.way, _in.bot));
            out.aim = _s.found.way.points[_s.ahead];
        }
        out.cost = _s.found.cost;
        out.leastCost = _s.leastCost;
        out.triedMs = _s.triedMs;
        out.waitAllMs = _s.waitAllMs;
        out.cutShort = _s.cutShort;
        out.struck = _s.struck;
        out.strikeLeast = _s.strikeLeast;
        out.strikeWalked = _s.strikeWalked;
        out.noPast = _s.noPast;
        out.pastLeast = _s.pastLeast;
        out.pastMs = _s.pastMs;
        out.straight = _straight;
        return out;
    }

    WalkState& _s;
    WalkIn const& _given;
    WayRoundRules::Input _in;
    Asks& _asks;
    std::array<WayRoundRules::Circle, WayRoundRules::CIRCLES_MAX> _marked{};
    std::array<WayRoundRules::Spot, WayRoundRules::ROUTE_MAX> _route{};  // cut at the last open place
    std::uint64_t _atUnit = 0;                                           // a creature in whose circle the unit stands
    std::uint32_t _unknown = 0;      // bit i: circle i's creature was not seen on this walk
    std::uint32_t _judgedMoves = 0;  // bit i: circle i moves by the judgement JudgeAll made
    bool _asked = false;
    bool _kept = false;
    bool _playerAtUnit = false;  // _atUnit is a player
    std::uint64_t _leader = 0;   // the player that leads the walk
    bool _straight = false;
};

// One step of the walk's choice, called as often as the bot is steered; it looks and asks on its own beat
template <class Asks>
inline WalkOut Step(WalkState& state, WalkIn const& in, Asks& asks)
{
    return Stepper<Asks>(state, in, asks).Step();
}
}  // namespace WalkChoiceRules

#endif
