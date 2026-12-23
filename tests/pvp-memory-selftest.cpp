/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of what a bot keeps of world PvP over a logout (WP60): the killers (src/Ai/World/Pvp/PvpKeepRules.h:
// a repeat keeps one place, a full memory replaces the oldest, an ended entry is neither known nor written), the
// table's rows and SQL text read back as the same state, and the value a login starts with (FightEnthusiasm.h Restore:
// the saved value in place of the seed, with recovery only for the time in play). Build (Git Bash, module root):
//   clang-cl /nologo /std:c++20 /EHsc /W4 /WX /Od /I src/Ai/World/Pvp tests/pvp-memory-selftest.cpp
#define _CRT_SECURE_NO_WARNINGS  // std::sscanf for the rows, as on every other platform

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "FightEnthusiasm.h"
#include "PvpKeepRules.h"

using namespace WorldPvp;

namespace
{
constexpr uint32_t NOW = 1790000000;
constexpr uint32_t FOUR_HOURS = 4 * 3600;
constexpr uint32_t HOUR_MS = 3600 * 1000;
constexpr uint32_t BOT = 77;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::printf("FAIL %s\n", what.c_str());
    }
}

bool Near(double a, double b) { return std::fabs(a - b) < 1e-6; }

PvpKeep::Killers KilledByEach(std::vector<uint32_t> const& guids, uint32_t from)
{
    PvpKeep::Killers killers{};
    for (std::size_t i = 0; i < guids.size(); ++i)
        PvpKeep::Remember(killers, guids[i], from + static_cast<uint32_t>(i));
    return killers;
}

// The numbers of the INSERT's value lists, read back as the database would
PvpKeep::Kept Parse(std::string const& text)
{
    PvpKeep::Kept kept;
    std::size_t at = text.find("VALUES ");
    while (at != std::string::npos && (at = text.find('(', at)) != std::string::npos)
    {
        unsigned guid = 0;
        unsigned kind = 0;
        unsigned other = 0;
        double value = 0.0;
        unsigned time = 0;
        if (std::sscanf(text.c_str() + at, "(%u, %u, %u, %lf, %u)", &guid, &kind, &other, &value, &time) != 5 ||
            guid != BOT)
            return {};
        PvpKeep::AddRow(kept, {static_cast<uint8_t>(kind), other, value, time});
        ++at;
    }
    return kept;
}

void TestKillers()
{
    PvpKeep::Killers killers{};
    Check(PvpKeep::Count(killers, NOW) == 0 && PvpKeep::Latest(killers, NOW) == 0, "killers: none at first");
    Check(!PvpKeep::Knows(killers, 0, NOW), "killers: a free place is nobody");

    PvpKeep::Remember(killers, 11, NOW);
    Check(PvpKeep::Knows(killers, 11, NOW) && PvpKeep::Knows(killers, 11, NOW + FOUR_HOURS - 1),
          "killers: known for four hours");
    Check(!PvpKeep::Knows(killers, 11, NOW + FOUR_HOURS), "killers: forgotten after four hours");
    Check(!PvpKeep::Knows(killers, 12, NOW), "killers: a stranger is not known");

    PvpKeep::Remember(killers, 11, NOW + 60);
    Check(PvpKeep::Count(killers, NOW + 60) == 1 && PvpKeep::Knows(killers, 11, NOW + FOUR_HOURS + 59),
          "killers: a second kill keeps one place and starts the four hours again");

    PvpKeep::Remember(killers, 0, NOW);
    Check(PvpKeep::Count(killers, NOW + 60) == 1, "killers: guid 0 is not remembered");
}

void TestFull()
{
    PvpKeep::Killers killers = KilledByEach({1, 2, 3, 4}, NOW);
    Check(PvpKeep::Count(killers, NOW + 10) == 4, "full: four are known");
    PvpKeep::Remember(killers, 5, NOW + 10);
    Check(PvpKeep::Count(killers, NOW + 10) == 4 && !PvpKeep::Knows(killers, 1, NOW + 10), "full: the oldest goes");
    Check(PvpKeep::Knows(killers, 2, NOW + 10) && PvpKeep::Knows(killers, 3, NOW + 10) &&
              PvpKeep::Knows(killers, 4, NOW + 10) && PvpKeep::Knows(killers, 5, NOW + 10),
          "full: the three others and the new one stay");
    Check(PvpKeep::Latest(killers, NOW + 10) == 5, "full: the new one is the latest");

    // Age counts from the last kill, not from the first
    killers = KilledByEach({1, 2, 3, 4}, NOW);
    PvpKeep::Remember(killers, 1, NOW + 10);
    PvpKeep::Remember(killers, 5, NOW + 11);
    Check(PvpKeep::Knows(killers, 1, NOW + 11) && !PvpKeep::Knows(killers, 2, NOW + 11),
          "full: a killer who killed again is not the oldest");

    // Loaded rows come in any order: one that ends before all four known ones takes no place, nor does an older row of
    // a killer already known
    killers = KilledByEach({1, 2, 3, 4}, NOW);
    PvpKeep::Killers const before = killers;
    PvpKeep::Put(killers, {5, NOW + FOUR_HOURS - 60});
    PvpKeep::Put(killers, {3, NOW + 60});
    Check(killers == before, "full: an older row replaces nothing");

    // An ended entry gives its place before any live one
    killers = KilledByEach({1}, NOW);
    for (uint32_t guid = 2; guid <= 4; ++guid)
        PvpKeep::Remember(killers, guid, NOW + 3600);
    uint32_t const later = NOW + FOUR_HOURS;
    PvpKeep::Remember(killers, 5, later);
    Check(PvpKeep::Count(killers, later) == 4 && PvpKeep::Knows(killers, 2, later) && PvpKeep::Knows(killers, 5, later),
          "full: an ended entry is replaced first");
}

void TestWritten()
{
    PvpKeep::Killers killers = KilledByEach({1, 2}, NOW);
    PvpKeep::Remember(killers, 3, NOW + 3600);
    uint32_t const later = NOW + FOUR_HOURS + 1;  // the first two have ended
    PvpKeep::Kept const kept = PvpKeep::Make(41.5, killers, later);
    std::vector<PvpKeep::Row> const rows = PvpKeep::RowsOf(kept);
    Check(rows.size() == 2 && rows[1].other == 3, "written: ended entries are left out");
    std::string const text = PvpKeep::InsertText(BOT, kept);
    Check(std::count(text.begin(), text.end(), '(') == 3, "written: the text has the value and the live killer only");
    Check(PvpKeep::InsertText(BOT, {}).empty(), "written: nothing kept, nothing inserted");
    Check(PvpKeep::DeleteText(BOT) == "DELETE FROM playerbots_bot_pvp WHERE guid = 77",
          "written: the delete is one bot's");
}

void TestRoundTrip()
{
    for (double const value : {0.0, 100.0, 1.0 / 3.0, 66.66666666666667, 1e-7, 99.99999999999999})
    {
        PvpKeep::Kept const kept = PvpKeep::Make(value, KilledByEach({5, 4000000000u, 9, 2}, NOW - 100), NOW);
        Check(Parse(PvpKeep::InsertText(BOT, kept)) == kept, "round trip: value " + std::to_string(value));
    }
    PvpKeep::Kept const calm = PvpKeep::Make(12.25, {}, NOW);
    Check(Parse(PvpKeep::InsertText(BOT, calm)) == calm, "round trip: no killer");

    // The rows come in any order, and more than four keep the latest four
    PvpKeep::Kept many;
    for (uint32_t const guid : {3u, 6u, 1u, 5u, 2u, 4u})
        PvpKeep::AddRow(many, {1, guid, 0.0, NOW + guid});
    PvpKeep::AddRow(many, {9, 8, 0.0, NOW + 99});
    Check(PvpKeep::Count(many.killers, NOW) == 4 && !PvpKeep::Knows(many.killers, 1, NOW) &&
              !PvpKeep::Knows(many.killers, 2, NOW) && !PvpKeep::Knows(many.killers, 8, NOW) && !many.enthusiasm,
          "load: too many killers keep the latest four, an unknown kind is left out");
}

void TestRestore()
{
    EnthusiasmValues const v = FromConfig(WorldPvpConfig());

    // Saved while engaged: settled first, so the drain up to the save is in the value
    BotEnthusiasm before;
    before.seeded = true;
    before.state = {80.0, 1000};
    before.engaged = true;
    uint32_t const saveMs = 1000 + 60 * 1000;
    PvpKeep::Remember(before.killers, 21, NOW);
    PvpKeep::Kept const kept = PvpKeep::Make(ValueAt(before, saveMs, v), before.killers, NOW);
    Check(kept.enthusiasm && Near(*kept.enthusiasm, 80.0 - v.depletionPerMinute),
          "restore: the saved value is settled");

    // Two hours offline, another ms clock
    uint32_t const loginMs = 5000;
    BotEnthusiasm after;
    Restore(after, kept, loginMs, NOW + 7200, v);
    Seed(after, UINT32_MAX, loginMs, v);
    Check(after.seeded && after.restored && !after.engaged, "restore: marked as restored, not engaged");
    Check(Near(ValueAt(after, loginMs, v), *kept.enthusiasm), "restore: the time offline gives nothing");
    Check(Near(after.seed, *kept.enthusiasm), "restore: the seed does not replace the value");
    Check(Near(ValueAt(after, loginMs + HOUR_MS, v), *kept.enthusiasm + v.recoveryPerHour),
          "restore: an hour in play recovers as before");
    Check(PvpKeep::Knows(after.killers, 21, NOW + 7200), "restore: the killer is still known");

    BotEnthusiasm late;
    Restore(late, kept, loginMs, NOW + FOUR_HOURS, v);
    Check(late.killers == PvpKeep::Killers{} && late.restored, "restore: an ended killer is dropped, the value stays");

    Restore(after, PvpKeep::Make(1.0, {}, NOW), loginMs, NOW, v);
    Check(Near(after.state.value, *kept.enthusiasm), "restore: only on first use");

    // Killers alone: the value is drawn
    PvpKeep::Kept noValue;
    PvpKeep::Remember(noValue.killers, 22, NOW);
    BotEnthusiasm drawn;
    Restore(drawn, noValue, loginMs, NOW, v);
    Seed(drawn, UINT32_MAX, loginMs, v);
    Check(!drawn.restored && Near(drawn.state.value, v.max) && PvpKeep::Knows(drawn.killers, 22, NOW),
          "restore: without a value the seed draws it, the killers stay");

    BotEnthusiasm high;
    Restore(high, PvpKeep::Make(250.0, {}, NOW), loginMs, NOW, v);
    Check(Near(high.state.value, v.max), "restore: held within the scale");
}
}  // namespace

int main()
{
    TestKillers();
    TestFull();
    TestWritten();
    TestRoundTrip();
    TestRestore();
    std::printf("pvp-memory-selftest: %d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
