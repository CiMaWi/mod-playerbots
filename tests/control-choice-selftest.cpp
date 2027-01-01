/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the choice of the enemy player to control (src/Bot/Engine/ControlChoice.h, PvP control VC8):
// examples for each job and hard test, then random fights searched for a broken invariant. Exit code 1 on a failed
// check.
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "ControlChoice.h"
#include "ControlRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

using namespace ControlChoice;

auto const EVERY = [](std::size_t, Use) { return true; };
auto const BREAKABLE_ONLY = [](std::size_t, Use use) { return use == Use::Any; };

Enemy Healer()
{
    Enemy enemy;
    enemy.healer = true;
    return enemy;
}

Enemy Caster()
{
    Enemy enemy;
    enemy.ranged = true;
    return enemy;
}

Enemy Claimed()
{
    Enemy enemy;
    enemy.claimed = true;
    return enemy;
}

Enemy Attacker(Attacked attacks, bool danger)
{
    Enemy enemy;
    enemy.attacks = attacks;
    enemy.danger = danger;
    return enemy;
}

Choice Pick(std::vector<Enemy> const& enemies) { return Choose(std::span<Enemy const>(enemies), Choice::NONE, EVERY); }

void Uses()
{
    Enemy enemy;
    Check(UseOf(enemy) == Use::Any, "a free enemy gets any control");
    enemy.mateOn = true;
    Check(UseOf(enemy) == Use::Solid, "a mate's target gets no control that damage breaks");
    enemy = Enemy{};
    enemy.teamDot = true;
    Check(UseOf(enemy) == Use::Solid, "an enemy under the team's periodic damage gets no control that damage breaks");
    enemy.ownTarget = true;
    Check(UseOf(enemy) == Use::Stay, "the own target gets only what leaves it open to damage");
    enemy.held = true;
    Check(UseOf(enemy) == Use::None, "a held enemy gets none");
    enemy = Enemy{};
    enemy.claimed = true;
    Check(UseOf(enemy) == Use::None, "a claimed enemy gets none");
}

void Jobs()
{
    Enemy own;
    own.ownTarget = true;
    Enemy melee;

    Choice choice = Pick({Healer(), own});
    Check(choice.index == 1 && choice.job == Job::Kill, "the own target comes first when a stun lands on it");

    std::vector<Enemy> const withOwn = {own, Healer()};
    choice = Choose(std::span<Enemy const>(withOwn), Choice::NONE, BREAKABLE_ONLY);
    Check(choice.index == 1 && choice.job == Job::Healer, "without a stun the healer beside the own target");

    choice = Pick({melee, Caster(), Healer()});
    Check(choice.index == 2 && choice.job == Job::Healer, "a healer before a caster");
    choice = Pick({melee, Caster()});
    Check(choice.index == 1 && choice.job == Job::Caster, "a caster before a melee");
    choice = Pick({melee});
    Check(choice.index == 0 && choice.job == Job::Melee, "a melee when nobody else is left");

    Enemy castingMelee;
    castingMelee.casting = true;
    Check(Pick({melee, castingMelee}).index == 1, "of two alike the one that casts");
    Check(Pick({melee, melee}).index == 0, "the earlier of two equals");
    Check(Pick({}).index == Choice::NONE && Pick({}).job == Job::None, "nobody without enemies");

    std::vector<Enemy> const two = {Healer(), Caster()};
    Check(Choose(std::span<Enemy const>(two), 1, EVERY).index == 1, "the enemy chosen before is kept");
    std::vector<Enemy> const taken = {Healer(), Claimed()};
    Check(Choose(std::span<Enemy const>(taken), 1, EVERY).index == 0, "not once a mate claims it");
    Check(Choose(std::span<Enemy const>(withOwn), 1, EVERY).index == 0, "nor before a stun on the own target");

    std::vector<Enemy> const fight = {Healer(), Caster()};
    auto const outOfReach = [](std::size_t index, Use) { return index != 0; };
    Check(Choose(std::span<Enemy const>(fight), Choice::NONE, outOfReach).index == 1,
          "the next one when no control lands on the best");
}

void Kill()
{
    Check(WorthOf(Healer(), true) > WorthOf(Healer(), false), "a healer is worth more while a kill is near");
    Weights const narrow{.healer = 0.5f, .healerInKill = 2.0f, .ranged = 1.0f, .casting = 0.0f};
    std::vector<Enemy> fight = {Healer(), Caster(), Enemy{}};
    Check(Choose(std::span<Enemy const>(fight), Choice::NONE, EVERY, narrow).index == 1,
          "no kill near: the plain worth decides");
    fight[2].healthPct = KILL_PCT;
    Check(Choose(std::span<Enemy const>(fight), Choice::NONE, EVERY, narrow).index == 0, "a kill near: its healer");
    fight[2].leftAlone = true;
    Check(Choose(std::span<Enemy const>(fight), Choice::NONE, EVERY, narrow).index == 0,
          "one that is left alone counts for the kill");
    fight[2].leftAlone = false;
    fight[2].healthPct = KILL_PCT + 1;
    Check(Choose(std::span<Enemy const>(fight), Choice::NONE, EVERY, narrow).index == 1,
          "just above the bar no kill is near");
    fight[2].healthPct = 100;
    fight[0].healthPct = 10;
    Check(Choose(std::span<Enemy const>(fight), Choice::NONE, EVERY, narrow).index == 1,
          "a healer's own low health is no other's kill");
}

void Guards()
{
    Enemy own;
    own.ownTarget = true;
    Enemy const attacker = Attacker(Attacked::Healer, true);

    Choice choice = Pick({own, Healer(), attacker});
    Check(choice.index == 2 && choice.job == Job::Guard, "who kills the healer goes before the own target");
    std::vector<Enemy> const withKept = {Healer(), attacker};
    Check(Choose(std::span<Enemy const>(withKept), 0, EVERY).index == 1, "and before the enemy chosen before");

    Enemy ownAttacker = attacker;
    ownAttacker.ownTarget = true;
    choice = Pick({Healer(), ownAttacker});
    Check(choice.index == 1 && choice.job == Job::Guard && UseOf(ownAttacker) == Use::Stay,
          "the own target that kills the healer is a guard's too, and gets only what leaves it open to damage");
    std::vector<Enemy> const noStun = {Healer(), ownAttacker};
    Check(Choose(std::span<Enemy const>(noStun), Choice::NONE, BREAKABLE_ONLY).index == 0,
          "without a control for the attacker the enemy healer");

    Enemy const atSelf = Attacker(Attacked::Self, true);
    Enemy const atMate = Attacker(Attacked::Mate, true);
    Check(Pick({atMate, atSelf, attacker}).index == 2, "of three in danger the healer first");
    Check(Pick({atMate, atSelf}).index == 1, "then the bot itself");
    std::vector<Enemy> const both = {attacker, attacker};
    Check(Choose(std::span<Enemy const>(both), 1, EVERY).index == 1, "of two on the healer the one chosen before");
    Enemy caster = attacker;
    caster.ranged = true;
    Check(Pick({attacker, caster}).index == 1, "else the one worth more");

    Enemy const calm = Attacker(Attacked::Healer, false);
    Check(Pick({calm, own}).index == 1, "nobody in danger: the own target first");
    choice = Pick({Enemy{}, Attacker(Attacked::Mate, false), Attacker(Attacked::Self, false), calm});
    Check(choice.index == 3 && choice.job == Job::Guard, "nobody in danger: of the melee the one at the healer");
    Enemy castingCaster = Attacker(Attacked::Healer, false);
    castingCaster.ranged = castingCaster.casting = true;
    Check(Pick({castingCaster, Healer()}).index == 1, "nobody in danger: still under the enemy healer");

    Enemy healer = Healer();
    healer.attacks = Attacked::Healer;
    healer.danger = true;
    choice = Pick({healer, own});
    Check(choice.index == 1 && choice.job == Job::Kill && JobOf(healer) == Job::Healer,
          "an enemy healer is nobody's attacker");

    Enemy mates = attacker;
    mates.mateOn = true;
    Check(UseOf(mates) == Use::Solid, "a guard too breaks nothing under a mate's damage");

    // A stun is in both owners' tables: the press of one is the claim the other reads
    Enemy claimed = attacker;
    claimed.claimed = true;
    ControlRules::ReliefInput relief;
    relief.kind = ControlRules::ReliefKind::Stun;
    relief.victimOk = true;
    Check(UseOf(attacker) != Use::None && ControlRules::ReliefDue(relief) == ControlRules::Word::None,
          "a free attacker is open to both owners");
    relief.claimed = true;
    Check(UseOf(claimed) == Use::None && ControlRules::ReliefDue(relief) == ControlRules::Word::Claimed,
          "a claimed one to neither");
}

void Occasions()
{
    Occasion occasion;
    std::uint32_t const first = BeganAt(occasion, 1000);
    Check(first == 1000 && BeganAt(occasion, 1250) == first && BeganAt(occasion, 1250 + OCCASION_GAP_MS) == first,
          "a danger that lasts or comes back at once is one occasion");
    Check(BeganAt(occasion, 1251 + 2 * OCCASION_GAP_MS) != first, "after a pause it is a new one");
}

void Interrupts()
{
    Check(InterruptYards(8) > 20.0f && InterruptYards(7) > 20.0f, "a mage and a shaman interrupt from afar");
    Check(InterruptYards(1) < 10.0f && InterruptYards(2) < 10.0f && InterruptYards(11) < 10.0f,
          "a warrior, a paladin and a druid only in melee");
}

// Random fights: what no weight may outvote, and that a control that lands on an open enemy is never left unused
void Search()
{
    std::mt19937 random(8);
    auto const flip = [&](int percent) { return static_cast<int>(random() % 100) < percent; };
    std::size_t bad = 0;
    for (int round = 0; round < 200000; ++round)
    {
        std::vector<Enemy> enemies(random() % 6);
        std::vector<std::uint8_t> reach(enemies.size());
        for (std::size_t i = 0; i < enemies.size(); ++i)
        {
            Enemy& enemy = enemies[i];
            enemy.healer = flip(30);
            enemy.ranged = flip(50);
            enemy.casting = flip(30);
            enemy.mateOn = flip(30);
            enemy.teamDot = flip(20);
            enemy.held = flip(20);
            enemy.claimed = flip(15);
            enemy.leftAlone = flip(15);
            enemy.healthPct = static_cast<std::uint8_t>(random() % 101);
            enemy.attacks = static_cast<Attacked>(random() % 4);
            enemy.danger = enemy.attacks != Attacked::Nobody && flip(30);
            reach[i] = static_cast<std::uint8_t>(random() % 8);  // a bit for each of Stay, Solid, Any
        }
        if (!enemies.empty() && flip(70))
            enemies[random() % enemies.size()].ownTarget = true;

        auto const lands = [&](std::size_t index, Use use)
        { return ((reach[index] >> (static_cast<unsigned>(use) - 1)) & 1) != 0; };
        std::size_t const kept = random() % 8;  // often none of them
        Choice const choice = Choose(std::span<Enemy const>(enemies), kept, lands);
        if (choice.index == Choice::NONE)
        {
            for (std::size_t i = 0; i < enemies.size(); ++i)
                bad += UseOf(enemies[i]) != Use::None && lands(i, UseOf(enemies[i]));
            continue;
        }
        Enemy const& chosen = enemies[choice.index];
        Use const use = UseOf(chosen);
        bad += chosen.held || chosen.claimed || chosen.leftAlone || use == Use::None || !lands(choice.index, use);
        bad += (chosen.mateOn || chosen.teamDot || chosen.ownTarget) && use == Use::Any;
        bad += choice.job != JobOf(chosen);
        for (std::size_t i = 0; i < enemies.size(); ++i)
            bad += Guards(enemies[i]) && UseOf(enemies[i]) != Use::None && lands(i, UseOf(enemies[i])) &&
                   (!Guards(chosen) || chosen.attacks < enemies[i].attacks);

        // the mate of the chooser sees its claim and takes another enemy or none
        std::vector<Enemy> next = enemies;
        next[choice.index].claimed = true;
        bad += Choose(std::span<Enemy const>(next), kept, lands).index == choice.index;
    }
    Check(bad == 0, std::to_string(bad) + " broken choices in 200000 random fights");
}
}  // namespace

int main()
{
    Uses();
    Jobs();
    Kill();
    Guards();
    Occasions();
    Interrupts();
    Search();
    std::cout << "control-choice: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
