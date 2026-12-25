// Standalone check of the match record's end facts and occasions (src/Bot/Debug/PvpTestRecordRules.h, PvP test bench
// VT6 and VT7): one case per field of the writer. Run from the repository root.
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include "PvpTestRecordRules.h"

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

bool Near(std::optional<double> value, double expected) { return value && std::fabs(*value - expected) < 1e-9; }
}  // namespace

int main()
{
    using namespace PvpTestRecordRules;

    // health, maxHealth, mana, maxMana
    EndState const living = MakeEndState(3000, 10000, 500, 8000, false);
    EndState const dead = MakeEndState(10000, 10000, 8000, 8000, true);
    Check(EndStateJson(living) == "\"health\":3000,\"maxHealth\":10000,\"mana\":500,\"maxMana\":8000",
          "the living: health and mana as read");
    Check(EndStateJson(dead) == "\"health\":0,\"maxHealth\":10000,\"mana\":0,\"maxMana\":8000",
          "a revived bot with a death counts as 0");
    Check(EndStateJson(EndState()) == "\"health\":null,\"maxHealth\":null,\"mana\":null,\"maxMana\":null",
          "a bot nobody read: null");

    // deathTimes: ms and order
    Check(DeathMs(9000, 10000, 45000) == 44000, "a death 1 s ago in a fight of 45 s");
    Check(DeathMs(10000, 10000, 45000) == 45000, "a death now is at the end of the fight");
    Check(DeathMs(100, 50000, 1000) == 0, "a death older than the fight is at its start");
    Check(DeathMs(0xFFFFFF00u, 0x100u, 1000) == 488, "the server clock wraps");
    std::vector<std::uint32_t> const all = {12, 7, 30};
    Check(DeathsJson({}, all) == "\"deathTimes\":[]", "no death");
    Check(DeathsJson({{41000, 12}, {45000, 30}}, all) ==
              "\"deathTimes\":[{\"ms\":41000,\"order\":2},{\"ms\":45000,\"order\":3}]",
          "the order counts the deaths of the whole match");

    // margin
    std::vector<EndState> const winners = {living, dead};
    Check(Near(Margin('A', "A", false, winners), 0.15), "the winners' health left over their full health");
    Check(Near(Margin('B', "A", false, winners), -0.15), "the losers: the same, negative");
    Check(Near(Margin('A', "", true, winners), 0.0) && Near(Margin('B', "", true, {}), 0.0), "a draw: 0");
    Check(!Margin('A', "", false, winners), "no result: none");
    Check(!Margin('A', "A", false, {EndState()}), "no health read: none");
    Check(!Margin('A', "A", false, {winners.front(), EndState()}), "one winner's health not read: none");
    Check(Near(Margin('B', "A", false, {dead}), 0.0) &&
              MarginJson(Margin('B', "A", false, {dead})) == "\"margin\":0.0000",
          "no winner left alive: 0, not -0");
    Check(MarginJson(-0.15) == "\"margin\":-0.1500" && MarginJson(std::nullopt) == "\"margin\":null", "margin text");

    // level, tickMs, fast
    Check(MatchJson(80, 20, true) == "\"level\":80,\"tickMs\":20,\"fast\":true", "level, tick length, fast");
    Check(MatchJson(0, 0, false) == "\"level\":null,\"tickMs\":null,\"fast\":false", "unknown level and tick: null");
    std::uint32_t away = 0;
    Check(CheckPresence(true, away) == Presence::There && CheckPresence(false, away) == Presence::Away &&
              CheckPresence(false, away) == Presence::Away && CheckPresence(true, away) == Presence::There && !away,
          "a loading screen passes and starts the count again");
    CheckPresence(false, away);
    CheckPresence(false, away);
    Check(CheckPresence(false, away) == Presence::Gone, "the third check in a row out of the world: gone");
    Check(MeanTickMs(1010, 50) == 20 && MeanTickMs(1030, 50) == 21 && MeanTickMs(5, 0) == 0, "the mean tick");

    // VT7: occasions
    OccasionStamp stamp;
    NoteOccasion(stamp, 5000);
    NoteOccasion(stamp, 9000);
    Check(stamp.Count == 2 && stamp.FirstStamp == 5000, "an occasion: counted, the first one's time kept");
    std::array<char const*, 2> const names = {"stoppableCast", "dangerCrossed"};
    std::array<OccasionFact, 2> const facts = {{{2, 5210}, {0, 0}}};
    Check(
        OccasionsJson(names, facts) ==
            "\"occasions\":{\"stoppableCast\":{\"n\":2,\"firstMs\":5210},\"dangerCrossed\":{\"n\":0,\"firstMs\":null}}",
        "occasions: every kind, no first time where none happened");

    CastMemory casts;
    Check(NewCast(casts, 1, 133, 1000, 750) && !NewCast(casts, 1, 133, 1500, 750) && !NewCast(casts, 1, 133, 2000, 750),
          "one cast is one occasion, also when a pushback moves its start");
    Check(NewCast(casts, 1, 133, 6000, 750) && NewCast(casts, 2, 133, 6000, 750) && NewCast(casts, 1, 116, 6000, 750),
          "the next cast, another caster and another spell are new");
    for (std::uint32_t spell = 0; spell < 8; ++spell)
        NewCast(casts, 3, spell, 7000, 750);
    Check(NewCast(casts, 1, 116, 6000, 750), "the oldest casts are forgotten");

    bool above = false;
    Check(!CrossedUp(above, 0.2f, 0.4f, 0.3f) && CrossedUp(above, 0.5f, 0.4f, 0.3f), "the line reached from below");
    Check(!CrossedUp(above, 0.35f, 0.4f, 0.3f) && !CrossedUp(above, 0.6f, 0.4f, 0.3f),
          "a value that stays near the line is one crossing");
    Check(!CrossedUp(above, 0.1f, 0.4f, 0.3f) && CrossedUp(above, 0.4f, 0.4f, 0.3f), "counts again after falling");

    // The samples
    MeleeSample sample = TakeMeleeSample(10000, 4.26f, 11000);
    Check(sample.Counted && sample.DistX10 == 43 && sample.NearMs == 1000, "a melee sample: distance x10, 1 s near");
    sample = TakeMeleeSample(10000, 12.0f, 11000);
    Check(sample.Counted && sample.DistX10 == 120 && sample.NearMs == 0, "a melee at 12 yd: sampled, not near");
    Check(TakeMeleeSample(10000, 3.0f, 19000).NearMs == SAMPLE_GAP_MAX_MS, "a long gap counts at most 2 s near");
    Check(TakeMeleeSample(0, 3.0f, 19000).NearMs == SAMPLE_MS, "the first sample counts one period");
    Check(!TakeMeleeSample(10000, 31.0f, 11000).Counted, "beyond 30 yd no sample");

    std::vector<Partner> partners = {
        {1, true, 20.0f, 80.0f}, {2, false, 10.0f, 0.0f}, {3, true, 50.0f, 10.0f}, {4, true, 30.0f, 40.0f}};
    OrderPartners(partners);
    Check(partners.size() == 2 && partners[0].Guid == 4 && partners[1].Guid == 1,
          "partners: the dead and the far one dropped, the most hurt first");
    std::vector<Partner> const three = {{1, true, 20.0f, 30.0f}, {2, true, 20.0f, 50.0f}, {3, true, 20.0f, 70.0f}};
    std::vector<Partner> kept = three;
    OrderPartners(kept, 2);
    std::vector<Partner> gone = three;
    OrderPartners(gone, 9);
    Check(kept[0].Guid == 2 && kept[1].Guid == 1 && kept[2].Guid == 3 && gone[0].Guid == 1 && gone[1].Guid == 2,
          "partners: the one out of sight first while watched, else the most hurt");
    Check(LostSightMs(true, 1000, 2000) == 1000 && LostSightMs(true, 1000, 9000) == SAMPLE_GAP_MAX_MS &&
              LostSightMs(false, 1000, 2000) == 0 && LostSightMs(true, 0, 2000) == 0,
          "sight lost: the gap between two samples, capped, only while lost");

    std::cout << "pvp-record: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
