/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the record of wearable pushes (src/Ai/Base/Actions/EquipPushRecord.h, planner-4 PW18): every push of a
// wearable item (a bag too) is noted, the upgrade check takes the record once and clears it, a push after a take
// arms it again, and a push that is not wearable neither arms nor disarms it. The regression is the old rule: the
// check read only the tick's last packet, so a bag followed by reagents in one tick was never looked at. Each mutant
// (one rule broken on purpose) must fail the suite. Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/Base/Actions tests/equip-push-selftest.cpp

#include <cstdio>

#include "EquipPushRecord.h"

namespace
{
int passed = 0;
int failed = 0;
char const* firstFailure = nullptr;

void Check(bool ok, char const* what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    if (!firstFailure)
        firstFailure = what;
}

// The mutants: each breaks one rule
struct LastPushDecides  // M1: the old rule, the last push decides
{
    bool pending = false;
    void Note(bool wearable) { pending = wearable; }
    bool Take()
    {
        bool const was = pending;
        pending = false;
        return was;
    }
};

struct TakeKeeps  // M2: a take does not clear
{
    bool pending = false;
    void Note(bool wearable)
    {
        if (wearable)
            pending = true;
    }
    bool Take() { return pending; }
};

struct BagsIgnored  // M3: a bag counts as not wearable (the caller passes bag = false)
{
    bool pending = false;
    void Note(bool wearable)
    {
        if (wearable)
            pending = true;
    }
    bool Take()
    {
        bool const was = pending;
        pending = false;
        return was;
    }
};

struct NotWearableDisarms  // M5: a push that is not wearable clears the record
{
    bool pending = false;
    void Note(bool wearable) { pending = wearable ? true : false; }
    bool Take()
    {
        bool const was = pending;
        pending = false;
        return was;
    }
};

struct NeverNotes  // M4: nothing is noted
{
    void Note(bool) {}
    bool Take() { return false; }
};

// A bag, cloth and reagents as the hook sees them: wearable or not (a bag is wearable)
constexpr bool BAG = true;
constexpr bool CLOTH = true;
constexpr bool REAGENTS = false;

template <typename Record>
void Suite(bool bagIsWearable)
{
    {
        Record r;
        r.Note(bagIsWearable);
        r.Note(CLOTH);
        Check(r.Take(), "a bag then cloth in one tick: the check runs");
        Check(!r.Take(), "the record is cleared by the take");
    }
    {
        Record r;
        r.Note(bagIsWearable);
        r.Note(REAGENTS);
        Check(r.Take(), "a bag then reagents in one tick: the check runs (the old last-packet rule said no)");
    }
    {
        Record r;
        r.Note(REAGENTS);
        r.Note(REAGENTS);
        Check(!r.Take(), "only reagents: no check");
    }
    {
        Record r;
        r.Note(bagIsWearable);
        Check(r.Take(), "tick one: a bag");
        r.Note(CLOTH);
        Check(r.Take(), "tick two: cloth");
        Check(!r.Take(), "nothing after");
    }
    {
        Record r;
        r.Note(CLOTH);
        r.Take();
        r.Note(bagIsWearable);
        Check(r.Take(), "a push after a take arms again");
    }
    {
        Record r;
        Check(!r.Take(), "a take with nothing noted is false");
    }
    {
        Record r;
        r.Note(CLOTH);
        r.Note(REAGENTS);
        Check(r.Take(), "cloth then reagents: the reagents do not disarm");
    }
}

template <typename Record>
bool Killed(bool bagIsWearable)
{
    passed = failed = 0;
    firstFailure = nullptr;
    Suite<Record>(bagIsWearable);
    return failed > 0;
}
}  // namespace

int main()
{
    Suite<EquipPushRecord>(BAG);
    int const realFailed = failed;
    if (realFailed)
        std::printf("FAILED: %s\n", firstFailure);
    int const realPassed = passed;

    int survivors = 0;
    struct Mutant
    {
        char const* name;
        bool killed;
    };
    char const* firstOfEach[5] = {};
    Mutant const mutants[] = {
        {"M1 the last push decides", Killed<LastPushDecides>(BAG)},
    };
    firstOfEach[0] = firstFailure;
    Mutant const m2 = {"M2 a take does not clear", Killed<TakeKeeps>(BAG)};
    char const* f2 = firstFailure;
    Mutant const m3 = {"M3 a bag is not wearable", Killed<BagsIgnored>(false)};
    char const* f3 = firstFailure;
    Mutant const m4 = {"M4 nothing is noted", Killed<NeverNotes>(BAG)};
    char const* f4 = firstFailure;
    Mutant const m5 = {"M5 a push that is not wearable disarms", Killed<NotWearableDisarms>(BAG)};
    char const* f5 = firstFailure;
    Mutant const all[] = {mutants[0], m2, m3, m4, m5};
    char const* const names[] = {firstOfEach[0], f2, f3, f4, f5};
    for (int i = 0; i < 5; ++i)
    {
        if (all[i].killed)
            std::printf("mutant %d fails: OK (%s: %s)\n", i + 1, all[i].name, names[i]);
        else
        {
            ++survivors;
            std::printf("mutant %d SURVIVES: %s\n", i + 1, all[i].name);
        }
    }

    std::printf("equip-push: %d passed, %d failed, %d mutants survived\n", realPassed, realFailed, survivors);
    return realFailed || survivors ? 1 : 0;
}
