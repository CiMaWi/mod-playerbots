/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_OBJECTIVERUNRULES_H
#define _PLAYERBOT_OBJECTIVERUNRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "ObjectiveStateRules.h"
#include "ObjectiveTable.h"
#include "StatusEndTypes.h"

// How a visit to an outdoor PvP objective goes on (outdoor-pvp-objectives WOP13b, plan section 3.4): which point, when
// it is done there, and how the visit ends. Game-free. tests/objective-run-selftest.cpp checks it.
namespace Objectives
{
struct RunTuning
{
    std::uint32_t setOutMs{20 * 60 * 1000};     // a walk that has not arrived by then has failed
    std::uint32_t noProgressMs{4 * 60 * 1000};  // the bar has not moved the bot's way for this long
    std::uint32_t maxDeaths{3};                 // deaths at the objective in one visit
    std::uint32_t onward{2};                    // points taken in one visit without a quest that wants more
    std::uint32_t lostWays{2};                  // ways that fail before one more ends the visit
};

enum class Step : std::uint8_t
{
    Go,    // walk to the point
    Hold,  // stay inside its radius
    Next,  // the point is the side's: choose another
    End
};

struct Verdict
{
    Step step{Step::Go};
    StatusEnd::Outcome outcome{StatusEnd::Outcome::Finished};
    char const* word{""};
};

// What a tick knows of the visit
struct RunFacts
{
    std::uint8_t side{SIDE_ALLIANCE};
    bool inside{false};                 // within the point's radius
    std::optional<std::uint8_t> owner;  // by the bar inside the radius, else by what the zone shows
    bool locked{false};
    bool switchedOff{false};  // world PvP or the area went off
    bool grouped{false};      // in the group of a person without the flag
    std::uint32_t deaths{0};
    std::uint32_t walkMs{0};   // since it set out to this point
    std::uint32_t stillMs{0};  // inside, since the bar last moved the bot's way
    std::uint32_t visitMs{0};
    std::uint32_t stayMs{0};  // the visit's length; 0: none (an ordered visit ends by its work)
    std::uint32_t wayMs{0};   // the time its way may take; 0: RunTuning::setOutMs
};

// The rules in order: what makes the visit senseless, the point's result, its limits, then the way
inline Verdict Judge(RunFacts const& run, RunTuning const& tuning = {})
{
    using StatusEnd::Outcome;
    if (run.switchedOff)
        return {Step::End, Outcome::Abandoned, "off"};
    if (run.grouped)
        return {Step::End, Outcome::Abandoned, "grouped"};
    if (run.deaths >= tuning.maxDeaths)
        return {Step::End, Outcome::Abandoned, "deaths"};
    if (run.owner && *run.owner == run.side)
        return {Step::Next, Outcome::Finished, "taken"};
    if (run.locked)
        return {Step::End, Outcome::Abandoned, "locked"};
    if (run.stayMs && run.visitMs >= run.stayMs)
        return {Step::End, Outcome::TimedOut, "stay_over"};
    if (!run.inside)
        return run.walkMs >= std::max(run.wayMs, tuning.setOutMs) ? Verdict{Step::End, Outcome::Stuck, "never_arrived"}
                                                                  : Verdict{Step::Go, Outcome::Finished, "go"};
    if (run.stillMs >= tuning.noProgressMs)
        return {Step::End, Outcome::Abandoned, "no_progress"};
    return {Step::Hold, Outcome::Finished, "hold"};
}

// How long a planned way may take: twice the plan's figure, for fights and detours. Judge gives every way setOutMs
inline std::uint32_t WayMs(float walkMinutes)
{
    return static_cast<std::uint32_t>(std::max(walkMinutes, 0.0f) * 2.0f * 60.0f * 1000.0f);
}

// Whether the bar moved the bot's way since `before` (0 all horde, 100 all alliance)
constexpr bool Progressed(std::uint32_t before, std::uint32_t now, std::uint8_t side)
{
    return side == SIDE_ALLIANCE ? now > before : now < before;
}

// Whether a visit's end speaks against the area for a while: the bot did not get there or could do nothing there. A
// lock or a point taken by others does not
inline bool Failed(StatusEnd::Outcome outcome, std::string_view word)
{
    return outcome == StatusEnd::Outcome::Stuck || outcome == StatusEnd::Outcome::Danger || word == "deaths" ||
           word == "no_progress" || word == "no_load" || word == "no_quest";
}

// Whether the bot sets out again after a way that failed: another start often finds one. Not into a danger, and not
// after its deaths on the way
inline bool SetsOutAgain(StatusEnd::Outcome outcome, std::string_view word, std::uint32_t lost,
                         RunTuning const& tuning = {})
{
    return lost < tuning.lostWays &&
           (outcome == StatusEnd::Outcome::Stuck || outcome == StatusEnd::Outcome::Abandoned) && word != "death" &&
           word != "trip_deaths";
}

// How near its foot a walk to a point ends: half the radius, and less where the point hangs so high, or its foot lies
// so far aside, that this would end outside (the core measures in 3D)
inline float WalkReach(Point const& point, float radius)
{
    float const sure = 0.8f * radius;
    float const level = std::sqrt(std::max(0.0f, sure * sure - point.rise * point.rise));
    return std::min(0.5f * radius, std::max(0.0f, level - std::hypot(point.asideX, point.asideY)));
}

inline constexpr std::uint8_t ALL_WANTED = 0xFF;

// Whether the bot's quests still want something of the area: a point they lack that has work for the side and was not
// tried yet. `wanted`: a bit per point the quests lack, all of them where the points give no credit of their own
inline bool WantedLeft(AreaRow const& row, AreaState const& state, std::uint8_t side, std::uint8_t wanted,
                       std::uint8_t tried)
{
    if (row.work == Work::Carry)
        return wanted != 0;
    for (std::size_t at = 0; at < std::min(row.points.size(), MAX_POINTS); ++at)
        if (((wanted >> at) & 1u) && !((tried >> at) & 1u) && HasWork(state.points[at], side))
            return true;
    return false;
}

// What a member of a party at an area sees of it (WOP22b)
struct PartyFacts
{
    bool runs{false};          // the bot still has the party's purpose, and it runs
    std::uint32_t members{0};  // in the bot's group; 0: it has none
    std::uint32_t least{0};    // fewer cannot do it
    bool askerHere{false};     // the asker is in the world
};

inline constexpr char const* PARTY_BROKEN = "party_broken";  // too few members are left, or the asker is gone

// Whether the visit ends with its party; empty: it goes on. The asker's own end is the purpose's (party_over)
inline std::optional<Verdict> JudgeParty(PartyFacts const& party)
{
    if (!party.runs)
        return Verdict{Step::End, StatusEnd::Outcome::Finished, "party_over"};
    if (party.members < party.least || !party.askerHere)
        return Verdict{Step::End, StatusEnd::Outcome::Abandoned, PARTY_BROKEN};
    return std::nullopt;
}

// Whether the visit goes on to another point after a result: a quest still wants one, or it has not taken enough yet
constexpr bool GoesOn(std::uint32_t taken, bool wantedLeft, RunTuning const& tuning = {})
{
    return wantedLeft || taken < tuning.onward;
}

// A clock that stands while the bot is taken up elsewhere (a fight, its corpse, food): the start moved on by a gap
// between two ticks longer than `gapMs`
constexpr std::uint32_t Paused(std::uint32_t since, std::uint32_t lastTick, std::uint32_t now,
                               std::uint32_t gapMs = 5000)
{
    std::uint32_t const gap = now - lastTick;
    return lastTick && gap > gapMs ? since + gap : since;
}

// Carry (outdoor-pvp-objectives WOP17): fetch a load, bring it to the own depot, again
constexpr std::size_t MAX_SOURCES = 32;  // places a load comes up at, one bit each in the visit

struct Source
{
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

enum class CarryStep : std::uint8_t
{
    Seek,     // walk to the next place loads come up at
    Take,     // a load is in sight: go and click it
    Deliver,  // walk to the own depot with it
    HandIn,   // inside the depot's trigger
    End
};

struct CarryVerdict
{
    CarryStep step{CarryStep::Seek};
    StatusEnd::Outcome outcome{StatusEnd::Outcome::Finished};
    char const* word{""};
};

struct CarryFacts
{
    bool carrying{false};
    bool atDepot{false};  // inside the own depot's trigger
    bool loadInSight{false};
    bool placeLeft{false};  // a place not looked at since the last delivery
    bool goesOn{false};     // GoesOn after the last delivery
    bool switchedOff{false};
    bool grouped{false};  // as RunFacts'
    std::uint32_t delivered{0};
    std::uint32_t deaths{0};
    std::uint32_t stepMs{0};   // since it began to look for a load, or to carry one
    std::uint32_t visitMs{0};  // since it came to the first load or place
    std::uint32_t stayMs{0};   // as RunFacts'
    std::uint32_t wayMs{0};
};

// The rules in order: what makes the visit senseless; a load in hand is brought home whatever the time; then the
// visit's work and length; then the next load
inline CarryVerdict JudgeCarry(CarryFacts const& carry, RunTuning const& tuning = {})
{
    using StatusEnd::Outcome;
    if (carry.switchedOff)
        return {CarryStep::End, Outcome::Abandoned, "off"};
    if (carry.grouped)
        return {CarryStep::End, Outcome::Abandoned, "grouped"};
    if (carry.deaths >= tuning.maxDeaths)
        return {CarryStep::End, Outcome::Abandoned, "deaths"};
    if (carry.stepMs >= std::max(carry.wayMs, tuning.setOutMs))
        return {CarryStep::End, Outcome::Stuck, "never_arrived"};
    if (carry.carrying && carry.atDepot)
        return {CarryStep::HandIn, Outcome::Finished, "hand_in"};
    if (carry.carrying)
        return {CarryStep::Deliver, Outcome::Finished, "deliver"};
    if (carry.delivered && !carry.goesOn)
        return {CarryStep::End, Outcome::Finished, "delivered"};
    if (carry.stayMs && carry.visitMs >= carry.stayMs)
        return {CarryStep::End, Outcome::TimedOut, "stay_over"};
    if (carry.loadInSight)
        return {CarryStep::Take, Outcome::Finished, "take"};
    if (carry.placeLeft)
        return {CarryStep::Seek, Outcome::Finished, "seek"};
    return carry.delivered ? CarryVerdict{CarryStep::End, Outcome::Finished, "delivered"}
                           : CarryVerdict{CarryStep::End, Outcome::Abandoned, "no_load"};
}

// Plant (outdoor-pvp-objectives WOP21): with both points held the standard is fetched from the side's scout and planted
// at the graveyard. The points themselves are Judge's
enum class StandardStep : std::uint8_t
{
    None,   // nothing to fetch: the visit works the points
    Fetch,  // to the scout, and ask for it
    Plant,  // to the graveyard's banner with it
    End
};

struct StandardVerdict
{
    StandardStep step{StandardStep::None};
    StatusEnd::Outcome outcome{StatusEnd::Outcome::Finished};
    char const* word{""};
};

struct StandardFacts
{
    bool carrying{false};
    bool due{false};      // StandardDue
    bool refused{false};  // the scout had none for the bot in this visit: another one carries it
    bool switchedOff{false};
    bool grouped{false};  // as RunFacts'
    std::uint32_t deaths{0};
    std::uint32_t stepMs{0};   // since it set out to the scout, or with the standard
    std::uint32_t visitMs{0};  // as RunFacts'
    std::uint32_t stayMs{0};
    std::uint32_t wayMs{0};
};

// The rules in order, as JudgeCarry's: a standard in hand is planted whatever the time
inline StandardVerdict JudgeStandard(StandardFacts const& standard, RunTuning const& tuning = {})
{
    using StatusEnd::Outcome;
    if (!standard.carrying && (!standard.due || standard.refused))
        return {};
    if (standard.switchedOff)
        return {StandardStep::End, Outcome::Abandoned, "off"};
    if (standard.grouped)
        return {StandardStep::End, Outcome::Abandoned, "grouped"};
    if (standard.deaths >= tuning.maxDeaths)
        return {StandardStep::End, Outcome::Abandoned, "deaths"};
    if (standard.stepMs >= std::max(standard.wayMs, tuning.setOutMs))
        return {StandardStep::End, Outcome::Stuck, "never_arrived"};
    if (standard.carrying)
        return {StandardStep::Plant, Outcome::Finished, "plant"};
    if (standard.stayMs && standard.visitMs >= standard.stayMs)
        return {StandardStep::End, Outcome::TimedOut, "stay_over"};
    return {StandardStep::Fetch, Outcome::Finished, "fetch"};
}

// The nearest place not looked at yet; empty: none is left
inline std::optional<std::size_t> ChooseSource(std::span<Source const> sources, std::uint32_t looked, float x, float y)
{
    std::optional<std::size_t> best;
    float bestSquare = 0.0f;
    for (std::size_t at = 0; at < std::min(sources.size(), MAX_SOURCES); ++at)
    {
        float const dx = sources[at].x - x;
        float const dy = sources[at].y - y;
        float const square = dx * dx + dy * dy;
        if (((looked >> at) & 1u) || (best && square >= bestSquare))
            continue;
        best = at;
        bestSquare = square;
    }
    return best;
}

struct PointFacts
{
    float yards{0.0f};
    bool wanted{false};  // a quest of the bot still lacks this point's credit
    bool skip{false};    // tried in this visit
};

// The next point: one with work for the side; a wanted one first, then the nearest. Empty: none is left
inline std::optional<std::size_t> ChoosePoint(AreaRow const& row, AreaState const& state, std::uint8_t side,
                                              std::array<PointFacts, MAX_POINTS> const& facts)
{
    std::optional<std::size_t> best;
    for (std::size_t at = 0; at < std::min(row.points.size(), MAX_POINTS); ++at)
    {
        if (facts[at].skip || !HasWork(state.points[at], side))
            continue;
        if (!best || (facts[at].wanted && !facts[*best].wanted) ||
            (facts[at].wanted == facts[*best].wanted && facts[at].yards < facts[*best].yards))
            best = at;
    }
    return best;
}
}  // namespace Objectives

#endif
