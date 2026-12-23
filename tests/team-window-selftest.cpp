/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Checks WindowRules.h, the chance to kill one enemy that a team reads for itself. Exits 0 when every check passes.

#include <iostream>
#include <random>
#include <string>

#include "WindowRules.h"

using namespace WindowRules;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& name)
{
    ++(ok ? passed : failed);
    if (!ok)
        std::cout << "FAILED: " << name << "\n";
}

Member One(std::uint64_t unit, float health = 1.0f, bool healer = false)
{
    Member member;
    member.unit = unit;
    member.known = true;
    member.liveS = 100.0f;
    member.health = health;
    member.healer = healer;
    return member;
}

struct Fight
{
    Side own;
    Side enemy;
};

// Two against a damage dealer (11) and a healer (12)
Fight Pair(float health = 1.0f)
{
    Fight fight;
    fight.own.Add(One(1));
    fight.own.Add(One(2));
    fight.enemy.Add(One(11, health));
    fight.enemy.Add(One(12, 1.0f, true));
    return fight;
}

constexpr std::uint32_t NOW = 60000;

void Opens()
{
    Fight fight = Pair();
    Check(!WindowOf({}, fight.own, fight.enemy, false, NOW).open, "opens: nothing opens at full health");
    Check(!WindowOf({}, fight.own, fight.enemy, true, NOW).open, "opens: a ready cooldown alone does not");

    fight.own.members[0].bursting = true;
    Check(!WindowOf({}, fight.own, fight.enemy, false, NOW).open, "opens: one burst alone does not");
    fight.enemy.members[0].spent = true;
    Window window = WindowOf({}, fight.own, fight.enemy, false, NOW);
    Check(window.open && window.why == (Burst | Spent), "opens: a burst into an enemy without its answers");
    Check(window.victim == 11 && window.shutOut == 12, "opens: the damage dealer dies, the healer is shut out");
    Check(!window.lockVictim, "opens: nothing to stop on a victim without answers");
    fight.enemy.members[0].answers = true;
    Check(WindowOf({}, fight.own, fight.enemy, false, NOW).lockVictim,
          "opens: a control stops the answers it has left");
    fight.enemy.members[0].spent = false;
    fight.enemy.members[1].spent = true;
    Check(!WindowOf({}, fight.own, fight.enemy, false, NOW).open, "opens: a healer's spent defence is no chance");
    fight.enemy.members[1].noBreaker = true;
    Check(WindowOf({}, fight.own, fight.enemy, false, NOW).open, "opens: a healer who cannot break a control is one");
    fight.enemy.members[1].spent = fight.enemy.members[1].noBreaker = false;
    fight.own.members[1].bursting = true;
    Check(WindowOf({}, fight.own, fight.enemy, false, NOW).open, "opens: two bursts");

    fight = Pair(0.3f);
    fight.enemy.members[1].heldS = 6.0f;
    window = WindowOf({}, fight.own, fight.enemy, false, NOW);
    Check(window.open && window.why == (Low | HealerOut), "opens: nearly dead with the healer held");
    fight = Pair(0.45f);
    fight.enemy.members[1].heldS = 6.0f;
    Check(WindowOf({}, fight.own, fight.enemy, true, NOW).open, "opens: below half, healer held, cooldown ready");
}

void Procs()
{
    Fight fight = Pair(0.45f);
    fight.own.members[0].proc = true;
    Check(!WindowOf({}, fight.own, fight.enemy, false, NOW).open, "procs: one on an enemy below half is not enough");
    Window const window = WindowOf({}, fight.own, fight.enemy, true, NOW);
    Check(window.open && window.why == (Ready | Low | Proc), "procs: with a cooldown ready it is");
    fight.own.members[1].proc = true;
    Check(!WindowOf({}, fight.own, fight.enemy, false, NOW).open, "procs: two count as one");
    Numbers without;
    without.proc = 0.0f;
    Window const none = WindowOf({}, fight.own, fight.enemy, true, NOW, without);
    Check(!none.open && !(none.why & Proc), "procs: weight 0 leaves them out");
    fight.own.members[0].alive = fight.own.members[1].proc = false;
    Check(!(WindowOf({}, fight.own, fight.enemy, true, NOW).why & Proc), "procs: a dead member has none");
}

void Victims()
{
    Fight fight = Pair(0.9f);
    fight.enemy.members[1].health = 0.2f;
    fight.own.members[0].bursting = fight.own.members[1].bursting = true;
    Check(WindowOf({}, fight.own, fight.enemy, false, NOW).victim == 11, "victim: never the healer beside another");
    fight.enemy.members[0].alive = false;
    Window window = WindowOf({}, fight.own, fight.enemy, false, NOW);
    Check(window.victim == 12 && !window.shutOut, "victim: the healer once he is alone, nobody is shut out");
    fight.enemy.unseen = 1;
    Check(!WindowOf({}, fight.own, fight.enemy, false, NOW).open, "victim: not the healer while a hidden enemy lives");
    fight.enemy.unseen = 0;
    fight.enemy.members[1].defended = true;
    Check(!WindowOf({}, fight.own, fight.enemy, false, NOW).open, "victim: not the last healer behind a full defence");

    fight = Pair();
    fight.own.members[0].bursting = fight.own.members[1].bursting = true;
    fight.enemy.members[0].defended = true;
    Check(!WindowOf({}, fight.own, fight.enemy, false, NOW).open, "victim: none behind a full defence");
    fight.enemy.members[0].defended = false;
    fight.enemy.members[0].known = false;
    Check(!WindowOf({}, fight.own, fight.enemy, false, NOW).open, "victim: none out of sight");

    fight = Pair(0.8f);
    fight.enemy.Add(One(13, 0.7f));
    fight.own.members[0].bursting = fight.own.members[1].bursting = true;
    Window open = WindowOf({}, fight.own, fight.enemy, false, NOW);
    Check(open.victim == 13, "victim: the weaker of two");
    fight.enemy.members[0].health = 0.6f;
    Check(WindowOf(open, fight.own, fight.enemy, false, NOW + 500).victim == 13, "victim: kept against a little less");
    fight.enemy.members[0].health = 0.1f;
    Check(WindowOf(open, fight.own, fight.enemy, false, NOW + 500).victim == 11, "victim: left for a dying one");

    Fight healers = Pair(0.3f);
    healers.enemy.Add(One(14, 1.0f, true));
    healers.enemy.members[1].heldS = 5.0f;
    healers.own.members[0].bursting = true;
    Check(WindowOf({}, healers.own, healers.enemy, false, NOW).shutOut == 14, "shut out: the healer who is free");
}

void Ends()
{
    Fight fight = Pair(0.3f);
    fight.own.members[0].bursting = true;
    Window const open = WindowOf({}, fight.own, fight.enemy, false, NOW);
    Check(open.open, "ends: open");

    Fight shell = fight;
    shell.enemy.members[0].defended = true;
    Check(!WindowOf(open, shell.own, shell.enemy, false, NOW + 500).open, "ends: at once with a full defence");

    Fight over = Pair(1.0f);
    Check(WindowOf(open, over.own, over.enemy, false, NOW + 1000).open, "ends: not within three seconds");
    Window const closed = WindowOf(open, over.own, over.enemy, false, NOW + 3000);
    Check(!closed.open && !closed.victim && !closed.shutOut, "ends: the chance is gone");
    Check(!WindowOf(closed, fight.own, fight.enemy, false, NOW + 5000).open, "ends: the next one takes a while");
    Check(WindowOf(closed, fight.own, fight.enemy, false, NOW + 8000).open, "ends: then it opens again");
    Check(!WindowOf(open, fight.own, fight.enemy, false, NOW + 15000).open, "ends: a chance not taken is none");

    Fight killed = fight;
    killed.enemy.Add(One(13, 0.3f));
    killed.enemy.members[0].alive = false;
    Window const after = WindowOf(open, killed.own, killed.enemy, false, NOW + 2000);
    Check(!after.open, "ends: with the kill");
    Window const following = WindowOf(after, killed.own, killed.enemy, false, NOW + 2500);
    Check(following.open && following.victim == 13, "ends: a kill is followed up at once");
}

// Whatever the fight looks like
void Random()
{
    std::mt19937 engine(5);
    auto const share = [&engine] { return std::uniform_real_distribution<float>(0.0f, 1.0f)(engine); };
    bool sound = true;
    bool healerSpared = true;
    std::size_t opened = 0;
    std::size_t readings = 0;
    for (int run = 0; run < 400; ++run)
    {
        Window window;
        Fight fight;
        std::size_t const size = 2 + run % 4;
        for (std::size_t i = 0; i < size; ++i)
        {
            fight.own.Add(One(1 + i, 1.0f, i == 0));
            fight.enemy.Add(One(11 + i, 1.0f, i == 0));
        }
        for (int step = 0; step < 120; ++step)
        {
            for (Side* const side : {&fight.own, &fight.enemy})
                for (Member& member : side->members)
                {
                    member.health = std::clamp(member.health + share() * 0.2f - 0.11f, 0.01f, 1.0f);
                    member.alive = member.alive && share() > 0.004f;
                    member.known = share() > 0.1f;
                    member.defended = share() < 0.03f;
                    member.spent = share() < 0.3f;
                    member.bursting = share() < 0.1f;
                    member.heldS = share() < 0.2f ? 4.0f : 0.0f;
                }
            window = WindowOf(window, fight.own, fight.enemy, share() < 0.3f, NOW + step * 500);
            ++readings;
            opened += window.open ? 1 : 0;
            sound = sound && window.open == (window.victim != 0) && (window.open || !window.shutOut) &&
                    (!window.open || window.victim != window.shutOut);
            for (Member const& enemy : fight.enemy)
                if (window.open && enemy.unit == window.victim)
                {
                    sound = sound && enemy.alive && enemy.known && !enemy.defended;
                    healerSpared = healerSpared && !Heals(fight.enemy, enemy);
                }
        }
    }
    Check(sound, "random: an open window has a victim that can be hurt, and nobody is both");
    Check(healerSpared, "random: the healer is no victim beside another enemy");
    Check(opened > readings / 20 && opened < readings, "random: windows open and close");
}
}  // namespace

int main()
{
    Opens();
    Procs();
    Victims();
    Ends();
    Random();
    std::cout << "team-window: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
