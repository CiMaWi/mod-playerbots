/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The leap's landing verdict (combat-foundation FP9, CF13e): floor, floor below within a safe fall, none. A held bot
// (stun, fear, confusion) does not turn before its leap, which goes along its facing (CF.194, N1).

#include <cstdio>
#include <vector>

#include "LeapLandingRules.h"

namespace
{
int checks = 0;
int passed = 0;

void Check(bool ok, char const* what)
{
    ++checks;
    if (ok)
        ++passed;
    else
        std::printf("FAILED: %s\n", what);
}

// Floors at the given heights under the landing; asks counts the questions
LeapLanding::Verdict Ask(float landingZ, std::vector<float> const& floors, int& asks)
{
    asks = 0;
    return LeapLanding::Judge(landingZ,
                              [&](float z, float vertical)
                              {
                                  ++asks;
                                  for (float floor : floors)
                                      if (floor >= z - vertical && floor <= z + vertical)
                                          return true;
                                  return false;
                              });
}
}  // namespace

int main()
{
    using LeapLanding::Verdict;
    int asks = 0;
    Check(Ask(100.0f, {100.0f}, asks) == Verdict::Floor, "floor at the landing");
    Check(asks == 1, "no second ask when the first holds");
    Check(Ask(100.0f, {102.0f}, asks) == Verdict::Floor, "floor a step above");
    Check(Ask(100.0f, {90.0f}, asks) == Verdict::Below, "floor below within the fall");
    Check(asks == 2, "the fall is the second ask");
    Check(Ask(100.0f, {80.0f}, asks) == Verdict::None, "floor deeper than the fall");
    Check(Ask(100.0f, {}, asks) == Verdict::None, "no floor at all");
    Check(Ask(100.0f, {110.0f}, asks) == Verdict::None, "floor high above is no landing");

    Check(LeapLanding::TurnsFirst(false), "a bot in control turns before its leap");
    Check(!LeapLanding::TurnsFirst(true), "a held bot does not turn before its leap");
    Check(LeapLanding::LeapAngle(false, false, 1.0f) == 1.0f && LeapLanding::LeapAngle(false, true, 1.0f) == 1.0f,
          "after the turn either leap goes away from the target");
    Check(LeapLanding::LeapAngle(true, false, 1.0f) == 0.0f, "a held bot blinks ahead");
    Check(LeapLanding::LeapAngle(true, true, 1.0f) == LeapLanding::HALF_TURN_RAD, "a held bot leaps back behind it");
    std::printf("leap-landing selftest: %d/%d checks passed\n", passed, checks);
    return passed == checks ? 0 : 1;
}
