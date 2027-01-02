/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SETUPRULES_H
#define PLAYERBOTS_SETUPRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "TeamReadRules.h"

// The prepared kill of two against two with one enemy healer (PvP round 2, VZ15), free of core objects so
// tests/setup-rules-selftest.cpp proves it: when the enemy healer is to be held and which of the two does it. The
// victim is always the healer's partner. There is no commander: each bot answers for itself from its own view, and the
// mate's goal to hold (GroupClaims::Intent::Hold) outranks what the bot computed. A caller writes that goal in the same
// update in which it gets a moment it acts on, and ends it with every other answer and when its control has landed.
//
// What a bot may know. Of an enemy: TeamReadRules::Member, nothing of its cooldowns or its mana. Of the mate: the tools
// of its class and spec, and that one is not ready after the bot saw it go out.
namespace SetupRules
{
using TeamReadRules::Member;

constexpr std::size_t PAIR = 2;
constexpr std::size_t CONTROLS_MAX = 8;
constexpr float NEVER_S = std::numeric_limits<float>::max();

// All [E]
struct Numbers
{
    float longS = 4.0f;  // a hold of this length is worth a set-up
    float nextS = 2.0f;  // and of this length, to go on with one
    float soonS = 5.0f;  // a control ready in this time decides already who is fought
    // A good moment: the victim has less health than this, or a big cooldown went out on it so long ago at most. The
    // second number of each holds for a set-up that runs
    float lowIn = TeamReadRules::Numbers{}.half;
    float lowOut = 0.7f;
    float burstInS = 5.0f;
    float burstOutS = 10.0f;
    float openingS = static_cast<float>(TeamReadRules::Numbers{}.openingMs) / 1000.0f;
    // One of the own team is about to die
    float danger = 0.35f;
    float dangerS = 4.0f;
    float healerMana = 0.15f;  // a healer with less holds nobody
    float healerWalk = 20.0f;  // yards
    float dealerWalk = 10.0f;  // he strikes nobody on the way
    float corner = 5.0f;       // yards to go at least when the healer is out of sight
    float runYards = 7.0f;     // a second
    float handS = 0.7f;        // a press comes so long after its reason
};

// The numbers of a team in which nobody walks for the hold
constexpr Numbers InReach()
{
    Numbers numbers;
    numbers.healerWalk = numbers.dealerWalk = 0.0f;
    return numbers;
}

struct Control
{
    std::uint8_t row = 0;  // the caller's name for it
    float lengthS = 0.0f;  // on the enemy healer, after the diminishing returns the bot knows of
    float reach = 0.0f;    // yards
    float castS = 0.0f;
    float readyS = 0.0f;  // until it can be pressed, 0: now
};

// One of the own two
struct Own
{
    Member member;              // heldS is read for a dealer too
    bool attacked = false;      // an enemy strikes it
    bool person = false;        // nobody computes what a person will do
    bool goes = false;          // its goal to hold the enemy healer is up
    bool sees = true;           // the enemy healer is in its sight
    float mana = 1.0f;          // share; 1 for a class without mana
    float burstAgeS = NEVER_S;  // since its last big cooldown
    float yards = 0.0f;         // to the enemy healer
    std::uint64_t fights = 0;
    std::array<Control, CONTROLS_MAX> controls{};
    std::size_t count = 0;

    void Add(Control const& control)
    {
        if (count < controls.size())
            controls[count++] = control;
    }
};

struct Facts
{
    std::array<Own, PAIR> own{};
    std::array<Member, PAIR> enemy{};
    std::size_t ownCount = 0;  // the sizes of the teams, the dead counted
    std::size_t enemyCount = 0;
    float contactAgeS = -1.0f;  // since the first blow, below 0: none yet
    bool thought = true;        // the reader's draw for this set-up (DrawKey)
};

enum class Moment : std::uint8_t
{
    None,
    Partner,   // the partner is the one to fight: there is a long control for his healer, or soon
    HoldNow,   // the healer is to be held, by the one who reads this
    HoldNext,  // his hold ends about when this one's control lands
    Strike,    // he is held: everybody on the partner
    Over       // a set-up ran and is no more
};

constexpr std::size_t NO_CONTROL = CONTROLS_MAX;

struct Call
{
    Moment moment = Moment::None;
    std::uint64_t victim = 0;
    std::uint64_t healer = 0;
    std::size_t control = NO_CONTROL;  // HoldNow, HoldNext: an index of the reader's controls
    float walk = 0.0f;                 // and the yards to go for it
};

constexpr char const* MomentName(Moment moment)
{
    switch (moment)
    {
        case Moment::None:
            return "none";
        case Moment::Partner:
            return "partner";
        case Moment::HoldNow:
            return "hold now";
        case Moment::HoldNext:
            return "hold next";
        case Moment::Strike:
            return "strike";
        case Moment::Over:
            return "over";
    }
    return "none";
}

// How far from edge to edge a control reaches. One round the bot itself counts from its middle to an enemy player's
// (Spell.cpp, WorldObjectSpellAreaTargetCheck), so the two bodies lie within its radius
constexpr float ReachFrom(float reach, bool round, float bodies)
{
    return round ? std::max(reach - bodies, 0.0f) : reach;
}

// A set-up is drawn once for each healer and stretch of time
constexpr std::uint32_t DRAW_MS = 10000;
constexpr std::uint64_t DrawKey(std::uint32_t healerCounter, std::uint32_t nowMs)
{
    return static_cast<std::uint64_t>(healerCounter) << 32 | nowMs / DRAW_MS;
}

// Whether a control that a shapeshift form forbids is there all the same: a healing druid leaves the tree of life for
// Cyclone, when it is the set-up's tool and the part is his, and for nothing else
constexpr bool LeavesForm(bool tree, bool cyclone, bool part, bool key) { return tree && cyclone && part && key; }

// Whether the healer is held: the others strike his partner, also when the own control could follow
constexpr bool HoldRuns(Moment moment) { return moment == Moment::Strike || moment == Moment::HoldNext; }

// A healer while its team's hold runs (HoldRuns)
struct Striker
{
    float worst = 1.0f;       // health of the one of its team who needs a heal most
    float medium = 0.65f;     // the line under which that one comes first
    float mana = 0.0f;        // points
    float healCost = 0.0f;    // of its main heal
    float healsAfter = 2.0f;  // so many it keeps the mana for [E]
};

// Whether the healer strikes its partner. A strike costs no more than a heal
constexpr bool StrikesAlong(Striker const& striker)
{
    return striker.worst >= striker.medium && striker.mana >= (striker.healsAfter + 1.0f) * striker.healCost;
}

inline bool InDanger(Own const& own, Numbers const& numbers)
{
    return own.attacked &&
           (own.member.health < numbers.danger || (own.member.known && own.member.liveS < numbers.dangerS));
}

struct Way
{
    std::size_t control = NO_CONTROL;
    float walk = 0.0f;
    float landS = 0.0f;  // until the control lands
};

// The control that lands on the healer first, the longer one of two equals. Nobody waits for a cooldown in HoldNow:
// waitS is 0 there, and what comes ready on the way counts
inline Way WayOf(Own const& own, float minS, float waitS, Numbers const& numbers)
{
    Way best;
    bool const spent = own.member.healer && own.mana < numbers.healerMana;
    if (!own.member.alive || own.member.heldS > 0.0f || spent)
        return best;
    float const most = own.member.healer ? numbers.healerWalk : numbers.dealerWalk;
    for (std::size_t i = 0; i < own.count; ++i)
    {
        Control const& control = own.controls[i];
        float const walk = std::max(own.yards - control.reach, own.sees ? 0.0f : numbers.corner);
        float const walkS = std::max(walk, 0.0f) / numbers.runYards;
        if (control.lengthS < minS || walk > most || control.readyS > std::max(waitS, walkS))
            continue;
        Way const way{i, std::max(walk, 0.0f), std::max(walkS, control.readyS) + control.castS};
        if (best.control == NO_CONTROL || way.landS < best.landS ||
            (way.landS == best.landS && control.lengthS > own.controls[best.control].lengthS))
            best = way;
    }
    return best;
}

// Whose part the hold is, PAIR: nobody's. A goal that is up comes first, so two views never send both; then who has the
// healer in reach, then the shorter way, the earlier landing and the lower id
inline std::size_t PartOf(Facts const& facts, std::array<Way, PAIR> const& ways)
{
    std::size_t part = PAIR;
    for (std::size_t i = 0; i < PAIR; ++i)
        if (facts.own[i].goes && (part == PAIR || facts.own[i].member.unit < facts.own[part].member.unit))
            part = i;
    if (part != PAIR)
        return part;
    for (std::size_t i = 0; i < PAIR; ++i)
    {
        if (ways[i].control == NO_CONTROL || facts.own[i].person)
            continue;
        if (part == PAIR || ways[i].walk < ways[part].walk ||
            (ways[i].walk == ways[part].walk &&
             (ways[i].landS < ways[part].landS ||
              (ways[i].landS == ways[part].landS && facts.own[i].member.unit < facts.own[part].member.unit))))
            part = i;
    }
    return part;
}

// Whether a hold pays now
inline bool IsGood(Facts const& facts, Member const& victim, bool running, Numbers const& numbers)
{
    if (victim.health < (running ? numbers.lowOut : numbers.lowIn))
        return true;
    float const age = running ? numbers.burstOutS : numbers.burstInS;
    return std::any_of(facts.own.begin(), facts.own.end(),
                       [&victim, age](Own const& own) { return own.fights == victim.unit && own.burstAgeS <= age; });
}

// What the bot at `self` of the own two does for the set-up
inline Call Evaluate(Facts const& facts, std::size_t self, Numbers const& numbers = {})
{
    Call call;
    if (facts.ownCount != PAIR || facts.enemyCount != PAIR || facts.enemy[0].healer == facts.enemy[1].healer)
        return call;

    Member const& healer = facts.enemy[facts.enemy[0].healer ? 0 : 1];
    Member const& victim = facts.enemy[facts.enemy[0].healer ? 1 : 0];
    bool const going = facts.own[0].goes || facts.own[1].goes;
    bool const lost = !healer.alive || !victim.alive || victim.defended ||
                      std::any_of(facts.own.begin(), facts.own.end(),
                                  [&numbers](Own const& own) { return !own.member.alive || InDanger(own, numbers); });
    bool const held = healer.heldS > 0.0f;
    call.moment = going ? Moment::Over : Moment::None;
    if (lost || !facts.thought || facts.contactAgeS < 0.0f)
        return call;

    bool const good = facts.contactAgeS >= numbers.openingS && IsGood(facts, victim, going || held, numbers);
    std::array<Way, PAIR> ways;
    for (std::size_t i = 0; i < PAIR; ++i)
        ways[i] = healer.defended ? Way{} : WayOf(facts.own[i], held ? numbers.nextS : numbers.longS, 0.0f, numbers);
    std::size_t const part = PartOf(facts, ways);
    Way const& way = ways[self];
    bool const mine = part == self && way.control != NO_CONTROL;

    Call acts;
    acts.victim = victim.unit;
    acts.healer = healer.unit;
    // Nobody breaks the hold: a dealer who fights the healer turns first
    bool const open = std::none_of(facts.own.begin(), facts.own.end(), [&healer](Own const& own)
                                   { return !own.member.healer && own.fights == healer.unit; });
    if (held)
    {
        bool const next = good && mine && open && healer.heldS <= way.landS + numbers.handS;
        acts.moment = next ? Moment::HoldNext : Moment::Strike;
    }
    else
    {
        bool const soon =
            std::any_of(facts.own.begin(), facts.own.end(), [&numbers](Own const& own)
                        { return WayOf(own, numbers.longS, numbers.soonS, numbers).control != NO_CONTROL; });
        if (good && mine && open)
            acts.moment = Moment::HoldNow;
        else if (!healer.defended && (soon || going))
            acts.moment = Moment::Partner;
        else
            return call;
    }
    if (acts.moment == Moment::HoldNow || acts.moment == Moment::HoldNext)
    {
        acts.control = way.control;
        acts.walk = way.walk;
    }
    return acts;
}
}  // namespace SetupRules

#endif
