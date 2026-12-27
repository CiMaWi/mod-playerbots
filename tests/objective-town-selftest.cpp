/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of src/Ai/World/Rpg/ObjectiveTownRules.h (outdoor-pvp-objectives)

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "ObjectiveTownRules.h"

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
}  // namespace

using namespace Objectives;
using StatusEnd::Outcome;

int main()
{
    AreaRow const& halaa = RowOf(Area::Halaa);
    Check(JudgeTown(RowOf(Area::HellfirePeninsula), {}).step == TownStep::None, "another kind of area: not its work");

    // The attacker
    TownFacts town;
    town.x = halaa.garrison.sites[1].x;
    town.y = halaa.garrison.sites[1].y;
    TownVerdict verdict = JudgeTown(halaa, town);
    Check(verdict.step == TownStep::Near && verdict.site == 1, "nothing seen: to the nearest roost, not into the town");
    town.state.points[0].owner = SIDE_HORDE;
    town.state.guardsLeft = 15;
    town.state.roosts.fill(Roost::NeutralAlliance);
    verdict = JudgeTown(halaa, town);
    Check(verdict.step == TownStep::Build && verdict.site == 1, "all ruined: it builds the nearest");
    town.state.roosts[0] = Roost::Alliance;
    verdict = JudgeTown(halaa, town);
    Check(verdict.step == TownStep::Fly && verdict.site == 0, "a ready one goes before a nearer ruin");
    town.state.roosts[3] = Roost::Alliance;
    town.site = 0;
    town.x = halaa.garrison.sites[3].x;
    town.y = halaa.garrison.sites[3].y;
    Check(JudgeTown(halaa, town).site == 0, "it keeps the roost it goes to");
    town.tried = 1;
    Check(JudgeTown(halaa, town).site == 3, "not one it could not use");
    town.tried = 15;
    Check(std::string(JudgeTown(halaa, town).word) == "no_roost", "all tried: it ends");
    town.tried = 0;
    town.stayMs = 1000;
    town.visitMs = 1000;
    Check(std::string(JudgeTown(halaa, town).word) == "stay_over", "its time is over");
    town.inFlight = true;
    Check(JudgeTown(halaa, town).step == TownStep::Ride, "a flight is ridden to its end");
    town.inFlight = false;
    town.stayMs = 0;
    town.stillMs = TownTuning().noProgressMs;
    Check(std::string(JudgeTown(halaa, town).word) == "no_progress", "no guard fell for long");
    town.state.guardsLeft.reset();
    Check(JudgeTown(halaa, town).step == TownStep::End,
          "an enemy's town with no count of its guards counts as guarded");
    town.state.guardsLeft = 0;
    Check(JudgeTown(halaa, town).step == TownStep::None, "no guard left: the point is the work");
    town.stillMs = 0;
    town.deaths = 3;
    Check(JudgeTown(halaa, town).step == TownStep::None, "the point's own rules judge then");
    town.deaths = 0;
    town.state.points[0].owner = SIDE_NEUTRAL;
    town.state.guardsLeft.reset();
    Check(JudgeTown(halaa, town).step == TownStep::None, "a town no one holds is the point's work");

    // The holder
    TownFacts holder;
    holder.side = SIDE_HORDE;
    holder.state.points[0].owner = SIDE_HORDE;
    holder.state.guardsLeft = 15;
    holder.state.roosts.fill(Roost::NeutralAlliance);
    Check(JudgeTown(halaa, holder).step == TownStep::None, "ruined roosts threaten no one");
    Check(!RoostThreatens(holder.state, SIDE_HORDE), "nor do they count as an attack");
    holder.state.roosts[2] = Roost::Alliance;
    Check(RoostThreatens(holder.state, SIDE_HORDE) && !RoostThreatens(holder.state, SIDE_ALLIANCE),
          "a ready one threatens the holder alone");
    verdict = JudgeTown(halaa, holder);
    Check(verdict.step == TownStep::Burn && verdict.site == 2, "the holder burns it");

    // What a click is credited for
    Check(ClickDidIt(TownStep::Burn, Roost::NeutralAlliance, SIDE_HORDE) &&
              ClickDidIt(TownStep::Burn, Roost::NeutralHorde, SIDE_ALLIANCE),
          "burnt: the enemy's roost is a ruin");
    Check(!ClickDidIt(TownStep::Burn, Roost::Alliance, SIDE_HORDE), "not while it stands");
    Check(!ClickDidIt(TownStep::Burn, Roost::NeutralHorde, SIDE_HORDE) &&
              !ClickDidIt(TownStep::Burn, Roost::NeutralAlliance, SIDE_ALLIANCE) &&
              !ClickDidIt(TownStep::Burn, Roost::None, SIDE_HORDE),
          "not when the town is lost at that moment");
    Check(ClickDidIt(TownStep::Build, Roost::Alliance, SIDE_ALLIANCE) &&
              !ClickDidIt(TownStep::Build, Roost::NeutralAlliance, SIDE_ALLIANCE),
          "built: the own roost is ready");

    // The bombs
    std::vector<GuardFacts> guards = {{0, 0, 40}, {30, 0, 40}, {35, 0, 40}};
    Check(ChooseGuard(guards) == 1, "two guards at once");
    guards[1].burning = guards[2].burning = true;
    Check(ChooseGuard(guards) == 0, "not those that burn already");
    guards = {{0, 0, 40}, {30, 0, 40, 0.3f}};
    Check(ChooseGuard(guards) == 1, "the wounded one first");
    guards[1].yards = 90.0f;
    Check(ChooseGuard(guards) == 0, "only within reach");
    guards[0].yards = 90.0f;
    Check(!ChooseGuard(guards), "none within reach");

    std::cout << "objective-town: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
