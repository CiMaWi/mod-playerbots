/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_MOUNTRULES_H
#define PLAYERBOTS_MOUNTRULES_H

// The one mount owner (travel WT44, C2-6), Player-free: whether a bot may mount now and on what. Both mount paths
// ask it: CheckMountStateAction::Execute (a ground mount, or the master's kind) and a travel fly leg's MountToFly
// (NewRpgRoute.cpp, a flyer, through TravelLegs::TakeFlyTry); and how the mount action's casts are tried.
// tests/travel-lifecycle-selftest.cpp and travel-legs-selftest.cpp drive it. Included by .cpp files and
// TravelLegRules.h (the action's header declares the types forward).

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace MountRules
{
enum class Kind : std::uint8_t
{
    None,
    Ground,
    Flying
};

// How a bot comes off its mount (CheckMountStateAction::Dismount(bot, how)): the same request every time, the word
// names the path in a traced bot's [TravelInteraction] row
enum class How : std::uint8_t
{
    Plain,      // the mount action: a target in reach, the master on foot
    Transport,  // a boarding or a disembark onto a transport (PrepareTransportMove)
    Loot,       // a loot interaction's motion (LootAction PrepareMotion)
    Taxi,       // at the flight master, before the flight
    Fly,        // a fly leg's takeoff: off the ground mount, then the flyer
    Hearth,     // a hearth leg's cast (UseHearthStone::Execute): the stone is not cast mounted
    Portal,     // a static portal's use (UseStaticPortal): an object not usable mounted (PA167)
    Item        // a queued buff item's use (UseBuffsStrategy): the core casts no item mounted (WPC36b)
};

struct Facts
{
    bool lootInteraction = false;  // the bot's loot interaction runs (LootObjectStack, BotTravel::HasLootInteraction)
    bool lootWindow = false;       // a loot window is open (Player::GetLootGUID)
    bool lootNear = false;         // a corpse the bot may loot lies in its loot reach ("has available loot")
    bool noMount = false;          // the test constraint nomount (TestConstraints::MountsOnItsOwn)
    bool carrying = false;         // the bot carries an objective's load, which a mount would drop (WOP17)
    bool patient = false;          // a grouped healer has a hurt member in heal range (PatientWaits, KC31)
    bool meal = false;             // a meal is due (MealDue, awareness-5 AX3)
    bool cooling = false;          // the cooldown all spells share runs (PK8)
    bool onFoot = false;           // the trip keeps the bot on foot (TravelKeepsOnFoot: a transport leg, a tame)
    bool nearWork = false;         // its quest work is no ride's worth away (QuestFieldExec::WorksOnFoot, QC6)
};

struct Verdict
{
    bool allowed;
    bool waits;  // refused for now: the loot or the heal ends soon, so a fly leg's try does not count
    Kind kind;
    char const* why;  // allowed, none, loot, nomount, carrying, patient, meal, cooling, on_foot (literals, none built)
};

// KC31: the healer heals before it mounts: the pick's patient is hurt (predicted below the Medium bar; a topping up
// waits for no one) and in heal range (out of a fight no row walks to it)
inline bool PatientWaits(bool groupedHealer, bool found, float urgency, float mediumPct, float yards, float rangeYards)
{
    return groupedHealer && found && urgency < mediumPct && yards <= rangeYards;
}

struct MealFacts
{
    bool healsFirst = false;  // the bot heals to full before its order goes on (CN24h), food or not
    bool rests = false;       // its rest to full runs
    bool piece = false;       // a meal runs, or it has a piece for what it lacks
    bool blocked = false;     // a state stops the meal (a hidden enemy, lost control, a crossing, a form)
    bool riderLeads = false;  // a person who rides leads it (one it rides with, RidesWith)
};

struct LeadFacts
{
    bool other = false;       // it has a master, not itself
    bool inReach = false;     // the bot may read it now (ReachRule::InReach: the same map and instance)
    bool followTrip = false;  // the follow code holds a trip to the master: the far state
};

// AX3b: whose mount the bot copies: a master beside it. Behind a follow trip, or from another map, the bot rides by its
// own rule, as one alone. The trip is what far means, so there is no distance here
inline bool RidesWith(LeadFacts const& facts) { return facts.other && facts.inReach && !facts.followTrip; }

// AX3 (AX.6): a meal is due. Without food nothing is due, and a bot a riding person leads stays mounted, else it loses
// its player
inline bool MealDue(MealFacts const& facts)
{
    return facts.healsFirst || (facts.rests && facts.piece && !facts.blocked && !facts.riderLeads);
}

// AX3: the one rule read before a mount (Policy) and of a bot that rides (LeavesSaddle): it stays on foot, or gets
// off, while a meal is due or a hurt friend waits for its heal
inline bool NeedsFeet(Facts const& facts) { return facts.meal || facts.patient; }

// Not in the air: the bot would fall
inline bool LeavesSaddle(Facts const& facts, bool rides, bool inAir) { return rides && !inAir && NeedsFeet(facts); }

// The rules in order: loot first (a running interaction, an open window or a corpse in reach: a mounted bot cannot
// open a corpse and rides out of reach before it looks for one, so it loots before it rides on: WT44), then the test
// constraint, then a carried load, then a healer's hurt member (KC31: a mounted bot casts no heal) or a meal
// (NeedsFeet), then the cooldown all spells share (PK8: it refuses every cast but not the mount, so a buff or a heal
// the bot wants more comes first; at most 1.5 s), then the trip's on-foot rule, and for a ground mount the near quest
// work (QC6; a flight is the route's choice). A fly leg asks with Kind::Flying: nomount stops it too (one rule,
// judgment call WT.40; a test that needs a flight sets no nomount)
inline Verdict Policy(Facts const& facts, Kind wanted)
{
    if (wanted == Kind::None)
        return {false, false, Kind::None, "none"};
    if (facts.lootInteraction || facts.lootWindow || facts.lootNear)
        return {false, true, Kind::None, "loot"};
    if (facts.noMount)
        return {false, false, Kind::None, "nomount"};
    if (facts.carrying)
        return {false, false, Kind::None, "carrying"};
    if (NeedsFeet(facts))
        return {false, true, Kind::None, facts.patient ? "patient" : "meal"};
    if (facts.cooling)
        return {false, true, Kind::None, "cooling"};
    if (facts.onFoot || (facts.nearWork && wanted == Kind::Ground))
        return {false, false, Kind::None, "on_foot"};
    return {true, false, wanted, "allowed"};
}

// A fly leg's try at the policy's verdict (MountToFly): Wait (the loot ends soon: uncounted, asked again; the leg's
// timeout bounds it), Settle (the bot moves or sits: it stops or stands up now, uncounted), Refused (a counted try that
// leaves the verdict's word for the fly_leg_failed row: nomount, on_foot), Cast (a counted try: off the ground mount,
// then the flyer)
enum class FlyTry : std::uint8_t
{
    Wait,
    Settle,
    Refused,
    Cast
};

inline FlyTry FlyTryOf(Verdict const& verdict, bool settled)
{
    if (verdict.waits)
        return FlyTry::Wait;
    if (!settled)
        return FlyTry::Settle;
    return verdict.allowed ? FlyTry::Cast : FlyTry::Refused;
}

// After a mount try that failed the mount action asks again only this much later: a bot whose casts keep failing would
// else stop at every check. One that is on foot meanwhile walks on
constexpr std::uint32_t RETRY_MS = 30000;

// failedAt: getMSTime of the last failed try, 0 for none
constexpr bool RetryDue(std::uint32_t failedAt, std::uint32_t now) { return !failedAt || now - failedAt >= RETRY_MS; }

// What the bot was doing at a try that started no cast
struct TryFacts
{
    bool stands = true;    // on its feet: a cast by a sitting bot only stands it up, or leaves it to its meal
    bool cooling = false;  // the global cooldown runs
    bool rides = false;    // a move that could not be stopped goes on (Steering::Refuses)
};

// Whether that try is a failure to wait after: not one a moment changes by itself
constexpr bool Failed(TryFacts const& facts) { return facts.stands && !facts.cooling && !facts.rides; }

// The mounts of one group, each asked once from a drawn start, until one's cast begins: the index, or count when none
template <typename CastOf>
std::size_t CastInTurn(std::size_t count, std::size_t start, CastOf const& cast)
{
    for (std::size_t i = 0; i < count; ++i)
        if (std::size_t const at = (start + i) % count; cast(at))
            return at;
    return count;
}

// How long the bot's own moves wait for a mount's cast: its time and a margin, at most HOLD_MAX_MS; 0 for an instant
constexpr std::uint32_t HOLD_MARGIN_MS = 500;
constexpr std::uint32_t HOLD_MAX_MS = 5000;

constexpr std::uint32_t HoldMs(std::uint32_t castMs)
{
    return castMs ? std::min(castMs + HOLD_MARGIN_MS, HOLD_MAX_MS) : 0;
}

inline char const* HowWord(How how)
{
    switch (how)
    {
        case How::Transport:
            return "transport";
        case How::Loot:
            return "loot";
        case How::Taxi:
            return "taxi";
        case How::Fly:
            return "fly";
        case How::Hearth:
            return "hearth";
        case How::Portal:
            return "portal";
        case How::Item:
            return "item";
        default:
            return "plain";
    }
}
}  // namespace MountRules

#endif
