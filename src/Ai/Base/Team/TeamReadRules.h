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
// commander (VA.2). The race says which side loses its next member first, the phase what the team does about it. The
// bot tells it a person in its team (TeamWords.h); no target, place or cooldown waits for it: such leans were tried
// and win nothing (hub, research/arena-teams/FINDINGS.md). All rules but one are symmetric: with the sides exchanged
// Push and Hold change places. The one is `alone`, which only the own side knows.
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
    float half = 0.5f;               // who has more health is no easy victim for the last one of a side
    // VA11: a push that no mate joins ends so soon, with a reading up to 1.2 s late within 5 s, and the next is not
    // tried for a while
    std::uint32_t followMs = 3750;
    std::uint32_t againMs = 15000;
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

// One player of a side as the reading bot sees it
struct Member
{
    bool alive = true;
    bool known = false;     // its seconds to live could be read
    float liveS = 0.0f;     // to its death as nobody helps it
    float health = 1.0f;    // its health share
    bool healer = false;    // as seen
    float heldS = 0.0f;     // out of control for at most so long, 0: free
    bool cutOff = false;    // no healer of its side can reach it
    bool defended = false;  // it shows an immunity or a full defence
    std::uint64_t unit = 0;
};

// A foe out of view: only what stays true of it is told. A healer out of view still counts as a healer
constexpr Member Unseen(std::uint64_t unit, bool alive, bool healer)
{
    Member member;
    member.unit = unit;
    member.alive = alive;
    member.healer = healer;
    return member;
}

struct Side
{
    std::array<Member, MEMBERS_MAX> members{};
    std::size_t count = 0;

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
    // A person is in the team, and no mate who could fights the enemy that is about to fall
    bool alone = false;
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

struct State
{
    Phase phase = Phase::Opening;
    std::uint32_t sinceMs = 0;
    std::uint64_t unit = 0;  // Push: the enemy, Hold: the own member the phase is about
    bool defended = false;   // that unit showed a full defence at the last reading
    std::size_t ownAlive = 0;
    std::size_t enemyDead = 0;
    bool alone = false;         // the push goes on without a mate
    std::uint32_t aloneMs = 0;  // since when
    bool given = false;         // a push was given up for want of a mate
    std::uint32_t givenMs = 0;  // when
    bool any = false;           // a reading was made
};

inline std::size_t Dead(Side const& side) { return side.count - side.Alive(); }

// The next state of the phase from the last one. A change waits until the phase is keepMs old, unless someone died, the
// unit it is about took a full defence or nobody follows a push
inline State PhaseOf(State const& last, Facts const& facts, std::uint32_t nowMs, Numbers const& numbers = {})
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

    auto const leads = [&race, &numbers](float edge, Next const& next, bool going)
    {
        return race.known && !next.defended && edge >= (going ? numbers.edgeOut : numbers.edgeIn) &&
               next.inS <= (going ? numbers.nearOutS : numbers.nearInS);
    };
    bool push = leads(race.edge, race.enemy, last.phase == Phase::Push);
    bool hold = leads(-race.edge, race.own, last.phase == Phase::Hold);
    push = push && !Outnumbered(facts.own, facts.enemy, numbers);
    hold = hold && !Outnumbered(facts.enemy, facts.own, numbers);

    // Nobody is left alone in a push: a mate who does not come ends it, and it is not tried again at once
    bool const alone = facts.alone && last.phase == Phase::Push;
    std::uint32_t const aloneMs = alone && last.alone ? last.aloneMs : nowMs;
    bool const left = alone && nowMs - aloneMs >= numbers.followMs;
    bool const barred = facts.alone && last.given && nowMs - last.givenMs < numbers.againMs;
    push = push && !left && !barred;

    bool const opening =
        last.phase == Phase::Opening && !death && (!facts.contact || facts.contactAgeMs < numbers.openingMs);
    Phase wanted = opening ? Phase::Opening : push ? Phase::Push : hold ? Phase::Hold : Phase::Even;
    // Nobody pushes on into a full defence, not even to change the victim within the same breath
    if (shell && wanted == last.phase)
        wanted = Phase::Even;
    bool const free =
        !last.any || death || shell || left || last.phase == Phase::Opening || nowMs - last.sinceMs >= numbers.keepMs;

    State next = last;
    next.any = true;
    next.ownAlive = ownAlive;
    next.enemyDead = enemyDead;
    if (!last.any || (wanted != last.phase && free))
    {
        next.phase = wanted;
        next.sinceMs = nowMs;
    }
    next.alone = facts.alone && next.phase == Phase::Push;
    next.aloneMs = aloneMs;
    if (left)
    {
        next.given = true;
        next.givenMs = nowMs;
    }
    else if (!facts.alone)
        next.given = false;
    next.unit = next.phase == Phase::Push ? race.enemy.unit : next.phase == Phase::Hold ? race.own.unit : 0;
    next.defended = false;
    Side const& now = next.phase == Phase::Push ? facts.enemy : facts.own;
    if (next.unit)
        for (Member const& member : now)
            next.defended = next.defended || (member.unit == next.unit && member.defended);
    return next;
}

}  // namespace TeamReadRules

#endif
