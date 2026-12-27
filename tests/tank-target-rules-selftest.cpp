/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the tank's next enemy (src/Ai/Base/Value/TankTargetRules.h, class-combat KE3a): the order of the lost,
// the held and another tank's enemies, the victims among the lost, the members' lead and release line, the margin that
// keeps the present target, the taunts (KE3b: which spells only taunt, what an area taunt counts), and the answer's
// independence of the input order. Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/Base/Value /I src/Bot/Engine/Table
//       tests/tank-target-rules-selftest.cpp

#include <cstdio>
#include <vector>

#include "TankTargetRules.h"

namespace
{
using namespace TankTargetRules;

int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::printf("FAILED: %s\n", what);
}

Enemy Lose(Victim victim, float distance)
{
    Enemy enemy;
    enemy.victim = victim;
    enemy.distance = distance;
    return enemy;
}

// An enemy the holder has mine threat on and one member other threat
Enemy Held(float mine, float other, bool melee = true, Victim victim = Victim::Me)
{
    Enemy enemy;
    enemy.victim = victim;
    enemy.melee = melee;
    AddMember(enemy, other, mine, false, true, false);
    return enemy;
}

Enemy Present(Enemy enemy)
{
    enemy.present = true;
    return enemy;
}

// first is taken whichever of the two comes first
void Takes(Enemy const& first, Enemy const& second, char const* what)
{
    std::vector<Enemy> const forward{first, second};
    std::vector<Enemy> const backward{second, first};
    Check(Pick(forward) == 0 && Pick(backward) == 1, what);
}

void TestGroups()
{
    Takes(Lose(Victim::Pet, 30.0f), Held(1000.0f, 900.0f), "a lost enemy before a held one");
    Takes(Lose(Victim::None, 30.0f), Held(1000.0f, 900.0f), "one without a victim before a held one");
    Takes(Held(1000.0f, 0.0f), Held(1000.0f, 990.0f, true, Victim::OtherTank),
          "a held enemy before another tank's, however close that one is to turning");
    Takes(Lose(Victim::Member, 30.0f), Held(1000.0f, 990.0f, true, Victim::OtherTank),
          "a lost enemy before another tank's");
    Takes(Present(Held(1000.0f, 0.0f, false, Victim::OtherTank)), Held(1000.0f, 0.0f, false, Victim::OtherTank),
          "two equal enemies of another tank: the present one");
}

void TestLost()
{
    Takes(Lose(Victim::Healer, 15.0f), Lose(Victim::Pet, 5.0f), "a healer's attacker at 15 yd before a pet's at 5");
    Takes(Lose(Victim::Healer, 15.0f), Lose(Victim::Member, 3.0f), "a healer's attacker before another member's");
    Takes(Lose(Victim::Member, 15.0f), Lose(Victim::Pet, 5.0f), "a member's attacker before a pet's");
    Takes(Lose(Victim::Pet, 15.0f), Lose(Victim::None, 5.0f), "a pet's attacker before one without a victim");
    Takes(Lose(Victim::Member, 5.0f), Lose(Victim::Member, 15.0f), "the nearer of one victim class");
    Takes(Lose(Victim::Healer, 15.0f), Present(Lose(Victim::Member, 14.0f)),
          "the present target of a later class is left");
    Check(Lost(Victim::Healer) && Lost(Victim::Member) && Lost(Victim::Pet), "healer, member and pet are lost");
    Check(!Lost(Victim::None) && !Lost(Victim::Me) && !Lost(Victim::OtherTank),
          "no victim, my own and another tank's are not lost");
}

void TestHeld()
{
    Takes(Held(1000.0f, 900.0f), Held(500.0f, 50.0f), "1000 against 900 before 500 against 50");
    Takes(Held(1000.0f, 800.0f, false), Held(1000.0f, 600.0f), "past release at range before melee below it");
    Takes(Held(1000.0f, 100.0f), Held(1000.0f, 700.0f, false), "below release melee before range");
    Takes(Held(1000.0f, 900.0f, false), Held(1000.0f, 800.0f), "both past release: the smaller lead, range or not");
    // Just taunted: my threat is the highest there was
    Takes(Present(Held(1000.0f, 1000.0f)), Held(500.0f, 50.0f), "a taunted enemy is kept");
}

void TestMembers()
{
    Check(Held(0.0f, 0.0f).lead == 0.0f && !Held(0.0f, 0.0f).pastRelease,
          "a member without threat is left out, the holder's own being 0");
    Check(Held(1000.0f, 900.0f).lead > 81.0f && Held(1000.0f, 900.0f).lead < 82.0f,
          "90 of the melee turn line 110 is a lead of 81");
    Enemy two = Held(1000.0f, 900.0f);
    AddMember(two, 100.0f, 1000.0f, false, true, false);
    Check(two.lead > 81.0f && two.pastRelease, "the highest member counts, not the last one");
    Enemy ranged;
    AddMember(ranged, 900.0f, 1000.0f, true, true, false);
    Check(!ranged.pastRelease && ranged.lead < 70.0f, "90 is below the ranged release line, of the turn line 130");
}

void TestMargin()
{
    Takes(Present(Held(1000.0f, 500.0f)), Held(1000.0f, 550.0f), "held 5 points apart: the present one stays");
    Takes(Present(Held(1000.0f, 550.0f)), Held(1000.0f, 500.0f), "whichever of the two is present");
    Takes(Held(1000.0f, 600.0f), Present(Held(1000.0f, 300.0f)), "past the margin the present one is left");
    Takes(Present(Lose(Victim::Member, 9.0f)), Lose(Victim::Member, 8.0f), "lost at 8 and 9 yd: the present one stays");
    Takes(Present(Lose(Victim::Member, 8.0f)), Lose(Victim::Member, 9.0f), "lost, whichever is present");
    Takes(Lose(Victim::Member, 3.0f), Present(Lose(Victim::Member, 15.0f)), "a far present lost one is left");
    Takes(Held(1000.0f, 800.0f, false), Present(Held(1000.0f, 740.0f)),
          "a present target below release is left for one past it, however near the leads");
    Takes(Held(1000.0f, 500.0f), Present(Held(1000.0f, 520.0f, false)), "a present one at range is left below release");
    Check(Pick({}) == 0, "no enemy");
}

// The enemies an area row counts, of these victims
std::size_t Counted(bool tauntRow, std::vector<Victim> const& victims)
{
    std::size_t counted = 0;
    for (Victim const victim : victims)
        counted += Uncounted(tauntRow, victim) ? 0 : 1;
    return counted;
}

void TestAreaTaunts()
{
    std::vector<Victim> const held{Victim::Me, Victim::Me, Victim::Me, Victim::Me};
    Check(Counted(true, held) == 0, "no area taunt on a held pack");
    Check(Counted(true, {Victim::Me, Victim::Healer, Victim::Member}) == 2, "two lost among three");
    Check(Counted(true, {Victim::Pet, Victim::None, Victim::OtherTank}) == 1,
          "a pet's is lost, one without a victim and another tank's are not");
    Check(Counted(false, held) == 4, "another area row counts them all");
}

void TestOnlyTaunts()
{
    std::vector<SpellEffect> const taunt{{EFFECT_ATTACK_ME, 0}, {EFFECT_APPLY_AURA, AURA_MOD_TAUNT}, {0, 0}};
    Check(OnlyTaunts(355, taunt), "Taunt only taunts");
    Check(OnlyTaunts(6795, taunt) && OnlyTaunts(56222, taunt), "Growl and Dark Command only taunt");
    Check(!OnlyTaunts(62124, taunt), "Hand of Reckoning does damage in the core's code");
    std::vector<SpellEffect> const mockingBlow{{2, 0}, {EFFECT_ATTACK_ME, 0}, {EFFECT_APPLY_AURA, AURA_MOD_TAUNT}};
    Check(!OnlyTaunts(694, mockingBlow), "Mocking Blow does damage too");
    std::vector<SpellEffect> const dummy{{3, 0}, {0, 0}, {0, 0}};
    Check(!OnlyTaunts(49576, dummy) && !OnlyTaunts(31789, dummy), "a dummy effect is no taunt");
    std::vector<SpellEffect> const otherAura{{EFFECT_APPLY_AURA, 99}};
    Check(!OnlyTaunts(1, otherAura), "another aura is no taunt");
    Check(!OnlyTaunts(1, std::vector<SpellEffect>{{0, 0}}), "no effect is no taunt");
}
}  // namespace

int main()
{
    TestGroups();
    TestLost();
    TestHeld();
    TestMembers();
    TestMargin();
    TestAreaTaunts();
    TestOnlyTaunts();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
