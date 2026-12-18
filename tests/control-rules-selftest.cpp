/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the crowd-control hold (src/Bot/Engine/ControlRules.h, combat-foundation CF14b, CF.139 to
// CF.142): I-CC1 (a hold is due only if every test holds, the mark skipping only the reasons), the fixed order of the
// first failing word over the whole input grid against an independent oracle, the held-by-tank, pack and overlap
// parts, the pick, the spell-level break test, and I-CC2 and I-CC3 (the shared control test: a seen claim of a
// breaking control reads as controlled; no claim, the core's answer). Exit code 1 on a failed check.
#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "ControlRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

using namespace ControlRules;

// The oracle: the failing tests as a list in the design's order, written apart from HoldDue
Word Oracle(HoldInput const& in)
{
    bool const m = in.marked;
    std::array<std::pair<Word, bool>, 11> tests = {{
        {Word::Target, in.isTarget && !m},
        {Word::Danger, !m && in.danger < 0.4f},
        {Word::Immune, !in.lands},
        {Word::Cast, !in.castOk},
        {Word::Health, !m && in.healthPct <= 65.0f},
        {Word::Tank, !m && in.heldByTank},
        {Word::Pack, !m && in.inPack},
        {Word::Controlled, in.controlled},
        {Word::Dr, in.dr == DrStep::Quarter || in.dr == DrStep::Immune},
        {Word::Claimed, in.claimed},
        {Word::Dot, in.toolBreaks && in.dot},
    }};
    for (auto const& t : tests)
        if (t.second)
            return t.first;
    return Word::None;
}

// Every check of I-CC1 spelled out for a unit the rule calls due
bool AllHold(HoldInput const& in)
{
    bool reasons = in.marked || (in.healthPct > 65.0f && !in.heldByTank && !in.inPack);
    bool danger = in.marked || in.danger >= 0.4f;
    bool notTarget = !in.isTarget || in.marked;
    return notTarget && danger && reasons && in.lands && in.castOk && !in.controlled && in.dr != DrStep::Quarter &&
           in.dr != DrStep::Immune && !in.claimed && !(in.toolBreaks && in.dot);
}

void Grid()
{
    std::uint64_t cells = 0;
    std::uint64_t due = 0;
    bool oracleOk = true;
    bool dueOk = true;
    bool notDueOk = true;
    for (int bits = 0; bits < (1 << 11); ++bits)
        for (float danger : {0.0f, 0.39f, 0.4f, 0.9f})
            for (float health : {0.0f, 64.0f, 65.0f, 66.0f, 100.0f})
                for (DrStep step : {DrStep::Full, DrStep::Half, DrStep::Quarter, DrStep::Immune})
                {
                    HoldInput in;
                    in.marked = bits & 1;
                    in.isTarget = bits & 2;
                    in.lands = bits & 4;
                    in.castOk = bits & 8;
                    in.heldByTank = bits & 16;
                    in.inPack = bits & 32;
                    in.controlled = bits & 64;
                    in.claimed = bits & 128;
                    in.toolBreaks = bits & 256;
                    in.dot = bits & 512;
                    in.danger = danger;
                    in.healthPct = health;
                    in.dr = step;
                    ++cells;
                    Word w = HoldDue(in);
                    oracleOk = oracleOk && w == Oracle(in);
                    if (w == Word::None)
                    {
                        ++due;
                        dueOk = dueOk && AllHold(in);
                    }
                    else
                        notDueOk = notDueOk && !AllHold(in);
                }
    Check(cells == 2048u * 4 * 5 * 4, "the grid has every cell");
    Check(oracleOk, "the first failing word is the oracle's in every cell of the grid");
    Check(dueOk, "I-CC1: a unit the rule calls due passes every test");
    Check(notDueOk, "I-CC1: a unit that fails a test is not due");
    Check(due > 0, "some cells are due");
}

HoldInput Free()
{
    HoldInput in;
    in.danger = 0.5f;
    in.healthPct = 100.0f;
    return in;
}

void Order()
{
    HoldInput in = Free();
    Check(HoldDue(in) == Word::None, "a free unit in a dangerous fight is due");
    in.isTarget = true;
    Check(HoldDue(in) == Word::Target, "the bot's target is no candidate");
    in.marked = true;
    Check(HoldDue(in) == Word::None, "the marked target is due");
    in = Free();
    in.danger = 0.39f;
    Check(HoldDue(in) == Word::Danger, "under the bar: the fight's danger");
    in.danger = 0.4f;
    Check(HoldDue(in) == Word::None, "at the bar: due");
    in.danger = 0.0f;
    in.marked = true;
    in.healthPct = 10.0f;
    in.heldByTank = true;
    in.inPack = true;
    Check(HoldDue(in) == Word::None, "the mark skips the danger and every reason");
    in.lands = false;
    Check(HoldDue(in) == Word::Immune, "the mark never skips a check: immune");
    in = Free();
    in.lands = false;
    in.castOk = false;
    Check(HoldDue(in) == Word::Immune, "immune before the cast test");
    in = Free();
    in.healthPct = 65.0f;
    Check(HoldDue(in) == Word::Health, "health at the bar is not above it");
    in.healthPct = 66.0f;
    Check(HoldDue(in) == Word::None, "health above the bar");
    in.heldByTank = true;
    Check(HoldDue(in) == Word::Tank, "held by a tank");
    in.inPack = true;
    Check(HoldDue(in) == Word::Tank, "tank before pack");
    in.heldByTank = false;
    Check(HoldDue(in) == Word::Pack, "in the pack's middle");
    in = Free();
    in.dr = DrStep::Half;
    Check(HoldDue(in) == Word::None, "half duration passes");
    in.dr = DrStep::Quarter;
    Check(HoldDue(in) == Word::Dr, "a quarter is refused");
    in.dr = DrStep::Immune;
    Check(HoldDue(in) == Word::Dr, "an immune step is refused");
    in = Free();
    in.dot = true;
    Check(HoldDue(in) == Word::None, "a damage over time stops no tool that damage does not break");
    in.toolBreaks = true;
    Check(HoldDue(in) == Word::Dot, "a damage over time stops a tool damage breaks");
    in.claimed = true;
    Check(HoldDue(in) == Word::Claimed, "claimed before dot");
    in.controlled = true;
    Check(HoldDue(in) == Word::Controlled, "controlled before claimed");
    Check(std::string(WordName(Word::Claimed)) == "claimed" && std::string(WordName(Word::Dr)) == "dr" &&
              std::string(WordName(Word::None)).empty() && std::string(WordName(Word::Target)).empty(),
          "the trace's words");
}

void Parts()
{
    Check(HeldByTank(true, true, false, true), "a group tank's victim");
    Check(!HeldByTank(false, true, false, true), "alone never");
    Check(!HeldByTank(true, true, true, true), "the bot itself is not a tank to spare");
    Check(!HeldByTank(true, false, false, true), "a pet is no tank");
    Check(!HeldByTank(true, true, false, false), "a player that is no tank");
    Check(InPackMiddle(3, 4.0f, 5.0f) && InPackMiddle(3, 5.0f, 5.0f), "the pack's middle, edge included");
    Check(!InPackMiddle(2, 1.0f, 5.0f), "two are no pack");
    Check(!InPackMiddle(3, 5.1f, 5.0f), "outside the pack");
    Check(!ControlBlocks(false, 5000, 1500), "no control, none blocks");
    Check(ControlBlocks(true, 5000, 1500), "a control with more time left than the cast blocks");
    Check(!ControlBlocks(true, 1500, 1500), "one that ends as this lands does not block");
    Check(!ControlBlocks(true, 1000, 1500), "one that ends before the cast lands does not block");
    Check(ControlBlocks(true, 1, 0), "an instant tool needs a free unit");
    Check(ControlBlocks(true, 0, 0), "an instant tool needs a free unit, whatever time is left");
    Check(ControlBlocks(true, -1, 1500), "an aura without an end blocks");
}

void Picks()
{
    std::vector<Due> due;
    Check(Pick(due, true) == NO_PICK, "no unit due, no pick");
    due = {{false, false, 5.0f}, {false, false, 9.0f}, {false, false, 9.0f}};
    Check(Pick(due, true) == 1, "the farthest from the tanks, the first on a tie");
    Check(Pick(due, false) == 0, "alone the first found");
    due[2].lacksRole = true;
    Check(Pick(due, true) == 2, "a unit lacking a tank or a damage dealer first");
    due[0].lacksRole = true;
    Check(Pick(due, true) == 0, "the first one lacking");
    due[1].marked = true;
    Check(Pick(due, true) == 1 && Pick(due, false) == 1, "the mark first, grouped or alone");
}

void Shared()
{
    std::array<EffectKind, 3> e{};
    Check(!ControlBreaks(e, true), "no effect, no control");
    e[1] = {true, AuraKind::Stun};
    Check(ControlBreaks(e, true), "a stun damage breaks");
    Check(!ControlBreaks(e, false), "a spell damage does not interrupt breaks nothing");
    for (AuraKind k : {AuraKind::Confuse, AuraKind::Fear, AuraKind::Root, AuraKind::Transform})
    {
        e[1] = {true, k};
        Check(ControlBreaks(e, true), "a breakable kind");
    }
    e[1] = {true, AuraKind::Other};
    e[2] = {false, AuraKind::Stun};
    Check(!ControlBreaks(e, true), "another aura, or an effect that applies none");
    Check(ReadsClaims(false, true) && !ReadsClaims(true, true) && !ReadsClaims(false, false),
          "the claims are read for a grouped bot and a unit without a breaking aura");
    // I-CC2 and I-CC3 over the four inputs
    bool cc2 = true;
    bool cc3 = true;
    for (int bits = 0; bits < 8; ++bits)
    {
        bool aura = bits & 1;
        bool grouped = bits & 2;
        bool claim = bits & 4;
        bool r = ControlledBy(aura, grouped, claim);
        cc2 = cc2 && (!(grouped && claim) || r);
        cc3 = cc3 && (claim || r == aura);
        cc3 = cc3 && (grouped || r == aura);
    }
    Check(cc2, "I-CC2: a grouped bot reads a breaking claim as controlled");
    Check(cc3, "I-CC3: with no claim, or alone, the core's answer");
    Check(!ControlledBy(false, false, true), "alone no claim is read");
}
}  // namespace

int main()
{
    Grid();
    Order();
    Parts();
    Picks();
    Shared();
    std::cout << "control-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
