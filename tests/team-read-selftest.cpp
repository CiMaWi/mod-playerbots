/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Arena team play VA2 (TeamReadRules.h): the race, the phase in both forms and the leans. Random fights prove what must
// always hold (exchanged sides give exchanged phases, no change within keepMs without a death or a full defence, no
// push without a known time to live), written fights prove the phases the plan names.

#include <cmath>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>

#include "TeamReadRules.h"

using namespace TeamReadRules;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}

constexpr Form FORMS[] = {Form::Race, Form::Signs};

Member Unit(std::uint64_t id, float liveS, float health = 1.0f)
{
    Member member;
    member.unit = id;
    member.known = true;
    member.liveS = liveS;
    member.health = health;
    return member;
}

Member Healer(std::uint64_t id, float liveS, float heldS = 0.0f)
{
    Member member = Unit(id, liveS);
    member.healer = true;
    member.heldS = heldS;
    return member;
}

Facts Fight(std::initializer_list<Member> own, std::initializer_list<Member> enemy)
{
    Facts facts;
    for (Member const& member : own)
        facts.own.Add(member);
    for (Member const& member : enemy)
        facts.enemy.Add(member);
    facts.contact = true;
    facts.contactAgeMs = 60000;
    return facts;
}

Facts Mirrored(Facts const& facts)
{
    Facts other = facts;
    std::swap(other.own, other.enemy);
    return other;
}

Phase Mirrored(Phase phase) { return phase == Phase::Push ? Phase::Hold : phase == Phase::Hold ? Phase::Push : phase; }

// A state in the middle of a fight, older than any keeping
State Running(Facts const& facts, Phase phase = Phase::Even, std::uint64_t unit = 0)
{
    State state;
    state.any = true;
    state.phase = phase;
    state.unit = unit;
    state.ownAlive = facts.own.Alive();
    state.enemyDead = Dead(facts.enemy);
    return state;
}

constexpr std::uint32_t LATER = 100000;

Phase Of(Facts const& facts, Form form = Form::Race) { return PhaseOf(Running(facts), facts, LATER, form).phase; }

void RaceCases()
{
    Numbers const n;
    Side side;
    side.Add(Unit(1, 4.0f));
    Check(std::fabs(NextDeath(side, n).inS - 4.0f) < 0.01f, "race: nobody helps");
    side.Add(Healer(2, 30.0f));
    Check(std::fabs(NextDeath(side, n).inS - 12.0f) < 0.01f, "race: a free healer helps from now on");
    side.members[1].heldS = 2.0f;
    Check(std::fabs(NextDeath(side, n).inS - 8.0f) < 0.01f, "race: a held healer helps from his end on");
    side.members[1].heldS = 5.0f;
    Check(std::fabs(NextDeath(side, n).inS - 4.0f) < 0.01f, "race: a healer held past the death does not help");
    side.members[1].heldS = 0.0f;
    side.members[0].cutOff = true;
    Check(std::fabs(NextDeath(side, n).inS - 4.0f) < 0.01f, "race: a healer who cannot reach it does not help");
    side.members[0].alive = false;
    Check(NextDeath(side, n).unit == 2, "race: the dead lose no race");
    side.members[1].known = false;
    Check(!NextDeath(side, n).known, "race: nothing known, no next death");

    Side unseen;
    unseen.Add(Unit(1, 4));
    unseen.Add(Unseen(2, true, true));
    Check(std::fabs(NextDeath(unseen, n).inS - 12.0f) < 0.01f, "race: a healer out of view still helps");
    unseen.members[1] = Unseen(2, false, true);
    Check(std::fabs(NextDeath(unseen, n).inS - 4.0f) < 0.01f && Dead(unseen) == 1, "race: who left counts as dead");
}

void PhaseCases()
{
    Numbers const n;
    // a lead over a free healer needs a target nearly dead
    Check(Of(Fight({Unit(1, 30), Healer(2, 30)}, {Unit(3, 10), Healer(4, 30)})) == Phase::Even,
          "phase: ten seconds under a free healer are no push");
    Facts const held = Fight({Unit(1, 30), Healer(2, 30)}, {Unit(3, 6), Healer(4, 30, 6)});
    Check(Of(held) == Phase::Push, "phase: the same healer held is one");
    Facts freed = held;
    freed.enemy.members[1].heldS = 0.0f;
    freed.enemy.members[0].liveS = 8.0f;
    State push = Running(held, Phase::Push, 3);
    push.sinceMs = LATER - n.keepMs;
    Check(PhaseOf(push, freed, LATER).phase == Phase::Even, "phase: a freed healer ends a push");

    Facts shell = held;
    shell.enemy.members[0].defended = true;
    push.sinceMs = LATER - 500;
    State const stopped = PhaseOf(push, shell, LATER);
    Check(stopped.phase == Phase::Even && stopped.sinceMs == LATER, "phase: a full defence ends a push at once");
    Check(PhaseOf(push, freed, LATER).phase == Phase::Push, "phase: a freed healer waits for the keeping");

    Facts unknown = held;
    for (std::size_t i = 0; i < unknown.enemy.count; ++i)
        unknown.enemy.members[i].known = false;
    for (Form form : FORMS)
        Check(Of(unknown, form) != Phase::Push, "phase: unknown times to live start no push");

    Facts const lone = Fight({Unit(1, 30)}, {Unit(3, 5, 0.9f), Unit(4, 30, 0.9f)});
    Check(Of(lone) != Phase::Push, "phase: the last one does not push into two healthy enemies");
    Check(Of(Fight({Unit(1, 30)}, {Unit(3, 5, 0.3f), Unit(4, 30, 0.9f)})) == Phase::Push,
          "phase: but into one healthy and one nearly dead");

    // the opening
    Facts gates = Fight({Unit(1, 30), Healer(2, 30)}, {});
    gates.contact = false;
    gates.contactAgeMs = 0;
    State state;
    state = PhaseOf(state, gates, 1000);
    Check(state.phase == Phase::Opening, "opening: at the gates");
    state = PhaseOf(state, gates, 60000);
    Check(state.phase == Phase::Opening, "opening: until the contact, however long it takes");
    Facts first = Fight({Unit(1, 30), Healer(2, 30)}, {Unit(3, 30), Healer(4, 30)});
    first.contactAgeMs = n.openingMs - 1;
    state = PhaseOf(state, first, 61000);
    Check(state.phase == Phase::Opening, "opening: and a few seconds more");
    first.contactAgeMs = n.openingMs;
    Check(PhaseOf(state, first, 62000).phase == Phase::Even, "opening: then it is over");
    first.contactAgeMs = 100;
    first.enemy.members[0].alive = false;
    Check(PhaseOf(state, first, 62000).phase != Phase::Opening, "opening: a death ends it");

    // the signs: three of the four
    Facts signs = Fight({Unit(1, 30), Unit(2, 30)}, {Unit(3, 20, 0.8f), Healer(4, 30, 3)});
    signs.enemy.members[0].reachedBy = 2;
    Check(Of(signs, Form::Signs) == Phase::Even, "signs: two of four are no push");
    signs.enemy.members[0].spent = true;
    Check(Of(signs, Form::Signs) == Phase::Push, "signs: three are");
    signs.enemy.members[0].defended = true;
    Check(Of(signs, Form::Signs) == Phase::Even, "signs: not into a defence");
    signs.enemy.members[0].defended = false;
    signs.own.members[1].health = 0.2f;
    signs.own.members[1].spent = true;
    Check(Of(signs, Form::Signs) == Phase::Even, "signs: not with an own member open");
}

// The written fights of team-compositions.md 5.3
void WrittenFights()
{
    // rogue, mage, priest against mage, elemental and restoration shaman
    Facts wizards = Fight({Unit(1, 30), Unit(2, 30), Healer(3, 30)}, {Unit(4, 30), Unit(5, 30), Healer(6, 7)});
    Check(Of(wizards) == Phase::Even, "wizards: the free healer mends himself");
    wizards.enemy.members[2].heldS = 7.0f;
    Check(Of(wizards) == Phase::Push, "wizards: opened on and held, he is the push");
    Facts open = Fight({Unit(1, 30), Unit(2, 30), Healer(3, 5, 5)}, {Unit(4, 30), Unit(5, 30), Healer(6, 30)});
    Check(Of(open) == Phase::Hold, "wizards: standing together in the open is a hold");

    // against warrior, knight, paladin: the paladin is held, the warrior opened on, then the knight
    Facts melee = Fight({Unit(1, 30), Unit(2, 30), Healer(3, 30)}, {Unit(4, 8), Unit(5, 30), Healer(6, 30, 8)});
    Check(Of(melee) == Phase::Push, "melee: the opening on the warrior");
    Facts knight = Fight({Unit(1, 30), Unit(2, 30), Healer(3, 30)}, {Unit(4, 30), Unit(5, 6), Healer(6, 30, 8)});
    knight.enemy.members[1].defended = true;
    Check(PhaseOf(Running(knight, Phase::Push, 5), knight, LATER).phase == Phase::Even, "melee: not into the shell");
    knight.enemy.members[1].defended = false;
    Check(Of(knight) == Phase::Push, "melee: when the shell is down");

    // the mirror: the second wave of control decides
    Facts mirror = Fight({Unit(1, 15), Unit(2, 30), Healer(3, 30)}, {Unit(4, 15), Unit(5, 30), Healer(6, 30)});
    Check(Of(mirror) == Phase::Even, "mirror: even");
    Facts wave = mirror;
    wave.enemy.members[2].heldS = 6.0f;
    wave.enemy.members[0].liveS = 6.0f;
    Check(Of(wave) == Phase::Push && Of(Mirrored(wave)) == Phase::Hold, "mirror: the second wave decides");

    // the beast hunter's window: outlasted, then the shaman
    Facts window = Fight({Unit(1, 5), Unit(2, 30), Healer(3, 30, 4)}, {Unit(4, 30), Unit(5, 25), Healer(6, 30)});
    Check(Of(window) == Phase::Hold, "window: outlast it");
    Facts after = Fight({Unit(1, 30), Unit(2, 30), Healer(3, 30)}, {Unit(4, 30), Unit(5, 6), Healer(6, 30, 5)});
    Check(Of(after) == Phase::Push, "window: then the shaman");
}

// The generator's own draws, which every library makes alike
struct Draw
{
    std::mt19937 generator;

    std::uint32_t Below(std::uint32_t bound) { return generator() % bound; }
};

Side RandomSide(Draw& random, std::uint64_t firstUnit, std::size_t count)
{
    Side side;
    for (std::size_t i = 0; i < count; ++i)
    {
        Member member = Unit(firstUnit + i, 0.1f * static_cast<float>(random.Below(400)));
        member.health = 0.01f * static_cast<float>(1 + random.Below(100));
        member.alive = random.Below(6) != 0;
        member.known = random.Below(8) != 0;
        member.healer = random.Below(3) == 0;
        member.heldS = random.Below(3) == 0 ? static_cast<float>(random.Below(9)) : 0.0f;
        member.cutOff = random.Below(5) == 0;
        member.defended = random.Below(7) == 0;
        member.spent = random.Below(2) == 0;
        member.bursting = random.Below(3) == 0;
        member.reachedBy = static_cast<std::uint8_t>(random.Below(4));
        side.Add(member);
    }
    return side;
}

void RandomFights()
{
    Numbers const n;
    Draw random{std::mt19937(20261223)};
    bool mirrored = true;
    bool kept = true;
    bool blind = true;
    bool lone = true;
    bool shelled = true;
    int seen[4] = {};
    for (Form form : FORMS)
        for (int fight = 0; fight < 20000; ++fight)
        {
            State ours;
            State theirs;
            std::size_t const size = 2 + random.Below(4);
            std::uint32_t now = 4294960000u + random.Below(20000);  // over the clock's wrap in part
            for (int step = 0; step < 12; ++step, now += 500)
            {
                Facts facts;
                facts.own = RandomSide(random, 10, size);
                facts.enemy = RandomSide(random, 20, size);
                facts.contact = step > 1;
                facts.contactAgeMs = step > 1 ? (step - 2) * 1000 : 0;
                State const last = ours;
                ours = PhaseOf(ours, facts, now, form, n);
                theirs = PhaseOf(theirs, Mirrored(facts), now, form, n);
                ++seen[static_cast<int>(ours.phase)];
                mirrored = mirrored && theirs.phase == Mirrored(ours.phase);

                bool const changed = last.any && ours.phase != last.phase;
                bool const death =
                    last.any && (facts.own.Alive() != last.ownAlive || Dead(facts.enemy) != last.enemyDead);
                bool shell = false;
                for (Member const& m : last.phase == Phase::Push ? facts.enemy : facts.own)
                    shell = shell || (m.unit == last.unit && m.alive && m.defended && !last.defended);
                if (changed && !death && !shell && last.phase != Phase::Opening)
                    kept = kept && now - last.sinceMs >= n.keepMs;
                bool const entered = ours.phase == Phase::Push && changed;
                if (last.phase == Phase::Push && shell)
                    shelled = shelled && ours.phase != Phase::Push;
                if (entered)
                {
                    blind = blind && std::any_of(facts.enemy.begin(), facts.enemy.end(),
                                                 [](Member const& m) { return m.alive && m.known; });
                    lone = lone && !Outnumbered(facts.own, facts.enemy, n);
                }
            }
        }
    Check(mirrored, "random: exchanged sides give exchanged phases");
    Check(kept, "random: no change within the keeping without a death or a full defence");
    Check(blind, "random: no push starts on unknown times to live");
    Check(lone, "random: the last one never starts a push into two healthy enemies");
    Check(shelled, "random: a full defence on the target ends a push at once");
    Check(seen[0] > 1000 && seen[1] > 1000 && seen[2] > 1000 && seen[3] > 1000, "random: every phase occurs");
}

void Leans()
{
    Check(LeanOf(Phase::Even) == Lean{}, "lean: even asks for nothing");
    Lean const push = LeanOf(Phase::Push);
    Lean const hold = LeanOf(Phase::Hold);
    Check(push.together > 0 && push.freeze > 0 && push.forward > 0 && push.peel == 0 && push.back == 0,
          "lean: a push goes forward");
    Check(hold.peel > 0 && hold.back > 0 && hold.spare > 0 && hold.together == 0 && hold.forward == 0,
          "lean: a hold goes back");
    Check(LeanOf(Phase::Opening).together > 0, "lean: the opening is one");
}

void Ways()
{
    WayCount none;
    Check(none.Of(3).known == 0.0f, "way: nothing seen says nothing");
    WayCount setUp;
    setUp.Add(4, false);
    setUp.Add(8, false);
    setUp.Add(5, true);
    WayCount rough;
    rough.Add(1, false);
    rough.Add(6, false);
    rough.Add(2, true);
    Check(setUp.Of(3).control > rough.Of(3).control && setUp.Of(3).lasting < rough.Of(3).lasting,
          "way: a team of set-ups controls more and lasts less");
    WayCount one;
    one.Add(4, false);
    Check(std::fabs(one.Of(2).known - 0.5f) < 0.01f, "way: half of a side seen");
}
}  // namespace

int main()
{
    RaceCases();
    PhaseCases();
    WrittenFights();
    RandomFights();
    Leans();
    Ways();
    std::cout << "team-read: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
