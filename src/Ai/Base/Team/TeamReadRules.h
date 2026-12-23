/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TEAMREADRULES_H
#define PLAYERBOTS_TEAMREADRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

// Arena team play (VA2): how a bot reads its team's fight against players, free of core objects so
// tests/team-read-selftest.cpp proves it. Each bot reads for itself from what a player could see; there is no
// commander (VA.2). The race says which side loses its next member first, the phase what the team does about it, the
// way what kind of team a side is. The reading only leans the choices that other rules own (LeanOf); no damage
// cooldown waits for it (VA.4). All rules are symmetric: with the sides exchanged Push and Hold change places.
namespace TeamReadRules
{
constexpr std::size_t MEMBERS_MAX = 5;

// All [E]; the margins start from what the fights showed (hub, research/arena-teams/VA1.md)
struct Numbers
{
    float horizonS = 30.0f;          // a death farther away than this counts as this far
    float helped = 3.0f;             // a unit whose healer is free lives so many times as long from then on
    float defenceS = 8.0f;           // a full defence puts a death off by this
    float edgeIn = 6.0f;             // the lead that starts a push or a hold
    float edgeOut = 2.0f;            // the lead under which it ends
    float nearInS = 8.0f;            // the death it is about is at most this far away when it starts
    float nearOutS = 12.0f;          // and when it goes on
    std::uint32_t openingMs = 5000;  // the opening lasts this long after the first contact
    std::uint32_t keepMs = 3000;     // a phase lasts so long at least, a death or a full defence aside
    std::uint32_t signsIn = 3;       // form Signs: so many of the four start a push
    float half = 0.5f;               // form Signs: a target above this is out of danger once its healer is free
    float third = 0.34f;             // form Signs: an own member below this without an answer stops a push
};

enum class Phase : std::uint8_t
{
    Opening,  // from the gates to the first contact and a few seconds more
    Even,
    Push,  // the enemy is about to lose a member first
    Hold   // the own side is
};

constexpr char const* PhaseName(Phase phase)
{
    switch (phase)
    {
        case Phase::Opening:
            return "opening";
        case Phase::Even:
            return "even";
        case Phase::Push:
            return "push";
        case Phase::Hold:
            return "hold";
    }
    return "even";
}

// Two readings of the same facts, compared by trial (VA6); one of them goes
enum class Form : std::uint8_t
{
    Race,  // the seconds each side has left
    Signs  // counted signs: a good moment has three of four
};

// One player of a side as the reading bot sees it
struct Member
{
    bool alive = true;
    bool known = false;          // its seconds to live could be read
    float liveS = 0.0f;          // to its death as nobody helps it
    float health = 1.0f;         // its health share
    bool healer = false;         // as seen
    float heldS = 0.0f;          // out of control for at most so long, 0: free
    bool cutOff = false;         // no healer of its side can reach it
    bool defended = false;       // it shows an immunity or a full defence
    bool spent = false;          // its breaker or its big defence is on the clock
    bool noBreaker = false;      // its breaker is on the clock: it cannot end the next control
    bool answers = false;        // it may have a defence, an immunity or an escape ready
    bool bursting = false;       // it shows a big damage cooldown, or a mate says so
    bool proc = false;           // it shows a proc that makes its next blow a strong one
    std::uint8_t reachedBy = 0;  // so many of the other side fight it in reach
    std::uint64_t unit = 0;
};

struct Side
{
    std::array<Member, MEMBERS_MAX> members{};
    std::size_t count = 0;
    std::size_t unseen = 0;  // more of them live that the bot was never shown: an arena tells how many are left

    void Add(Member const& member)
    {
        if (count < members.size())
            members[count++] = member;
    }
    Member const* begin() const { return members.data(); }
    Member const* end() const { return members.data() + count; }

    std::size_t Alive() const
    {
        return static_cast<std::size_t>(std::count_if(begin(), end(), [](Member const& m) { return m.alive; }));
    }
};

struct Facts
{
    Side own;
    Side enemy;                      // those the bot saw; one not seen yet is missing, never dead
    bool contact = false;            // blows were exchanged in this fight
    std::uint32_t contactAgeMs = 0;  // since the first of them
};

// The next death of a side
struct Next
{
    bool known = false;
    float inS = 0.0f;
    std::uint64_t unit = 0;
    bool defended = false;
};

// Seconds until a free healer of the side can help the member, the horizon when none can
inline float HelpInS(Side const& side, Member const& member, Numbers const& numbers)
{
    float soonest = numbers.horizonS;
    if (member.cutOff)
        return soonest;
    for (Member const& healer : side)
        if (healer.alive && healer.healer)
            soonest = std::min(soonest, std::max(healer.heldS, 0.0f));
    return soonest;
}

// The seconds a member has left with the help that comes in time: a held healer helps from the moment he is free
inline float LastsS(Side const& side, Member const& member, Numbers const& numbers)
{
    float const alone = std::max(member.liveS, 0.0f) + (member.defended ? numbers.defenceS : 0.0f);
    float const helpS = HelpInS(side, member, numbers);
    float const lasts = helpS < alone ? helpS + (alone - helpS) * numbers.helped : alone;
    return std::min(lasts, numbers.horizonS);
}

inline Next NextDeath(Side const& side, Numbers const& numbers)
{
    Next next;
    for (Member const& member : side)
    {
        if (!member.alive || !member.known)
            continue;
        float const lasts = LastsS(side, member, numbers);
        if (!next.known || lasts < next.inS)
            next = Next{true, lasts, member.unit, member.defended};
    }
    return next;
}

// The race for the next death. An unknown side is no lead for anyone
struct Race
{
    Next own;
    Next enemy;
    bool known = false;
    float edge = 0.0f;  // seconds; above 0: the enemy loses its next member first
};

inline Race RaceOf(Facts const& facts, Numbers const& numbers = {})
{
    Race race;
    race.own = NextDeath(facts.own, numbers);
    race.enemy = NextDeath(facts.enemy, numbers);
    race.known = race.own.known && race.enemy.known;
    race.edge = race.known ? race.own.inS - race.enemy.inS : 0.0f;
    return race;
}

// The last one of a side does not push into two or more healthy enemies
inline bool Outnumbered(Side const& side, Side const& other, Numbers const& numbers)
{
    return side.Alive() == 1 && std::count_if(other.begin(), other.end(), [&numbers](Member const& m)
                                              { return m.alive && m.health > numbers.half; }) >= 2;
}

// What the attacker's best moment on one victim has: its answers are gone, its healers cannot help, two of the
// attackers burst, two reach it
inline std::uint32_t SignsOn(Side const& attacker, Side const& victims, Member const& victim)
{
    bool const helpless = victim.cutOff || std::none_of(victims.begin(), victims.end(), [](Member const& m)
                                                        { return m.alive && m.healer && m.heldS <= 0.0f; });
    auto const bursting =
        std::count_if(attacker.begin(), attacker.end(), [](Member const& m) { return m.alive && m.bursting; });
    return (victim.spent ? 1u : 0u) + (helpless ? 1u : 0u) + (bursting >= 2 ? 1u : 0u) +
           (victim.reachedBy >= 2 ? 1u : 0u);
}

// What stops an attack on a victim at once: it is defended, it is helped again while above half, or one of the
// attacker's own is nearly dead without an answer
inline bool StopSign(Side const& attacker, Side const& victims, Member const& victim, Numbers const& numbers)
{
    bool const helped = !victim.cutOff && std::any_of(victims.begin(), victims.end(), [](Member const& m)
                                                      { return m.alive && m.healer && m.heldS <= 0.0f; });
    bool const open = std::any_of(attacker.begin(), attacker.end(), [&numbers](Member const& m)
                                  { return m.alive && m.health < numbers.third && m.spent && !m.defended; });
    return victim.defended || (helped && victim.health > numbers.half) || open;
}

// Whether the attacker has its moment now; `going`: it is pushing already and only a stop sign or two lost signs end it
inline bool MomentOf(Side const& attacker, Side const& victims, bool going, Numbers const& numbers)
{
    std::uint32_t const least = going && numbers.signsIn > 1 ? numbers.signsIn - 1 : numbers.signsIn;
    return std::any_of(victims.begin(), victims.end(),
                       [&](Member const& victim)
                       {
                           return victim.alive && victim.known && SignsOn(attacker, victims, victim) >= least &&
                                  !StopSign(attacker, victims, victim, numbers);
                       });
}

struct State
{
    Phase phase = Phase::Opening;
    std::uint32_t sinceMs = 0;
    std::uint64_t unit = 0;  // Push: the enemy, Hold: the own member the phase is about
    bool defended = false;   // that unit showed a full defence at the last reading
    std::size_t ownAlive = 0;
    std::size_t enemyDead = 0;
    bool any = false;  // a reading was made
};

inline std::size_t Dead(Side const& side) { return side.count - side.Alive(); }

// The next state of the phase from the last one. A change waits until the phase is keepMs old, unless someone died or
// the unit it is about took a full defence
inline State PhaseOf(State const& last, Facts const& facts, std::uint32_t nowMs, Form form = Form::Race,
                     Numbers const& numbers = {})
{
    Race const race = RaceOf(facts, numbers);
    std::size_t const ownAlive = facts.own.Alive();
    std::size_t const enemyDead = Dead(facts.enemy);
    bool const death = last.any && (ownAlive != last.ownAlive || enemyDead != last.enemyDead);

    Side const& about = last.phase == Phase::Push ? facts.enemy : facts.own;
    bool defended = false;
    if (last.phase == Phase::Push || last.phase == Phase::Hold)
        for (Member const& member : about)
            defended = defended || (member.unit == last.unit && member.alive && member.defended);
    bool const shell = defended && !last.defended;

    bool push = false;
    bool hold = false;
    if (form == Form::Race)
    {
        auto const leads = [&race, &numbers](float edge, Next const& next, bool going)
        {
            return race.known && !next.defended && edge >= (going ? numbers.edgeOut : numbers.edgeIn) &&
                   next.inS <= (going ? numbers.nearOutS : numbers.nearInS);
        };
        push = leads(race.edge, race.enemy, last.phase == Phase::Push);
        hold = leads(-race.edge, race.own, last.phase == Phase::Hold);
    }
    else
    {
        bool const ours = MomentOf(facts.own, facts.enemy, last.phase == Phase::Push, numbers);
        bool const theirs = MomentOf(facts.enemy, facts.own, last.phase == Phase::Hold, numbers);
        push = ours && !theirs;
        hold = theirs && !ours;
    }
    push = push && !Outnumbered(facts.own, facts.enemy, numbers);
    hold = hold && !Outnumbered(facts.enemy, facts.own, numbers);

    bool const opening =
        last.phase == Phase::Opening && !death && (!facts.contact || facts.contactAgeMs < numbers.openingMs);
    Phase wanted = opening ? Phase::Opening : push ? Phase::Push : hold ? Phase::Hold : Phase::Even;
    // Nobody pushes on into a full defence, not even to change the victim within the same breath
    if (shell && wanted == last.phase)
        wanted = Phase::Even;
    bool const free =
        !last.any || death || shell || last.phase == Phase::Opening || nowMs - last.sinceMs >= numbers.keepMs;

    State next = last;
    next.any = true;
    next.ownAlive = ownAlive;
    next.enemyDead = enemyDead;
    if (!last.any || (wanted != last.phase && free))
    {
        next.phase = wanted;
        next.sinceMs = nowMs;
    }
    next.unit = next.phase == Phase::Push ? race.enemy.unit : next.phase == Phase::Hold ? race.own.unit : 0;
    next.defended = false;
    Side const& now = next.phase == Phase::Push ? facts.enemy : facts.own;
    if (next.unit)
        for (Member const& member : now)
            next.defended = next.defended || (member.unit == next.unit && member.defended);
    return next;
}

// What a player's class can bring to its side's way, its role as seen. All [E] (team-compositions.md 1)
struct Brings
{
    float burst = 0.0f;    // damage at once
    float control = 0.0f;  // control on a healer
    float lasting = 0.0f;  // how long it holds out
};

constexpr Brings BringsOf(std::uint8_t playerClass, bool healer)
{
    Brings brings;
    switch (playerClass)
    {
        case 1:  // warrior
            brings = {0.7f, 0.3f, 0.5f};
            break;
        case 2:  // paladin
            brings = {0.8f, 0.5f, 0.6f};
            break;
        case 3:  // hunter
            brings = {0.6f, 0.7f, 0.5f};
            break;
        case 4:  // rogue
            brings = {0.7f, 1.0f, 0.3f};
            break;
        case 5:  // priest
            brings = {0.5f, 0.7f, 0.6f};
            break;
        case 6:  // death knight
            brings = {0.6f, 0.3f, 0.7f};
            break;
        case 7:  // shaman
            brings = {0.9f, 0.5f, 0.4f};
            break;
        case 8:  // mage
            brings = {0.8f, 1.0f, 0.4f};
            break;
        case 9:  // warlock
            brings = {0.5f, 0.8f, 0.8f};
            break;
        case 11:  // druid
            brings = {0.6f, 0.7f, 0.6f};
            break;
        default:
            return brings;
    }
    if (healer)
    {
        brings.burst = 0.0f;
        brings.lasting = 1.0f;
    }
    return brings;
}

// What kind of team a side is: means over the players seen, 0 to 1, and how much of the side was seen
struct Way
{
    float burst = 0.0f;
    float control = 0.0f;
    float lasting = 0.0f;
    float known = 0.0f;  // 0: nothing seen, the rest says nothing
};

class WayCount
{
public:
    void Add(std::uint8_t playerClass, bool healer)
    {
        Brings const brings = BringsOf(playerClass, healer);
        _sum.burst += brings.burst;
        _sum.control += brings.control;
        _sum.lasting += brings.lasting;
        ++_count;
    }

    // expected: the players the side has, from the arena's size
    Way Of(std::size_t expected) const
    {
        if (!_count)
            return {};
        float const count = static_cast<float>(_count);
        return {_sum.burst / count, _sum.control / count, _sum.lasting / count,
                std::min(1.0f, count / static_cast<float>(std::max<std::size_t>(expected, 1)))};
    }

private:
    Brings _sum;
    std::size_t _count = 0;
};

// What the owners of the choices read, 0 to 1 each; an owner multiplies it with a weight of his own
struct Lean
{
    float together = 0.0f;  // stay with the mates' target
    float freeze = 0.0f;    // hold their healer
    float peel = 0.0f;      // take them off our weakest
    float forward = 0.0f;   // out of hiding
    float back = 0.0f;      // near the healer, into shelter
    float spare = 0.0f;     // spend answers one by one, drain

    bool operator==(Lean const&) const = default;
};

// VA7 may let the ways in; a lean is what the phase asks for
constexpr Lean LeanOf(Phase phase)
{
    switch (phase)
    {
        case Phase::Opening:
            return {.together = 1.0f};
        case Phase::Push:
            return {.together = 1.0f, .freeze = 1.0f, .forward = 1.0f};
        case Phase::Hold:
            return {.peel = 1.0f, .back = 1.0f, .spare = 1.0f};
        case Phase::Even:
            break;
    }
    return {};
}
}  // namespace TeamReadRules

#endif
