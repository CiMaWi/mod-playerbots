/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PLACEMEMORYRULES_H
#define _PLAYERBOT_PLACEMEMORYRULES_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

#include "CatchUpRules.h"
#include "GatherRateRules.h"
#include "GatherRules.h"
#include "PlaceMemoryState.h"
#include "SessionRules.h"

// A greedy bot remembers which places paid (economy EC36a, DECISIONS EC.24, AH.28). Pure rules, std only.
// NoteSession puts a session's units under its place, Settle credits each sale to the oldest units that wait, Offer
// chooses: the remembered place that pays best, or at times a place the bot does not know. Only Offer reads the
// memory, and only for a bot with greed. PlaceFeed.cpp feeds and keeps it, GatherLive.cpp asks Offer.
// tests/place-memory-cases.h states and searches the invariants.
namespace GatherPlaces
{
constexpr std::size_t PLACES = 8;                         // [E] the places a bot remembers
constexpr std::size_t WAITING = 64;                       // [E] the unsold item lots of all places
constexpr std::uint32_t UNSOLD_MINUTES = 24 * 60;         // [E] online; units unsold for so long fetch nothing
constexpr double MIN_SESSION_MINUTES = 1.0;               // [E] a shorter session says nothing about its place
constexpr double FADE_HALF_MINUTES = 30.0;                // [E] a session weighs half after so many newer minutes there
constexpr double SETTLED_SHARE = 0.5;                     // a place counts from this share of its units settled
constexpr double TRY_SHARE = 0.5;                         // [E] the chance per draw that a bot of full greed tries
constexpr std::uint32_t DRAW_MINUTES = 60;                // [E] online; one draw holds so long
constexpr std::size_t SEARCHES = CatchUp::TRIP_SEARCHES;  // the routes and circuits one choice prices per kind

struct Session
{
    Key key;
    double minutes{0.0};  // online, at the place
    double coins{0.0};
    std::vector<Haul> haul;
};

constexpr bool Valid(Key const& key)
{
    return key.zone && key.way != GatherRate::Way::None && (key.way == GatherRate::Way::Creatures) == (key.entry != 0);
}

inline bool Before(Key const& a, Key const& b)
{
    return std::tie(a.zone, a.way, a.entry) < std::tie(b.zone, b.way, b.entry);
}

inline Place const* Find(Memory const& memory, Key const& key)
{
    auto const at = std::find_if(memory.places.begin(), memory.places.end(),
                                 [&key](Place const& place) { return place.key == key; });
    return at == memory.places.end() ? nullptr : &*at;
}

// Copper per online minute, none until half the units are settled. The units that still wait count at the mean of the
// settled ones, so a place does not look poorer while a new haul is for sale
inline std::optional<double> RateOf(Place const& place)
{
    constexpr double ROUNDING = 1e-9;
    if (!(place.minutes > 0.0) || place.settled < place.units * (SETTLED_SHARE - ROUNDING))
        return std::nullopt;
    double const fetched = place.settled > 0.0 ? place.copper * std::max(place.units / place.settled, 1.0) : 0.0;
    return (place.coins + fetched) / place.minutes;
}

inline std::optional<double> RateOf(Memory const& memory, Key const& key)
{
    Place const* place = Find(memory, key);
    return place ? RateOf(*place) : std::nullopt;
}

namespace Detail
{
inline Place* PlaceOf(Memory& memory, Key const& key) { return const_cast<Place*>(Find(memory, key)); }

// The oldest units that wait are given up: they fetched nothing
inline void GiveUpOldest(Memory& memory)
{
    Waiting const& oldest = memory.waiting.front();
    if (Place* place = PlaceOf(memory, oldest.key))
        place->settled += oldest.units * oldest.weight;
    memory.waiting.erase(memory.waiting.begin());
}

// The poorest place whose rate is known gives way, never the best one; with no second known rate the place the bot
// has not been to for longest among the others
inline void GiveWay(Memory& memory)
{
    Place const* best = nullptr;
    std::size_t known = 0;
    for (Place const& place : memory.places)
        if (std::optional<double> const rate = RateOf(place))
        {
            ++known;
            if (!best || *rate > *RateOf(*best))
                best = &place;
        }
    Place const* leaves = nullptr;
    for (Place const& place : memory.places)
    {
        if (&place == best || (known > 1 && !RateOf(place)))
            continue;
        if (!leaves || (known > 1 ? *RateOf(place) < *RateOf(*leaves) : place.lastAt < leaves->lastAt))
            leaves = &place;
    }
    if (!leaves)
        return;
    Key const key = leaves->key;
    std::erase_if(memory.waiting, [&key](Waiting const& entry) { return entry.key == key; });
    std::erase_if(memory.places, [&key](Place const& place) { return place.key == key; });
}
}  // namespace Detail

// Units that waited UNSOLD_MINUTES fetch nothing. NoteSession and Settle do this first; a caller that chooses calls it
inline void Expire(Memory& memory, std::uint32_t now)
{
    while (!memory.waiting.empty() && now > memory.waiting.front().at &&
           now - memory.waiting.front().at >= UNSOLD_MINUTES)
        Detail::GiveUpOldest(memory);
}

inline void NoteSession(Memory& memory, Session const& session, std::uint32_t now)
{
    Expire(memory, now);
    if (!Valid(session.key) || !std::isfinite(session.minutes) || session.minutes < MIN_SESSION_MINUTES)
        return;
    Place* place = Detail::PlaceOf(memory, session.key);
    if (!place)
    {
        if (memory.fault != Fault::NoBound && memory.places.size() >= PLACES)
            Detail::GiveWay(memory);
        place = &memory.places.emplace_back();
        place->key = session.key;
        place->foundAt = now;
    }
    double const fade = memory.fault == Fault::NoFade ? 1.0 : std::exp2(-session.minutes / FADE_HALF_MINUTES);
    for (double* sum : {&place->minutes, &place->coins, &place->copper, &place->units, &place->settled})
        *sum *= fade;
    for (Waiting& entry : memory.waiting)
        if (entry.key == session.key)
            entry.weight *= fade;
    place->minutes += session.minutes;
    if (std::isfinite(session.coins) && session.coins > 0.0)
        place->coins += session.coins;
    place->lastAt = now;
    for (Haul const& haul : session.haul)
    {
        if (!haul.item || !haul.units)
            continue;
        place->units += haul.units;
        memory.waiting.push_back({session.key, haul.item, haul.units, 1.0, now});
    }
    while (memory.waiting.size() > WAITING)
        Detail::GiveUpOldest(memory);
}

// A sale of `units` of the item for `copper` in all: a vendor's money, or the auction's after the cut. Copper 0 for
// units the bot used or banked. Returns the units credited; the rest came from elsewhere
// `credits`: the units credited per place
struct Credit
{
    Key key;
    std::uint32_t units{0};
};

inline std::uint32_t Settle(Memory& memory, std::uint32_t item, std::uint32_t units, double copper, std::uint32_t now,
                            std::vector<Credit>* credits = nullptr)
{
    Expire(memory, now);
    if (!item || !units || !std::isfinite(copper) || copper < 0.0)
        return 0;
    double const each = copper / units;
    std::uint32_t left = units;
    for (Waiting& entry : memory.waiting)
    {
        if (entry.item != item || !left)
            continue;
        std::uint32_t const taken = std::min(left, entry.units);
        if (Place* place = Detail::PlaceOf(memory, entry.key))
        {
            place->copper += each * taken * entry.weight;
            place->settled += taken * entry.weight;
        }
        left -= taken;
        if (credits)
        {
            auto const at = std::find_if(credits->begin(), credits->end(),
                                         [&entry](Credit const& credit) { return credit.key == entry.key; });
            if (at == credits->end())
                credits->push_back({entry.key, taken});
            else
                at->units += taken;
        }
        if (memory.fault != Fault::CreditTwice)
            entry.units -= taken;
    }
    std::erase_if(memory.waiting, [](Waiting const& entry) { return !entry.units; });
    return units - left;
}

// A place the bot can go to: the catch-up trip's spots (CatchUp::Spot); a creature spot also names its creature and
// has skill 0 when the bot does not skin it. The caller leaves out creatures the bot would not fight
struct PlaceSpot
{
    CatchUp::Spot spot;
    std::uint32_t entry{0};
};

inline Key KeyOf(PlaceSpot const& at)
{
    return {at.spot.zone, at.entry ? GatherRate::Way::Creatures : GatherRate::WayOfSkill(at.spot.skill), at.entry};
}

// Whether a sale of the item can credit a place
inline bool Waits(Memory const& memory, std::uint32_t item)
{
    return std::any_of(memory.waiting.begin(), memory.waiting.end(),
                       [item](Waiting const& entry) { return entry.item == item; });
}

// An option today's rules offer, and its place (way None: a lap of mixed ways, which no memory holds)
struct Today
{
    Key key;
    Planner::Goals::GatherNode option;
};

struct Input
{
    float greed{0.0f};     // Goals::Weights::greed
    double ownRate{0.0};   // the bot's copper per minute (WorldTravel::CurrentRates)
    std::uint32_t bot{0};  // with the online time the seed of the draw
    std::uint32_t now{0};  // online minutes
    bool sick{false};
    std::vector<std::uint32_t> stalled;  // the zones whose gathering ended for danger (the book of failures)
    std::vector<Gather::SkillValue> skills;
    std::uint32_t map{0};
    Planner::QuestPlan::Point here;
    float runSpeed{Gather::MIN_RUN_SPEED};
    std::optional<Key> underWay;  // the place of the gathering that runs or waits behind an interlude
    std::vector<PlaceSpot> spots;
    std::function<double(CatchUp::Spot const&)> travel;  // as CatchUp::Input::travel
    // Today's option of a spot (its circuit at today's estimate), id 0: none
    std::function<Planner::Goals::GatherNode(PlaceSpot const&)> option;
};

enum class Kind : std::uint8_t
{
    None,
    Returned,  // to a remembered place, at its measured rate
    Tried      // a place the bot does not know, at today's estimate
};

struct Verdict
{
    std::vector<Planner::Goals::GatherNode> nodes;  // the situation's gather options
    Kind kind{Kind::None};
    Key key;           // of the place chosen
    double rate{0.0};  // its copper per minute, the travel included
};

namespace Detail
{
inline std::uint64_t Mix(std::uint64_t seed, std::uint64_t value)  // splitmix64's finalizer
{
    std::uint64_t mixed = seed + value + 0x9E3779B97F4A7C15ull;
    mixed = (mixed ^ (mixed >> 30)) * 0xBF58476D1CE4E5B9ull;
    mixed = (mixed ^ (mixed >> 27)) * 0x94D049BB133111EBull;
    return mixed ^ (mixed >> 31);
}

inline std::uint64_t DrawSeed(Input const& in) { return Mix(in.bot, in.now / DRAW_MINUTES); }

// One draw per time span and at most one new place in it, so a replan does not change the answer
inline bool Tries(Memory const& memory, Input const& in)
{
    std::uint32_t const span = in.now / DRAW_MINUTES;
    if (std::any_of(memory.places.begin(), memory.places.end(),
                    [span](Place const& place) { return place.foundAt / DRAW_MINUTES == span; }))
        return false;
    double const drawn = static_cast<double>(DrawSeed(in) >> 11) * 0x1.0p-53;
    return drawn < TRY_SHARE * std::min(static_cast<double>(in.greed), 1.0);
}

inline bool Usable(PlaceSpot const& at, Input const& in, Fault fault)
{
    CatchUp::Spot const& spot = at.spot;
    if (!Valid(KeyOf(at)) || spot.map != in.map || !spot.count)
        return false;
    if (fault != Fault::StallIgnored && std::find(in.stalled.begin(), in.stalled.end(), spot.zone) != in.stalled.end())
        return false;
    if (!spot.skill || fault == Fault::SkillIgnored)
        return true;
    return std::any_of(in.skills.begin(), in.skills.end(), [&spot](Gather::SkillValue const& skill)
                       { return skill.skill == spot.skill && skill.value && skill.value >= spot.required; });
}

// A rate with the travel to the place in its time
inline double WithTravel(double rate, double workMinutes, double walkMinutes)
{
    double const work = std::clamp(workMinutes, 0.0, SessionRules::TRIP_STAY_MINUTES);
    return work > 0.0 ? rate * work / (work + std::max(walkMinutes, 0.0)) : 0.0;
}

inline double EstimateOf(Planner::Goals::GatherNode const& option)
{
    double const worth = static_cast<double>(option.copperWorth) + option.itemWorth;
    return option.gatherMinutes > 0.0f ? worth / option.gatherMinutes : 0.0;
}

// The measured money in place of the estimate's. The units the skill path wants are used and fetch nothing, so their
// worth stays; the copper is only what the measure has beyond it, so one haul never counts twice
inline void Reprice(Planner::Goals::GatherNode& option, double rate)
{
    option.copperWorth = static_cast<float>(std::max(rate * option.gatherMinutes - option.itemWorth, 0.0));
}

struct Candidate
{
    Key key;
    PlaceSpot const* spot{nullptr};
    float yards{0.0f};
    double straight{0.0};  // minutes
    double bound{0.0};     // the rate no route can exceed: over the straight line
    std::uint64_t order{0};
};

// The nearest usable spot of each place within the travel bound that today's options do not hold already
inline std::vector<Candidate> CandidatesOf(Input const& in, std::vector<Today> const& today, Fault fault)
{
    std::vector<Candidate> found;
    for (PlaceSpot const& at : in.spots)
    {
        Candidate candidate{KeyOf(at), &at, Planner::QuestPlan::Yards(in.here, at.spot.at),
                            CatchUp::StraightMinutes(in.here, at.spot.at, in.runSpeed)};
        if (!Usable(at, in, fault) || !(candidate.straight <= SessionRules::TRIP_TRAVEL_MINUTES) ||
            std::any_of(today.begin(), today.end(),
                        [&candidate](Today const& option) { return option.key == candidate.key; }))
            continue;
        found.push_back(candidate);
    }
    std::sort(found.begin(), found.end(),
              [](Candidate const& a, Candidate const& b)
              {
                  if (!(a.key == b.key))
                      return Before(a.key, b.key);
                  CatchUp::Spot const& first = a.spot->spot;
                  CatchUp::Spot const& second = b.spot->spot;
                  return std::tie(a.yards, first.required, first.skill, first.at.x, first.at.y) <
                         std::tie(b.yards, second.required, second.skill, second.at.x, second.at.y);
              });
    found.erase(
        std::unique(found.begin(), found.end(), [](Candidate const& a, Candidate const& b) { return a.key == b.key; }),
        found.end());
    return found;
}

// The option at the candidate with its travel; id 0: no way within the bound, or nothing to take there
inline Planner::Goals::GatherNode OptionAt(Candidate const& candidate, Input const& in)
{
    double const minutes = in.travel ? in.travel(candidate.spot->spot) : candidate.straight;
    if (!in.option || !(minutes >= 0.0) || minutes > SessionRules::TRIP_TRAVEL_MINUTES)
        return {};
    Planner::Goals::GatherNode option = in.option(*candidate.spot);
    option.walkMinutes = static_cast<float>(minutes);
    option.zone = candidate.key.zone;
    return option;
}

inline bool MoneyOnly(Planner::Goals::GatherNode const& option)
{
    return option.skillPoints <= 0.0f && option.itemWorth <= 0.0f;
}

// A gathering under way is kept (economy EC36b): no try and no other place, and the laps elsewhere that give only money
// wait, so no estimate of a place on the way calls the bot off. The caller adds the goal's own option to `today`
inline Verdict Hold(Memory const& memory, Input const& in, std::vector<Today> const& today)
{
    Verdict verdict;
    verdict.key = *in.underWay;
    for (Today const& entry : today)
    {
        Planner::Goals::GatherNode option = entry.option;
        if (std::optional<double> const measured = RateOf(memory, entry.key))
            Reprice(option, *measured);
        if (MoneyOnly(option) && !(entry.key == *in.underWay))
            continue;
        verdict.nodes.push_back(std::move(option));
    }
    return verdict;
}
}  // namespace Detail

// The gather options of a plan. A bot without greed and a sick bot get today's list as it is. For the others:
// - a gathering under way is kept (Detail::Hold), but for one in a zone whose gathering ended for danger;
// - a remembered place has its measured money; today's lap at one that pays no more than the bot earns anyway is left,
//   unless it gives skill points or a material the bot wants;
// - in a span whose draw says so, a place the bot does not know is tried, at today's estimate, and the laps known
//   only for their money wait;
// - else the best remembered place is offered too, wherever it is on the map, when it beats the bot's own rate;
// - beside a place chosen so, a lap of mixed ways that gives only money waits: nothing measures it, so its estimate
//   would win for good over every place the bot knows.
inline Verdict Offer(Memory const& memory, Input const& in, std::vector<Today> const& today)
{
    Verdict verdict;
    bool const reads = (in.greed > 0.0f || memory.fault == Fault::GreedIgnored) &&
                       (!in.sick || memory.fault == Fault::SickIgnored) && std::isfinite(in.ownRate);
    if (!reads)
    {
        for (Today const& entry : today)
            verdict.nodes.push_back(entry.option);
        return verdict;
    }
    if (in.underWay && memory.fault != Fault::HoldIgnored &&
        std::find(in.stalled.begin(), in.stalled.end(), in.underWay->zone) == in.stalled.end())
        return Detail::Hold(memory, in, today);
    auto const beats = [&](double rate)
    { return memory.fault == Fault::RateIgnored || rate > std::max(in.ownRate, 0.0); };
    std::vector<Detail::Candidate> const candidates = Detail::CandidatesOf(in, today, memory.fault);

    if (Detail::Tries(memory, in))
    {
        std::vector<Detail::Candidate> unknown;
        for (Detail::Candidate const& candidate : candidates)
            if (!Find(memory, candidate.key))
                unknown.push_back(candidate);
        for (Today const& entry : today)  // a lap at a place not known is a try as well; it needs no trip
            if (Valid(entry.key) && !Find(memory, entry.key))
                unknown.push_back({entry.key});
        std::uint64_t const seed = Detail::DrawSeed(in);
        for (Detail::Candidate& candidate : unknown)
            candidate.order = Detail::Mix(
                Detail::Mix(Detail::Mix(seed, candidate.key.zone), static_cast<std::uint64_t>(candidate.key.way)),
                candidate.key.entry);
        std::sort(unknown.begin(), unknown.end(), [](Detail::Candidate const& a, Detail::Candidate const& b)
                  { return a.order != b.order ? a.order < b.order : Before(a.key, b.key); });
        std::size_t searches = 0;
        for (Detail::Candidate const& candidate : unknown)
        {
            if (candidate.spot && ++searches > SEARCHES)
                break;
            Planner::Goals::GatherNode option;
            if (candidate.spot)
                option = Detail::OptionAt(candidate, in);
            else
                option = std::find_if(today.begin(), today.end(),
                                      [&candidate](Today const& entry) { return entry.key == candidate.key; })
                             ->option;
            double const rate =
                Detail::WithTravel(Detail::EstimateOf(option), option.gatherMinutes, option.walkMinutes);
            if (!option.id || !beats(rate))
                continue;
            verdict.kind = Kind::Tried;
            verdict.key = candidate.key;
            verdict.rate = rate;
            if (candidate.spot)
                verdict.nodes.push_back(std::move(option));
            break;
        }
    }

    bool const tried = verdict.kind == Kind::Tried;
    auto const consider = [&](Key const& key, double rate)
    {
        if (tried || !beats(rate) || (verdict.kind == Kind::Returned && rate <= verdict.rate))
            return false;
        verdict.kind = Kind::Returned;
        verdict.key = key;
        verdict.rate = rate;
        return true;
    };
    std::vector<Planner::Goals::GatherNode> mixed;
    for (Today const& entry : today)
    {
        Planner::Goals::GatherNode option = entry.option;
        if (entry.key.way == GatherRate::Way::None && Detail::MoneyOnly(option) && memory.fault != Fault::MixedStays)
        {
            mixed.push_back(std::move(option));
            continue;
        }
        if (std::optional<double> const measured = RateOf(memory, entry.key))
        {
            Detail::Reprice(option, *measured);
            double const rate = Detail::WithTravel(*measured, option.gatherMinutes, option.walkMinutes);
            if (Detail::MoneyOnly(option) && (tried || !beats(rate)))
                continue;
            consider(entry.key, rate);
        }
        verdict.nodes.push_back(std::move(option));
    }
    if (tried)
        return verdict;

    std::vector<Detail::Candidate> known;
    for (Detail::Candidate candidate : candidates)
        if (std::optional<double> const measured = RateOf(memory, candidate.key))
        {
            candidate.bound = Detail::WithTravel(*measured, SessionRules::TRIP_STAY_MINUTES, candidate.straight);
            known.push_back(candidate);
        }
    std::sort(known.begin(), known.end(), [](Detail::Candidate const& a, Detail::Candidate const& b)
              { return a.bound != b.bound ? a.bound > b.bound : Before(a.key, b.key); });
    Planner::Goals::GatherNode best;
    std::size_t searches = 0;
    for (Detail::Candidate const& candidate : known)
    {
        if (!beats(candidate.bound) || (verdict.kind == Kind::Returned && candidate.bound <= verdict.rate) ||
            ++searches > SEARCHES)
            break;
        Planner::Goals::GatherNode option = Detail::OptionAt(candidate, in);
        double const measured = *RateOf(memory, candidate.key);
        if (!option.id ||
            !consider(candidate.key, Detail::WithTravel(measured, option.gatherMinutes, option.walkMinutes)))
            continue;
        Detail::Reprice(option, measured);
        best = std::move(option);
    }
    if (best.id)
        verdict.nodes.push_back(std::move(best));
    if (verdict.kind == Kind::None)
        verdict.nodes.insert(verdict.nodes.end(), std::make_move_iterator(mixed.begin()),
                             std::make_move_iterator(mixed.end()));
    return verdict;
}
}  // namespace GatherPlaces

#endif
