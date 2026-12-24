/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Class matchups VM3: the spec tables' terms that ask the enemy picture, and the rules behind them (SpecTable.h,
// EnemyPictureRules.h). Exit code 1 on a failed check.

#include <array>
#include <iostream>
#include <string>

#include "EnemyPictureRules.h"
#include "SpecTable.h"

using namespace EnemyPictureRules;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    ++(ok ? passed : failed);
    if (!ok)
        std::cout << "FAIL: " << what << "\n";
}

// Class matchups VM3: the terms that ask the enemy picture. No term but TargetIsCreature holds against a creature, a
// term asks only the answer it needs, and of several kinds or styles one is enough
void TestPictureTerms()
{
    int asked = 0;
    auto const holds =
        [&asked](spec::Term const& term, bool hasTarget, bool isPlayer, Style style, Kinds kinds, bool sheds)
    {
        asked = 0;
        return spec::PictureTermHolds(
            term, hasTarget, isPlayer,
            [&]()
            {
                ++asked;
                return style;
            },
            [&]()
            {
                ++asked;
                return kinds;
            },
            [&]()
            {
                ++asked;
                return sheds;
            });
    };
    Kinds const all{~0u, ~0u, ~0u};
    std::array<spec::Term, 5> const ofPlayers = {spec::TargetIsPlayer(), spec::TargetStyle(Style::Melee, Style::Ranged),
                                                 spec::TargetReady(Fear), spec::TargetSpent(Escape),
                                                 spec::TargetSheds()};
    bool creature = true;
    bool player = true;
    for (spec::Term const& term : ofPlayers)
    {
        creature = creature && !holds(term, true, false, Style::Melee, all, true) && asked == 0 &&
                   !holds(term, false, false, Style::Melee, all, true) && asked == 0;
        player = player && holds(term, true, true, Style::Melee, all, true) &&
                 asked == (term.atom == spec::Atom::TargetIsPlayer ? 0 : 1);
        Check(!spec::TermNeedsName(term.atom), "picture term is nameless");
    }
    Check(creature, "no picture term holds against a creature or without a target, and none asks for more");
    Check(player, "every picture term holds against a player that shows it, asking one answer");
    Check(holds(spec::TargetIsCreature(), true, false, Style::Unknown, {}, false) &&
              !holds(spec::TargetIsCreature(), true, true, Style::Unknown, {}, false) &&
              !holds(spec::TargetIsCreature(), false, false, Style::Unknown, {}, false),
          "TargetIsCreature needs a target that is no player");
    Check(!holds(ofPlayers[1], true, true, Style::Unknown, {}, false) &&
              holds(spec::TargetStyle(Style::Unknown), true, true, Style::Unknown, {}, false),
          "an unknown style is a style of its own");
    Kinds const fear{Fear | Stun, Fear, Stun};
    Check(holds(spec::TargetReady(Fear | Snare), true, true, Style::Melee, fear, false) &&
              !holds(spec::TargetReady(Stun), true, true, Style::Melee, fear, false) &&
              holds(spec::TargetSpent(Stun | Snare), true, true, Style::Melee, fear, false) &&
              !holds(spec::TargetSpent(Fear), true, true, Style::Melee, fear, false),
          "ready and spent are asked apart, one kind of several is enough");

    spec::Row const four =
        spec::MoveTool("blink back", spec::Purpose::Escape)
            .When(spec::TargetIsPlayer(), spec::TargetReady(Closer), spec::EnemyReady(Fear), spec::TargetSheds());
    Check(four.whenCount == 4 && spec::CheckRow(four) == spec::Fault::None, "a row holds four terms");
    Check(spec::CheckRow(four.When(spec::Solo())) == spec::Fault::TooManyTerms, "a fifth term is a fault");
    Check(spec::CheckRow(spec::MoveTool("blink back", spec::Purpose::Escape).When(spec::EnemyReady(0))) ==
              spec::Fault::EmptyMask,
          "a term without a kind is a fault");
}

// Whom to slow, to catch, to drain
void TestTargets()
{
    Mover const comes{Style::Melee, true, true, false, false, 15.0f};
    auto const with = [](Mover mover, auto change)
    {
        change(mover);
        return mover;
    };
    Check(ToSnare(comes), "a melee player that comes for the bot is slowed");
    Check(!ToSnare(with(comes, [](Mover& m) { m.onBot = false; })), "not one that is after a mate");
    Check(!ToSnare(with(comes, [](Mover& m) { m.slowed = true; })), "not one already slowed");
    Check(!ToSnare(with(comes, [](Mover& m) { m.sheds = true; })), "not one that sheds it");
    Check(!ToSnare(with(comes, [](Mover& m) { m.yards = NEARS_YARDS + 1.0f; })), "not one far away");
    Check(!ToSnare(with(comes, [](Mover& m) { m.style = Style::Unknown; })), "not one whose style is not known");
    Mover const flees{Style::Healer, false, true, false, false, 3.0f};
    Check(ToCatch(flees) && !ToCatch(comes), "who fights from afar is caught, a melee player is not");
    Check(!ToCatch(with(flees, [](Mover& m) { m.moving = false; })), "not one that stands in reach");
    Check(ToDrain(Style::Healer, 80.0f, 60.0f) && !ToDrain(Style::Healer, KILL_HEALTH - 1.0f, 60.0f) &&
              !ToDrain(Style::Healer, 80.0f, DRAIN_MANA - 1.0f) && !ToDrain(Style::Ranged, 80.0f, 60.0f),
          "a healer with mana that is not near death is drained");
    Check(ManaDecides(true, 2) && ManaDecides(true, 3) && !ManaDecides(true, 1) && !ManaDecides(false, 5),
          "mana decides an arena match against two healers");
    Check(ToWeaken(true, 0) && ToWeaken(true, -20) && !ToWeaken(true, -50) && !ToWeaken(false, 0),
          "heals are weakened where a healer is, once");
    Check(LivesByCasts(Style::Ranged, MAGIC) && !LivesByCasts(Style::Ranged, PHYSICAL) &&
              LivesByCasts(Style::Healer, 0) && !LivesByCasts(Style::Melee, PHYSICAL | MAGIC),
          "casters and healers live by casts, a hunter and a melee player do not");
}
}  // namespace

int main()
{
    TestPictureTerms();
    TestTargets();
    std::cout << "spec-picture: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
