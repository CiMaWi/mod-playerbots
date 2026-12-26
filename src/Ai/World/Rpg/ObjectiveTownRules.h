/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_OBJECTIVETOWNRULES_H
#define _PLAYERBOT_OBJECTIVETOWNRULES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "ObjectiveRunRules.h"
#include "ObjectiveStateRules.h"
#include "ObjectiveTable.h"
#include "StatusEndTypes.h"

// Town (outdoor-pvp-objectives WOP23, WOP24): a town with guards that no small party beats on foot. The attackers fly
// over it from their roosts and bomb the guards; the holders burn the roosts. With no guard left the point is Judge's.
// Game-free. tests/objective-town-selftest.cpp checks it.
namespace Objectives
{
struct TownTuning
{
    std::uint32_t noProgressMs{20 * 60 * 1000};  // no guard fell for this long
    float blastYards{10.0f};
    float reachYards{75.0f};     // how far a bomb is thrown (the spell's range is 80)
    float burningShare{0.15f};   // what a bomb is worth on a guard that still burns by the bot's last one
    float woundedShare{1.0f};    // what a nearly dead guard is worth more, so that the riders finish the same one
};

enum class TownStep : std::uint8_t
{
    None,   // the point itself is the work, or nothing is
    Near,   // the zone's signs are not seen yet: to the nearest roost
    Fly,    // to a roost of the side, and fly from it
    Build,  // to a ruined one, and build it
    Burn,   // the holders: to a roost of the other side, and burn it
    Ride,   // in the air: throw bombs
    End
};

// Whether the roost shows what the bot of `side` clicked it for. A town that changes hands at that moment shows
// ruins of the new holder's enemy, which nobody burnt
constexpr bool ClickDidIt(TownStep step, Roost sign, std::uint8_t side)
{
    return (step == TownStep::Build && sign == ReadyRoost(side)) ||
           (step == TownStep::Burn && sign == RuinedRoost(1 - side));
}

struct TownVerdict
{
    TownStep step{TownStep::None};
    std::size_t site{0};  // of Garrison::sites, for the steps that go to one
    StatusEnd::Outcome outcome{StatusEnd::Outcome::Finished};
    char const* word{""};
};

struct TownFacts
{
    std::uint8_t side{SIDE_ALLIANCE};
    AreaState state;  // the zone's signs; without an owner: not seen
    float x{0.0f};
    float y{0.0f};
    std::optional<std::size_t> site;  // the one it goes to, kept while it serves
    std::uint32_t tried{0};           // a bit per site it could not use in this visit
    bool inFlight{false};
    bool switchedOff{false};
    bool grouped{false};  // as RunFacts'
    std::uint32_t deaths{0};
    std::uint32_t stepMs{0};   // since it set out to a site
    std::uint32_t stillMs{0};  // since a guard last fell, or the bot came to a roost
    std::uint32_t visitMs{0};  // as RunFacts'
    std::uint32_t stayMs{0};
    std::uint32_t wayMs{0};
};

// The nearest site with this sign that was not tried in vain; the one the bot goes to stays while its sign does.
// Roost::None: any
inline std::optional<std::size_t> ChooseSite(std::span<RoostSite const> sites, TownFacts const& town, Roost sign)
{
    std::optional<std::size_t> best;
    float bestSquare = 0.0f;
    for (std::size_t at = 0; at < std::min(sites.size(), town.state.roosts.size()); ++at)
    {
        if (((town.tried >> at) & 1u) || (sign != Roost::None && town.state.roosts[at] != sign))
            continue;
        if (town.site == at)
            return at;
        float const dx = sites[at].x - town.x;
        float const dy = sites[at].y - town.y;
        float const square = dx * dx + dy * dy;
        if (best && square >= bestSquare)
            continue;
        best = at;
        bestSquare = square;
    }
    return best;
}

// The rules in order, as JudgeStandard's: a flight is ridden to its end whatever the time
inline TownVerdict JudgeTown(AreaRow const& row, TownFacts const& town, RunTuning const& tuning = {},
                             TownTuning const& townTuning = {})
{
    using StatusEnd::Outcome;
    auto const end = [](Outcome outcome, char const* word) { return TownVerdict{TownStep::End, 0, outcome, word}; };
    if (row.work != Work::Town)
        return {};
    if (town.inFlight)
        return {TownStep::Ride, 0, Outcome::Finished, "ride"};
    std::optional<std::uint8_t> const owner = town.state.points[0].owner;
    bool const defends = RoostThreatens(town.state, town.side);
    bool const guarded = owner && *owner == 1 - town.side && town.state.guardsLeft.value_or(1) > 0;
    if (owner && !defends && !guarded)
        return {};
    if (town.switchedOff)
        return end(Outcome::Abandoned, "off");
    if (town.grouped)
        return end(Outcome::Abandoned, "grouped");
    if (town.deaths >= tuning.maxDeaths)
        return end(Outcome::Abandoned, "deaths");
    if (town.stepMs >= std::max(town.wayMs, tuning.setOutMs))
        return end(Outcome::Stuck, "never_arrived");
    if (town.stayMs && town.visitMs >= town.stayMs)
        return end(Outcome::TimedOut, "stay_over");
    if (guarded && town.stillMs >= townTuning.noProgressMs)
        return end(Outcome::Abandoned, "no_progress");
    auto const go = [&](TownStep step, Roost sign, char const* word) -> std::optional<TownVerdict>
    {
        if (std::optional<std::size_t> const site = ChooseSite(row.garrison.sites, town, sign))
            return TownVerdict{step, *site, Outcome::Finished, word};
        return std::nullopt;
    };
    std::optional<TownVerdict> next;
    if (!owner)
        next = go(TownStep::Near, Roost::None, "near");
    else if (defends)
        next = go(TownStep::Burn, ReadyRoost(1 - town.side), "burn");
    else if (next = go(TownStep::Fly, ReadyRoost(town.side), "fly"); !next)
        next = go(TownStep::Build, RuinedRoost(town.side), "build");
    return next ? *next : end(Outcome::Abandoned, "no_roost");
}

struct GuardFacts
{
    float x{0.0f};
    float y{0.0f};
    float yards{0.0f};    // from the rider
    float health{1.0f};   // share left
    bool burning{false};  // by the rider's last bomb, whose burn does not stack with its next
};

// The guard to throw the next bomb at: where it burns the most guards that do not burn yet, wounded ones first.
// Empty: none is near enough
inline std::optional<std::size_t> ChooseGuard(std::span<GuardFacts const> guards, TownTuning const& tuning = {})
{
    std::optional<std::size_t> best;
    float bestWorth = 0.0f;
    for (std::size_t at = 0; at < guards.size(); ++at)
    {
        if (guards[at].yards > tuning.reachYards)
            continue;
        float worth = 0.0f;
        for (GuardFacts const& other : guards)
        {
            float const dx = other.x - guards[at].x;
            float const dy = other.y - guards[at].y;
            if (dx * dx + dy * dy <= tuning.blastYards * tuning.blastYards)
                worth += (other.burning ? tuning.burningShare : 1.0f) *
                         (1.0f + tuning.woundedShare * std::clamp(1.0f - other.health, 0.0f, 1.0f));
        }
        if (worth <= bestWorth)
            continue;
        best = at;
        bestWorth = worth;
    }
    return best;
}
}  // namespace Objectives

#endif
