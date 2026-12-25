/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of a stepped order's scope (groups-2 GR21c, BridgeIntentEffect.h StepScope): every step checks the
// group captured with the order, until a join_group applies; the steps after it check the group the bot joined, so
// "join me, follow me" is not refused as a stale scope. GC26: take_seat and leave_group are group changes of the order
// too (after a leave the scope is no group). A refused or failed one, and any other verb, keep the scope.
// And of who may ask for an act (LC29a, PartnerRefusal): every Intent, and so every row, with a bot as the partner.
// Build (Git Bash, module root, inside vcvars64): clang-cl /std:c++20 /EHsc /W4 /WX /I src/Bot
// tests/bridge-steps-selftest.cpp
#include <cstdint>
#include <cstdio>

#include "BridgeAbilities.h"
#include "BridgeIntentEffect.h"

using PlayerbotBridge::EndsStay;
using PlayerbotBridge::Intent;
using PlayerbotBridge::PartnerRefusal;
using PlayerbotBridge::Refusal;
using PlayerbotBridge::Result;
using PlayerbotBridge::StepScope;

namespace
{
int checks = 0;
int failed = 0;

void Check(bool value, char const* label)
{
    ++checks;
    if (!value)
    {
        ++failed;
        std::printf("FAIL %s\n", label);
    }
}

constexpr uint64_t Captured = 0;  // the order came while the bot had no group
constexpr uint64_t Joined = 0x1F10000000000042ull;
}  // namespace

int main()
{
    // GC25: every act either ends a "wait here" or is one a standing bot carries out
    Intent const standing[] = {Intent::Stay,         Intent::PausePlan, Intent::WishHold, Intent::Emote,
                               Intent::Roll,         Intent::Ready,     Intent::Mark,     Intent::Formation,
                               Intent::FocusHealing, Intent::Cast,      Intent::UseItem,  Intent::ShareQuest,
                               Intent::AcceptQuest,  Intent::JoinGuild};
    for (int act = 0; act <= static_cast<int>(Intent::JoinGuild); ++act)
    {
        Intent const operation = static_cast<Intent>(act);
        bool keeps = false;
        for (Intent const one : standing)
            keeps = keeps || one == operation;

        char label[64];
        std::snprintf(label, sizeof(label), "act %d %s a stay", act, keeps ? "keeps" : "ends");
        Check(EndsStay(operation) != keeps, label);
    }

    Check(StepScope(Intent::JoinGroup, Result::Applied, Captured, Joined) == Joined,
          "an applied join: the next step checks the joined group");
    Check(StepScope(Intent::JoinGroup, Result::Rejected, Captured, Joined) == Captured,
          "a refused join keeps the captured group");
    Check(StepScope(Intent::JoinGroup, Result::Failed, Captured, Joined) == Captured,
          "a failed join keeps the captured group");
    Check(StepScope(Intent::Follow, Result::Applied, Captured, Joined) == Captured,
          "another verb never rebinds: a group change it did not make is a stale scope");
    Check(StepScope(Intent::LeaveGroup, Result::Applied, Joined, Captured) == Captured,
          "an applied leave: the next step checks no group");
    Check(StepScope(Intent::LeaveGroup, Result::Rejected, Joined, Captured) == Joined,
          "a refused leave keeps the captured group");
    Check(StepScope(Intent::LeaveGroup, Result::Failed, Joined, Captured) == Joined,
          "a failed leave keeps the captured group");
    Check(StepScope(Intent::TakeSeat, Result::Applied, Captured, Joined) == Joined,
          "an applied take_seat: the next step checks the seat's group");
    Check(StepScope(Intent::TakeSeat, Result::Rejected, Captured, Joined) == Captured,
          "a refused take_seat keeps the captured group");
    Check(StepScope(Intent::TakeSeat, Result::Failed, Captured, Joined) == Captured,
          "a failed take_seat keeps the captured group");
    Check(StepScope(Intent::JoinGroup, Result::Applied, Joined, Joined) == Joined,
          "a join in the partner's group already: the same group");

    // BridgeAbilities.cpp proves that each Intent below IntentCount has one row
    for (std::size_t value = 0; value < PlayerbotBridge::IntentCount; ++value)
    {
        Intent const act = static_cast<Intent>(value);
        char label[64];
        std::snprintf(label, sizeof(label), "a bot as partner of intent %zu: only emote applies", value);
        Check(PartnerRefusal(act, false) == (act == Intent::Emote ? Refusal::None : Refusal::OnlyTalk), label);
        std::snprintf(label, sizeof(label), "a person as partner of intent %zu", value);
        Check(PartnerRefusal(act, true) == Refusal::None, label);
    }

    std::printf("%d passed, %d failed\n", checks - failed, failed);
    return failed ? 1 : 0;
}
