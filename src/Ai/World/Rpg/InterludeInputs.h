/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_INTERLUDEINPUTS_H
#define PLAYERBOTS_INTERLUDEINPUTS_H

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

#include "FailedAttemptRules.h"
#include "GoalModel.h"
#include "WorldTravelRules.h"

// The live Situation's errand inputs (planning WT63c): the nearest vendor and repairer with their walk, and the bag
// offers, from what the bot's map thread found in the planner's indexes (PlannerService SituationOf). Pure
namespace Planner::Goals
{
// A vendor that trades with the bot, nearest first
struct VendorSeen
{
    std::uint32_t entry{0};
    float yards{0.0f};
    bool repairs{false};
    bool safe{false};     // NR3, a sick bot's only: in its safe area (Vendor::safe)
    bool refused{false};  // NQ20: the record of failed attempts refuses its place
};

// A bag on a bag vendor's list that trades with the bot
struct BagSeen
{
    std::uint32_t item{0};
    std::uint32_t vendor{0};
    float yards{0.0f};
    std::uint32_t price{0};
    std::uint32_t slots{0};
    Place place{};  // its vendor's
};

// The first vendor and the first that repairs; each bag larger than the smallest the bot carries (0: a bag slot is
// empty) within the errand walk limit, as an offer that replaces that bag
inline void FillErrandInputs(Situation& situation, std::vector<VendorSeen> const& vendors,
                             std::vector<BagSeen> const& bags, float runSpeed, std::uint32_t smallestBag)
{
    for (VendorSeen const& vendor : vendors)
    {
        if (vendor.refused)
            continue;
        float const minutes = WorldTravel::WalkMinutes(vendor.yards, runSpeed);
        if (situation.bags.vendor.walkMinutes < 0.0f)
            situation.bags.vendor = {vendor.entry, minutes, vendor.repairs, vendor.safe};
        if (vendor.repairs && situation.bags.repairer.walkMinutes < 0.0f)
            situation.bags.repairer = {vendor.entry, minutes, true, vendor.safe};
    }
    for (BagSeen const& bag : bags)
    {
        float const minutes = WorldTravel::WalkMinutes(bag.yards, runSpeed);
        if (bag.slots > smallestBag && minutes <= WorldTravel::ERRAND_MAX_WALK_MINUTES)
            situation.bagOffers.push_back(
                {bag.item, bag.vendor, minutes, bag.price, bag.slots, smallestBag, bag.place});
    }
}

// An innkeeper the bot can use, as its map thread found it in the planner's index (PlannerService InnsNear), nearest
// first (planning WT63d)
struct InnSeen
{
    std::uint32_t entry{0};  // the innkeeper's creature entry: the hearth goal's target
    Place place;             // his own place: the bind trip walks to him and talks from its stand (NQ34)
    float yards{0.0f};
    bool fits{false};  // its zone's level bracket fits the bot's level
    std::uint32_t zoneId{0};
    bool capital{false};  // NQ1: its zone is one of the bot's own side's capitals (Knowledge::IsOwnCapital)
};

// An inn whose bind would save nothing: the bot's bind is not far from its innkeeper (BindIsFar, NE3), whether the
// bot bound at him, a few yards off, or at another inn of the town
inline bool UsualInn(Place const& bind, Place const& spot)
{
    return !WorldTravel::BindIsFar(bind.map == spot.map, std::hypot(bind.x - spot.x, bind.y - spot.y));
}

// The live entry of the record of failed attempts that refuses an inn's spot: any place entry within PLACE_YARDS (an
// inn trip's not_bound, no_route, unreachable_poi, trip_deaths, inn_no_walk end, or another goal's place there), or
// the ground the bot gave up around it (world PvP WP68). nullptr: none
inline FailedAttempts::Entry const* InnRefusal(std::vector<FailedAttempts::Entry> const& live, Place const& spot)
{
    WorldTravel::SightPoint const point{spot.map, spot.x, spot.y, spot.z};
    auto const it = std::find_if(live.begin(), live.end(),
                                 [&point](FailedAttempts::Entry const& entry)
                                 {
                                     return FailedAttempts::Rules::InArea(entry.key, point) ||
                                            (entry.key.kind == FailedAttempts::Kind::Place &&
                                             FailedAttempts::Rules::Near(entry.key.from, point));
                                 });
    return it == live.end() ? nullptr : &*it;
}

// The inns the bind weighs (the planner's AddHearth, the bind entry's pick): each seen inn but one an entry of the
// record of failed attempts refuses (InnRefusal; live is a plain copy of its live entries), marked usual by UsualInn
inline std::vector<Inn> InnInputs(std::vector<InnSeen> const& seen, Place const& bind,
                                  std::vector<FailedAttempts::Entry> const& live)
{
    std::vector<Inn> inns;
    inns.reserve(seen.size());
    for (InnSeen const& inn : seen)
        if (!InnRefusal(live, inn.place))
        {
            inns.push_back({inn.entry, inn.place, inn.yards, inn.fits, UsualInn(bind, inn.place)});
            inns.back().capital = inn.capital;
        }
    return inns;
}

// The bind entry's inn (planning 3.19 (3.3)) within maxYards, never a usual one: the order's innkeeper when it names
// one (NQ1: the planner rated it, its zone's level is not asked, a capital has no level bracket), else the nearest
// inn whose zone fits the level. -1: none
inline int PickBindInn(std::vector<Inn> const& inns, std::uint32_t innkeeper, float maxYards)
{
    std::vector<WorldTravel::InnCandidate> candidates;
    candidates.reserve(inns.size());
    for (Inn const& inn : inns)
        candidates.push_back({inn.yards, !inn.usual && (innkeeper ? inn.id == innkeeper : inn.fits)});
    return WorldTravel::PickInn(candidates, maxYards);
}

// Needs-and-errands-4 NQ1 (plan 3.2): the town (a planner hub) the bot did something in during its visit, the mark
// GoalApply::BotGoals::businessHub. No snapshot tells where a hand-in, a take or an errand's stop happened, and a
// goal's start clears the errands' own marks, so the map thread keeps this one. Business at a place in `hub` (NO_HUB
// outside every town): true where it begins the visit's business there (the plan is asked once per visit)
inline bool BusinessBegins(std::uint32_t& mark, std::uint32_t hub)
{
    return std::exchange(mark, hub) != hub && hub != NO_HUB;
}

// Whether the bot standing in `hub` now did something there since it came; a town it left forgets its business
inline bool BusinessHere(std::uint32_t& mark, std::uint32_t hub)
{
    if (mark != hub)
        mark = NO_HUB;
    return mark != NO_HUB;
}
}  // namespace Planner::Goals

#endif
