/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of what may break the bot's own cast (combat-foundation CF11, CF.81, CF.87 P3):
//  1. The table "what may break which cast": the own cast (preparing or channelled, its time left, the global cooldown
//     running), the asker's kind (Defensive, Interrupt, the area rule), the enemy cast's time and time left, the
//     answer on the GCD or off it, the natural busy stop on or off: whether the cast breaks, why, and whether the GCD
//     ends (a break while preparing ends it, a channel's does not).
//  2. I-C6: every break names a reason of the list (never None); the stopped row's reason for a named stop, an own
//     stop without a name (`other`) and a stop by someone else (none); the list's words are distinct.
//  3. Note 1 is reused, not restated: InterruptBreaks follows StopOwnCastForKick with the base's parameters.
//  4. The grep: no `cancel channel` row or action and no `<spell> channel check` trigger remains under src/.
//  5. I-C6 as CF.90 amends it: an answer the bot's pet casts (Spell Lock) never breaks, a Defensive or an Interrupt,
//     over a hard cast or a channel, the GCD running or not, the enemy's time left from 0 to beyond the own cast's;
//     the same asks without it decide as before.
//  6. KC11f: a cast reaction whose answer the own cast already is (the same spell chain, no unit target or cast at
//     the row's own unit) does not break it; the same spell at another unit (a Holy Light on a party member against
//     the paladin's own Defensive Holy Light) or another spell still does; the reaction engine asks that rule.
// Reads files relative to the current directory (the module root, as the selftests runner sets it).
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Bot/Engine /I src/Bot/Tactics /I <core>/src/common
//     tests/cast-break-selftest.cpp

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>

#include "CastBreakRules.h"
#include "OwnCastAnswer.h"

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
        std::printf("FAIL %s\n", what.c_str());
    }
}

using CastBreak::Asker;
using CastBreak::Reason;

struct Case
{
    char const* name;
    CastBreak::OwnCast own;
    CastBreak::Ask ask;
    bool breaks;
    Reason why;
    bool gcdEnds;
};

CastBreak::Ask Defensive(bool onGcd)
{
    CastBreak::Ask ask;
    ask.asker = Asker::Defensive;
    ask.answerOnGcd = onGcd;
    return ask;
}

CastBreak::Ask Interrupt(bool onGcd, std::uint32_t castMs, std::uint32_t leftMs, bool natural = false)
{
    CastBreak::Ask ask;
    ask.asker = Asker::Interrupt;
    ask.answerOnGcd = onGcd;
    ask.enemyCastMs = castMs;
    ask.enemyLeftMs = leftMs;
    ask.naturalBusyStop = natural;
    return ask;
}

CastBreak::Ask Area(bool holds)
{
    CastBreak::Ask ask;
    ask.asker = Asker::Area;
    ask.areaRowHolds = holds;
    return ask;
}

// own casts: a hard cast in its first 1.5 s (GCD running) or after it, a channel likewise
constexpr CastBreak::OwnCast HardEarly{false, 2000, true};
constexpr CastBreak::OwnCast HardLate{false, 800, false};
constexpr CastBreak::OwnCast HardEnding{false, 200, false};
constexpr CastBreak::OwnCast ChannelEarly{true, 6000, true};
constexpr CastBreak::OwnCast ChannelLate{true, 3000, false};

void TestTable()
{
    Case const cases[] = {
        // A Defensive always breaks once its answer can be cast; a channel's running GCD keeps a GCD defensive out
        {"defensive, hard cast, GCD running, answer on GCD", HardEarly, Defensive(true), true, Reason::Defensive, true},
        {"defensive, hard cast, answer off GCD", HardEarly, Defensive(false), true, Reason::Defensive, true},
        {"defensive, hard cast after its GCD", HardLate, Defensive(true), true, Reason::Defensive, true},
        {"defensive, hard cast ending", HardEnding, Defensive(true), true, Reason::Defensive, true},
        {"defensive, channel, GCD running, answer on GCD", ChannelEarly, Defensive(true), false, Reason::None, false},
        {"defensive, channel, GCD running, answer off GCD", ChannelEarly, Defensive(false), true, Reason::Defensive,
         false},
        {"defensive, channel after its GCD", ChannelLate, Defensive(true), true, Reason::Defensive, false},
        // An Interrupt: note 1 (an important enemy cast of 1.5 s or more; the own cast 0.3 s or more left and ending
        // within 0.1 s of the enemy's end or after it)
        {"interrupt, own ends after the enemy's", HardEarly, Interrupt(false, 2000, 1000), true, Reason::Interrupt,
         true},
        {"interrupt, own ends within the margin", HardLate, Interrupt(false, 2000, 900), true, Reason::Interrupt, true},
        {"interrupt, own ends first: finish, kick after", HardLate, Interrupt(false, 2500, 1500), false, Reason::None,
         false},
        {"interrupt, enemy cast not important", HardEarly, Interrupt(false, 1000, 900), false, Reason::None, false},
        {"interrupt, own cast nearly done", HardEnding, Interrupt(false, 2000, 100), false, Reason::None, false},
        {"interrupt, natural busy stop owns it", HardEarly, Interrupt(false, 2000, 1000, true), false, Reason::None,
         false},
        {"interrupt on GCD, hard cast, GCD running", HardEarly, Interrupt(true, 2000, 1000), true, Reason::Interrupt,
         true},
        {"interrupt on GCD, channel, GCD running", ChannelEarly, Interrupt(true, 3000, 2500), false, Reason::None,
         false},
        {"interrupt off GCD, channel", ChannelEarly, Interrupt(false, 3000, 2500), true, Reason::Interrupt, false},
        {"interrupt, channel after its GCD", ChannelLate, Interrupt(true, 2000, 1500), true, Reason::Interrupt, false},
        // The area rule: only a channel, only once its row no longer holds
        {"area, channel, row holds", ChannelLate, Area(true), false, Reason::None, false},
        {"area, channel, row gone", ChannelLate, Area(false), true, Reason::AreaEmpty, false},
        {"area, channel in its GCD, row gone", ChannelEarly, Area(false), true, Reason::AreaEmpty, false},
        {"area, hard cast, row gone", HardLate, Area(false), false, Reason::None, false},
    };
    for (Case const& c : cases)
    {
        CastBreak::Verdict const v = CastBreak::Decide(c.own, c.ask);
        Check(v.breaks == c.breaks, std::string(c.name) + ": breaks");
        Check(v.why == c.why, std::string(c.name) + ": why");
        Check(v.gcdEnds == c.gcdEnds, std::string(c.name) + ": GCD ends");
    }
}

// I-C6 over every combination: a break always names its asker's reason; no break names none
void TestInvariant()
{
    Asker const askers[] = {Asker::Defensive, Asker::Interrupt, Asker::Area};
    std::uint32_t const times[] = {0, 100, 299, 300, 1000, 1499, 1500, 3000};
    int combos = 0;
    int bad = 0;
    for (Asker asker : askers)
        for (bool channel : {false, true})
            for (bool gcd : {false, true})
                for (bool onGcd : {false, true})
                    for (bool natural : {false, true})
                        for (bool holds : {false, true})
                            for (std::uint32_t own : times)
                                for (std::uint32_t cast : times)
                                    for (std::uint32_t left : times)
                                    {
                                        CastBreak::Ask ask;
                                        ask.asker = asker;
                                        ask.answerOnGcd = onGcd;
                                        ask.enemyCastMs = cast;
                                        ask.enemyLeftMs = left;
                                        ask.naturalBusyStop = natural;
                                        ask.areaRowHolds = holds;
                                        CastBreak::Verdict const v = CastBreak::Decide({channel, own, gcd}, ask);
                                        Reason const expect = asker == Asker::Defensive   ? Reason::Defensive
                                                              : asker == Asker::Interrupt ? Reason::Interrupt
                                                                                          : Reason::AreaEmpty;
                                        ++combos;
                                        if (v.breaks ? v.why != expect : v.why != Reason::None)
                                            ++bad;
                                        if (v.gcdEnds != (v.breaks && !channel))
                                            ++bad;
                                        // a channel's GCD never ends; an answer on a running channel GCD never breaks
                                        if (channel && gcd && onGcd && asker != Asker::Area && v.breaks)
                                            ++bad;
                                        if (asker == Asker::Interrupt && natural && v.breaks)
                                            ++bad;
                                        if (asker == Asker::Area && !channel && v.breaks)
                                            ++bad;
                                    }
    Check(combos > 0 && bad == 0,
          "I-C6 over " + std::to_string(combos) + " combinations: " + std::to_string(bad) + " wrong");

    // The row's reason: named, an own stop without a name, someone else's
    Check(CastBreak::RowReason(Reason::HealNotNeeded, false, false) == Reason::HealNotNeeded, "row reason: named");
    Check(CastBreak::RowReason(Reason::Stuck, true, true) == Reason::Stuck, "row reason: named in the own update");
    Check(CastBreak::RowReason(Reason::None, true, false) == Reason::Other, "row reason: own update, unnamed");
    Check(CastBreak::RowReason(Reason::None, false, true) == Reason::Other, "row reason: by itself, unnamed");
    Check(CastBreak::RowReason(Reason::None, false, false) == Reason::None, "row reason: someone else's");

    std::set<std::string_view> words(CastBreak::REASON_WORDS.begin(), CastBreak::REASON_WORDS.end());
    Check(words.size() == CastBreak::REASON_WORDS.size(), "reason words distinct");
    Check(CastBreak::ReasonWord(Reason::Other) == "other" && CastBreak::ReasonWord(Reason::AreaEmpty) == "area empty",
          "reason words in the enum's order");
}

// Note 1 reused: the same answers as StopOwnCastForKick with the base's parameters
void TestNoteOne()
{
    ReactionReevalParams const params = CastBreak::KickParams();
    Check(params.Enable && params.ImportantCastMs == 1500 && params.MinOwnRemainingMs == 300 &&
              params.BusyMarginMs == 100,
          "base parameters: note 1's defaults, on");
    int bad = 0;
    for (std::uint32_t cast = 0; cast <= 3000; cast += 250)
        for (std::uint32_t left = 0; left <= cast; left += 125)
            for (std::uint32_t own = 0; own <= 3000; own += 125)
                if (CastBreak::InterruptBreaks(false, cast, left, own) != StopOwnCastForKick(params, cast, left, own))
                    ++bad;
    Check(bad == 0, "InterruptBreaks follows StopOwnCastForKick");
}

// CF.90: the pet's answer is the pet's cast and breaks none; without byPet the same asks still break where they did
void TestPet()
{
    std::uint32_t const owns[] = {0, 200, 800, 2000, 6000};
    std::uint32_t const lefts[] = {0, 100, 900, 1500, 2500, 7000};
    int combos = 0;
    int petBreaks = 0;
    int ownBreaks = 0;
    for (Asker asker : {Asker::Defensive, Asker::Interrupt})
        for (bool channel : {false, true})
            for (bool gcd : {false, true})
                for (bool onGcd : {false, true})
                    for (bool natural : {false, true})
                        for (std::uint32_t own : owns)
                            for (std::uint32_t left : lefts)
                            {
                                CastBreak::Ask ask =
                                    asker == Asker::Defensive
                                        ? Defensive(onGcd)
                                        : Interrupt(onGcd, std::max<std::uint32_t>(left, 2000), left, natural);
                                CastBreak::OwnCast const cast{channel, own, gcd};
                                CastBreak::Verdict const before = CastBreak::Decide(cast, ask);
                                ask.byPet = true;
                                CastBreak::Verdict const v = CastBreak::Decide(cast, ask);
                                ++combos;
                                if (v.breaks || v.why != Reason::None || v.gcdEnds)
                                    ++petBreaks;
                                if (before.breaks)
                                    ++ownBreaks;
                            }
    Check(combos > 0 && petBreaks == 0,
          "pet's answer over " + std::to_string(combos) + " asks: " + std::to_string(petBreaks) + " breaks");
    Check(ownBreaks > 0, "the same asks without byPet still break (" + std::to_string(ownBreaks) + ")");

    // The table's own cases, by the pet: none breaks; the area rule is the bot's channel and keeps its decision
    Check(!CastBreak::Decide(HardEarly,
                             []
                             {
                                 CastBreak::Ask a = Interrupt(false, 2000, 1000);
                                 a.byPet = true;
                                 return a;
                             }())
               .breaks,
          "pet interrupt over a hard cast the own interrupt would break");
    Check(!CastBreak::Decide(ChannelLate,
                             []
                             {
                                 CastBreak::Ask a = Defensive(true);
                                 a.byPet = true;
                                 return a;
                             }())
               .breaks,
          "pet defensive over a channel the own defensive would break");
    Check(CastBreak::Decide(HardEarly, Interrupt(false, 2000, 1000)).breaks &&
              CastBreak::Decide(ChannelLate, Defensive(true)).breaks,
          "the own answers in those cases break");
}

// KC11f: the own cast that already answers a row is kept; another unit or another spell still breaks it
void TestOwnAnswer()
{
    std::uint32_t const howl = 5484;      // Howl of Terror, rank 1: an area at the caster
    std::uint32_t const holyLight = 635;  // Holy Light, rank 1: cast at a unit
    std::uint32_t const coil = 6789;      // Death Coil, rank 1
    Check(CastBreak::OwnCastAnswers(howl, howl, false, false), "howl cast in progress answers its Defensive row");
    Check(!CastBreak::OwnCastAnswers(holyLight, holyLight, true, false),
          "holy light on a party member yields to the own Defensive holy light at self");
    Check(CastBreak::OwnCastAnswers(holyLight, holyLight, true, true), "holy light already at the row's unit is kept");
    Check(!CastBreak::OwnCastAnswers(coil, howl, false, false), "another spell's row still breaks the cast");
    Check(!CastBreak::OwnCastAnswers(coil, howl, true, true), "another spell at the same unit still breaks");
    Check(!CastBreak::OwnCastAnswers(0, 0, false, false), "no spell on either side answers nothing");
    Check(!CastBreak::OwnCastAnswers(howl, 0, false, false), "a row with no spell id answers nothing");
    // a channel at a unit: kept while the row names that unit, broken once the row's unit changed
    Check(CastBreak::OwnCastAnswers(coil, coil, true, true) && !CastBreak::OwnCastAnswers(coil, coil, true, false),
          "a cast at a unit: kept at the row's unit, broken at another");

    // The reaction engine asks the rule with the chains' first ranks, the spell's unit need and the row's unit
    std::ifstream in("src/Bot/Engine/ReactionEngine.cpp", std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    std::string const s = text.str();
    for (char const* needle :
         {"CastBreak::OwnCastAnswers(ownFirst, askFirst, needsUnit, atRowUnit)",
          "sSpellMgr->GetFirstSpellInChain(ownInfo->Id)", "sSpellMgr->GetFirstSpellInChain(askId)",
          "ownInfo->NeedsExplicitUnitTarget()", "own->spell->m_targets.GetUnitTarget() == reaction->GetTarget()"})
        Check(s.find(needle) != std::string::npos, std::string("ReactionEngine.cpp asks the rule: ") + needle);
}

// The grep: the class rows and triggers the area rule replaced are gone (comments included)
void TestGrep()
{
    int hits = 0;
    int files = 0;
    std::filesystem::path const root("src");
    if (!std::filesystem::exists(root))
    {
        Check(false, "grep: src/ not found (run from the module root)");
        return;
    }
    for (auto const& entry : std::filesystem::recursive_directory_iterator(root))
    {
        if (!entry.is_regular_file())
            continue;
        std::string const ext = entry.path().extension().string();
        if (ext != ".h" && ext != ".cpp")
            continue;
        ++files;
        std::ifstream in(entry.path(), std::ios::binary);
        std::stringstream text;
        text << in.rdbuf();
        std::string const s = text.str();
        for (char const* needle :
             {"\"cancel channel\"", "channel check\"", "CancelChannelAction", "ChannelCheckTrigger"})
            if (s.find(needle) != std::string::npos)
            {
                ++hits;
                std::printf("grep: %s in %s\n", needle, entry.path().string().c_str());
            }
    }
    Check(files > 100 && hits == 0,
          "grep: no cancel channel row or channel check trigger in " + std::to_string(files) + " files");
}
}  // namespace

int main()
{
    TestTable();
    TestInvariant();
    TestNoteOne();
    TestPet();
    TestOwnAnswer();
    TestGrep();
    std::printf("cast-break selftest: %d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
