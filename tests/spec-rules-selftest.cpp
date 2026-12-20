/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the Spec event's rule (src/Bot/Debug/SpecRules.h): a first reading writes, a repeat does not,
// a changed tab does, a bot without talents never does and a reset does not clear the last tab.
#include <iostream>

#include "SpecRules.h"

namespace
{
int passes = 0;
int failures = 0;

void Expect(bool ok, char const* what)
{
    if (ok)
        ++passes;
    else
    {
        ++failures;
        std::cout << "FAIL: " << what << "\n";
    }
}

SpecRules::Reading Read(uint32_t spent, uint8_t tab)
{
    SpecRules::Reading reading;
    reading.spent = spent;
    reading.tab = tab;
    return reading;
}
}  // namespace

int main()
{
    using namespace SpecRules;

    // a first reading writes and remembers the tab
    Verdict first = Changed(NO_LAST, Read(31, 2));
    Expect(first.write && first.newLast == 2, "first reading writes tab 2");
    Verdict firstZero = Changed(NO_LAST, Read(31, 0));
    Expect(firstZero.write && firstZero.newLast == 0, "tab 0 is a tab, not 'none'");

    // the same tab again writes nothing
    Verdict repeat = Changed(first.newLast, Read(40, 2));
    Expect(!repeat.write && repeat.newLast == 2, "same tab: no row");

    // another tab writes
    Verdict change = Changed(repeat.newLast, Read(12, 1));
    Expect(change.write && change.newLast == 1, "changed tab writes");

    // a bot without talents writes nothing, with or without a last
    Verdict none = Changed(NO_LAST, Read(0, 1));
    Expect(!none.write && none.newLast == NO_LAST, "no points, no last: nothing");
    Verdict noneLast = Changed(1, Read(0, 0));
    Expect(!noneLast.write && noneLast.newLast == 1, "a reset keeps the last tab");

    // a same-spec relearn after a reset writes nothing, a different one does
    Verdict relearn = Changed(noneLast.newLast, Read(1, 1));
    Expect(!relearn.write && relearn.newLast == 1, "relearn of the same tab: no row");
    Verdict respec = Changed(noneLast.newLast, Read(1, 2));
    Expect(respec.write && respec.newLast == 2, "relearn of another tab writes");

    // the amount packs class and level
    Expect(Amount(5, 80) == 5 * 256 + 80, "amount packs class and level");

    std::cout << "spec-rules: " << passes << " passed, " << failures << " failed\n";
    return failures ? 1 : 0;
}
