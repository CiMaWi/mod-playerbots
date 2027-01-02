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
    Check(SetupJson(1600, 11, "hold now", 3, 45, true) ==
              R"({"t":1600,"k":"setup","u":11,"m":"hold now","row":3,"yd":45,"same":1})",
          "a set-up's row, the yards in tenths");
    Check(InterruptJson(1400, 22, 11, 2060, 1766) ==
              "{\"t\":1400,\"k\":\"interrupt\",\"u\":22,\"by\":11,\"spell\":2060,\"with\":1766}",
          "a stopped cast names its author and both spells");

    std::string names;
    for (Kind const kind : {Kind::Interrupt, Kind::Control, Kind::Dispel, Kind::Taunt})
        names += std::string(CLAIM_NAMES[ClaimIndex(kind)]) + " ";
    for (Intent const intent : {Intent::Target, Intent::Burst, Intent::Protect, Intent::Retreat, Intent::Hold})
        names += std::string(CLAIM_NAMES[ClaimIndex(intent)]) + " ";
    Check(names == "interrupt control dispel taunt target burst protect retreat hold ", "every claim has its own name");

    // The bounds the byte cap counts with (a row and its comma)
    std::uint32_t const ms = 9999999;
    std::uint64_t const guid = 9999999;
    std::uint32_t const spell = 999999;
    Check(OccasionJson(ms, guid, std::string(MAX_OCCASION_NAME, 'x')).size() + 1 <= OCCASION_BYTES, "occasion bound");
    for (std::uint8_t what = 0; what < CLAIM_NAMES.size(); ++what)
        Check(ClaimJson(ms, guid, what, guid, spell).size() + 1 <= CLAIM_BYTES, "claim bound");
    Check(InterruptJson(ms, guid, guid, spell, spell).size() + 1 <= INTERRUPT_BYTES, "interrupt bound");
    Check(TeamJson(ms, guid, "opening", guid, -10, 36000).size() + 1 <= TEAM_BYTES, "team bound");
    Check(SetupJson(ms, guid, "hold next", -1, 36000, false).size() + 1 <= SETUP_BYTES, "set-up bound");

    // Places and casts (pvp repairs VX12a)
    Check(PlaceIntervalMs(true) == 100 && PlaceIntervalMs(false) == 1000, "a forced trace samples every 100 ms");
    Place const place = {1.5f, -1234.567f, 3.0f, 6.2831f, 87, 42, 12, 4194305, true, 70, true};
    Check(PlaceJson(1000, 11, place) ==
              "{\"t\":1000,\"k\":\"pos\",\"u\":11,\"x\":1.50,\"y\":-1234.57,\"z\":3.00,\"o\":6.283,"
              "\"hp\":87,\"mp\":42,\"tg\":12,\"mov\":1,\"mf\":4194305,\"sp\":7.0,\"sl\":1}",
          "a place has health, mana, target, movement, speed and a slow");
    Check(CastJson(1100, 11, true, 118, 12, 1500) ==
              "{\"t\":1100,\"k\":\"cast_start\",\"u\":11,\"spell\":118,\"tgt\":12,\"ct\":1500}",
          "a cast's start has its cast time");
    Check(
        CastJson(2600, 11, false, 118, 12, 0) == "{\"t\":2600,\"k\":\"cast_finish\",\"u\":11,\"spell\":118,\"tgt\":12}",
        "a finish has none");
    Place const widest = {-99999.99f, -99999.99f, -99999.99f, 6.283f, 100, 100, guid, 0xFFFFFFFFu, true, 255, true};
    Check(PlaceJson(ms, guid, widest).size() + 1 <= PLACE_BYTES, "place bound");
    Check(CastJson(ms, guid, true, spell, guid, 9999999).size() + 1 <= CAST_BYTES, "cast bound");

    // The bounds: places have their own, so a long match of many players is whole (ten players, 100 ms, 30 minutes)
    Check(MAX_PLACES >= 10 * 10 * 1800, "the places of a 5v5 of half an hour fit");
    Budget whole(20000, 4194304, MAX_PLACES, 1536, 56);
    bool kept = true;
    for (std::uint32_t n = 0; n < 10 * 10 * 300; ++n)
        kept = kept && whole.Take(RowClass::Place, PLACE_BYTES);
    Check(kept && !whole.Cut(), "five minutes of a 5v5 are not cut");
    Check(whole.Take(RowClass::Event, CAST_BYTES) && whole.Events() == 1 && whole.Places() == 30000,
          "places leave the events' room alone");

    Budget few(50, 4194304, 30, 1536, 56);
    std::uint32_t taken = 0;
    for (std::uint32_t n = 0; n < 40; ++n)
        taken += few.Take(RowClass::Place, PLACE_BYTES) ? 1 : 0;
    Check(taken == 30 && few.Cut() && std::string_view(few.Reason()) == "places" && few.Dropped() == 10,
          "the place bound cuts and says so");
    Check(!few.Take(RowClass::Event, 80) && few.Take(RowClass::Death, 56), "after a cut only deaths are kept");

    Budget events(50, 4194304, 30, 1536, 56);
    taken = 0;
    for (std::uint32_t n = 0; n < 100; ++n)
        taken += events.Take(RowClass::Event, 80) ? 1 : 0;
    Check(taken == 50 - 12 && std::string_view(events.Reason()) == "events", "the event cap keeps a death reserve");

    Budget bytes(20000, 4096, 30, 1536, 56);
    while (bytes.Take(RowClass::Event, 96))
    {
    }
    Check(std::string_view(bytes.Reason()) == "bytes" && bytes.Bytes() <= 4096 - 16 * 56 &&
              bytes.Take(RowClass::Death, 56),
          "the byte cap keeps a death reserve");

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
