// Standalone check of the match trace's rows for occasions, claims and stopped casts (src/Bot/MatchTraceRules.h, PvP
// test bench VT18c). Run from the repository root.
#include <iostream>
#include <string>

#include "MatchTraceRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    if (condition)
    {
        ++passed;
        return;
    }

    ++failed;
    std::cout << "FAIL: " << name << "\n";
}
}  // namespace

int main()
{
    using namespace MatchTraceRules;
    using GroupClaims::Intent;
    using GroupClaims::Kind;

    Check(OccasionJson(1200, 11, "stoppableCast") ==
              "{\"t\":1200,\"k\":\"occasion\",\"u\":11,\"kind\":\"stoppableCast\"}",
          "an occasion row");
    Check(ClaimJson(1300, 11, ClaimIndex(Kind::Dispel), 12, 988) ==
              "{\"t\":1300,\"k\":\"claim\",\"u\":11,\"what\":\"dispel\",\"tgt\":12,\"spell\":988}",
          "a press's claim names its spell");
    Check(ClaimJson(1300, 11, ClaimIndex(Intent::Retreat), 0, 0) ==
              "{\"t\":1300,\"k\":\"claim\",\"u\":11,\"what\":\"retreat\",\"tgt\":0}",
          "a goal has no spell");
    Check(TeamJson(1500, 11, "push", 22, 300, 45) ==
              R"({"t":1500,"k":"team","u":11,"phase":"push","tgt":22,"own":300,"enemy":45})",
          "a phase's row");
    Check(WindowJson(1500, 11, true, 22, 35, 5) ==
              R"({"t":1500,"k":"window","u":11,"open":true,"tgt":22,"points":35,"why":5})",
          "a window's row");
    Check(InterruptJson(1400, 22, 11, 2060, 1766) ==
              "{\"t\":1400,\"k\":\"interrupt\",\"u\":22,\"by\":11,\"spell\":2060,\"with\":1766}",
          "a stopped cast names its author and both spells");

    std::string names;
    for (Kind const kind : {Kind::Interrupt, Kind::Control, Kind::Dispel, Kind::Taunt})
        names += std::string(CLAIM_NAMES[ClaimIndex(kind)]) + " ";
    for (Intent const intent : {Intent::Target, Intent::Burst, Intent::Protect, Intent::Retreat})
        names += std::string(CLAIM_NAMES[ClaimIndex(intent)]) + " ";
    Check(names == "interrupt control dispel taunt target burst protect retreat ", "every claim has its own name");

    // The bounds the byte cap counts with (a row and its comma)
    std::uint32_t const ms = 9999999;
    std::uint64_t const guid = 9999999;
    std::uint32_t const spell = 999999;
    Check(OccasionJson(ms, guid, std::string(MAX_OCCASION_NAME, 'x')).size() + 1 <= OCCASION_BYTES, "occasion bound");
    for (std::uint8_t what = 0; what < CLAIM_NAMES.size(); ++what)
        Check(ClaimJson(ms, guid, what, guid, spell).size() + 1 <= CLAIM_BYTES, "claim bound");
    Check(InterruptJson(ms, guid, guid, spell, spell).size() + 1 <= INTERRUPT_BYTES, "interrupt bound");
    Check(TeamJson(ms, guid, "opening", guid, -10, 36000).size() + 1 <= TEAM_BYTES, "team bound");
    Check(WindowJson(ms, guid, false, guid, 90, 31).size() + 1 <= TEAM_BYTES, "window bound");

    // Who stopped a cast
    StopMemory stops;
    Check(!stops.Any() && !stops.Take(1, 22, 1000), "nothing stopped");
    stops.Note(1, 22, 2060, 1000);
    Check(stops.Any() && !stops.Take(1, 23, 1000) && !stops.Take(2, 22, 1000), "another unit or arena names nothing");
    Check(stops.Take(1, 22, 1001) == 2060, "the spell that hit the unit names the stop");
    Check(!stops.Take(1, 22, 1001) && !stops.Any(), "one stop has one author");
    stops.Note(1, 22, 2060, 1000);
    Check(!stops.Take(1, 22, 1000 + StopMemory::KEEP_MS + 1) && !stops.Any(),
          "a cast that broke off by itself is forgotten");
    stops.Note(1, 22, 2060, 0xFFFFFFFFu);
    Check(stops.Take(1, 22, 1) == 2060, "the clock may wrap");
    stops.Note(1, 22, 100, 1000);
    stops.Note(1, 23, 200, 1000);
    Check(stops.Take(1, 22, 1000) == 100 && stops.Any() && stops.Take(1, 23, 1000) == 200 && !stops.Any(),
          "one spell that stops two units names both");
    for (std::uint32_t n = 1; n <= 6; ++n)
        stops.Note(1, n, n, 1000);
    Check(!stops.Take(1, 2, 1000) && stops.Take(1, 6, 1000) == 6, "a full memory forgets the oldest");

    std::cout << "match-trace: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
