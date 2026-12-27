/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the population rules (src/Bot/PopulationPolicy.h): the rotation schedule, the retirement of
// surplus bots, the roster's count change (".playerbots population resize"), the startup factory's refill, the
// roster in memory (src/Bot/PopulationRoster.h), the logout rule, the level-1 stream (GP12) and its replacement at the
// ceiling (GP13d), the protection by a circle's shared past (LC20e), the startup factory's account count, each printing
// its own check count, then the creation fixture's plans 2000 -> 2050 -> 1950 as the console logs them and the
// stream's share table (GP.30). "--full" runs the longer rotation, retirement and stream simulations; "--seed N"
// starts the stream's random runs at N (default 1).
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <set>
#include <string>
#include <vector>

#include "BotCircleRules.h"
#include "PopulationPolicySim.h"

namespace
{
// A bot's protection by its circle: its guid, the circle's bots and those that hold a shared statement
using CircleRule =
    std::function<uint32_t(uint32_t, std::vector<uint32_t> const&, std::function<bool(uint32_t)> const&)>;

// What the rule breaks for each bot of a circle of none, two or three, whoever holds a shared statement: the
// retirement's pick and the stream's replacement with this bot as their only candidate
std::set<std::string> CircleBreaks(CircleRule const& rule)
{
    using namespace PopulationPolicy;
    std::vector<StreamPair> const pairs = StreamWotlkPairs();
    std::vector<StreamCell> const cells = StreamShares(pairs);
    std::vector<StreamCell> const deathKnightCells = StreamDeathKnightShares(pairs);
    StreamCensus const census = StreamCount(std::vector<StreamBot>(40, StreamBot{1, 1, 80}));
    StreamSettings settings;
    settings.perHour = 30;
    settings.ceiling = 40;

    std::set<std::string> broken;
    for (std::vector<uint32_t> const& members : {std::vector<uint32_t>{}, {1, 2}, {1, 2, 3}})
        for (uint32_t holders = 0; holders < 8; ++holders)
            for (uint32_t guid = 1; guid <= 3; ++guid)
            {
                auto holds = [holders](uint32_t member) { return (holders >> (member - 1) & 1) != 0; };
                bool told = false;
                for (uint32_t const member : members)
                    told = told || (member != guid && holds(member));

                bool const inCircle = std::find(members.begin(), members.end(), guid) != members.end();
                if (!inCircle && !members.empty())
                    continue;

                uint32_t const protect = rule(guid, members, holds);
                bool const retired = !SelectRetirees({{guid, 80, 0, protect}}, {{80, 80, 2, 1.0}}, 0, 1, 1).empty();
                bool const replaced = StreamReplacePick(cells, deathKnightCells, census, settings, StreamWave(),
                                                        {{guid, 1, 1, 80, 0, protect}}, 80, 1)
                                          .guid == guid;
                if (told && retired)
                    broken.insert("a bot the shared past tells of is retired");
                if (told && replaced)
                    broken.insert("a bot the shared past tells of is replaced");
                if (!told && (!retired || !replaced))
                    broken.insert("a bot no other's past tells of is kept");
            }

    return broken;
}

uint32_t CircleSelftest(std::vector<std::string>& failures)
{
    uint32_t checks = 0;
    auto check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("circle: " + what);
    };

    CircleRule const real =
        [](uint32_t guid, std::vector<uint32_t> const& members, std::function<bool(uint32_t)> const& holds)
    { return CircleRules::RetireProtectOf(guid, members, holds); };
    for (std::string const& broken : CircleBreaks(real))
        check(false, broken);

    check(PopulationPolicy::RetireReasons(PopulationPolicy::RetireCircle, 0, 0) == "circle", "the protection's word");
    std::set<std::string> const without =
        CircleBreaks([](uint32_t, std::vector<uint32_t> const&, std::function<bool(uint32_t)> const&) { return 0u; });
    check(without.contains("a bot the shared past tells of is retired") &&
              without.contains("a bot the shared past tells of is replaced"),
          "the mutant without the protection is found, in the retirement and in the replacement");
    check(!CircleBreaks([&real](uint32_t, std::vector<uint32_t> const& members,
                                std::function<bool(uint32_t)> const& holds) { return real(0, members, holds); })
               .empty(),
          "the mutant that keeps a bot for its own past is found");
    check(
        !CircleBreaks([&real](uint32_t guid, std::vector<uint32_t> const& members, std::function<bool(uint32_t)> const&)
                      { return real(guid, members, [](uint32_t) { return true; }); })
             .empty(),
        "the mutant that keeps every bot of a circle is found");
    return checks;
}

// The account count of the startup factory: which rows of playerbots_account_type raise it
uint32_t AccountCountSelftest(std::vector<std::string>& failures)
{
    using namespace PopulationPolicy;
    uint32_t checks = 0;
    auto check = [&](uint32_t got, uint32_t expected, std::string const& what)
    {
        ++checks;
        if (got != expected)
            failures.push_back("accounts: " + what + ": " + std::to_string(got) + ", expected " +
                               std::to_string(expected));
    };
    auto add = [](std::vector<AccountRow>& rows, uint32_t count, AccountRow const& row)
    { rows.insert(rows.end(), count, row); };
    AccountRow const ownRnd{1, true, true};
    AccountRow const ownAddClass{2, true, true};
    AccountRow const ownPlain{0, true, true};
    AccountRow const ownEmpty{0, false, true};
    AccountRow const otherRnd{1, true, false};
    AccountRow const otherAddClass{2, true, false};

    // The types at a start: a kind that is switched off clears its own rows, never another prefix's
    check(AccountTypeAtStart(ownRnd, true, true), 1, "random bots on: an own RNDbot account stays one");
    check(AccountTypeAtStart(ownAddClass, true, true), 2, "pool on: an own AddClass account stays one");
    check(AccountTypeAtStart(ownRnd, false, true), 0, "no random bots: an own RNDbot account is unassigned");
    check(AccountTypeAtStart(ownAddClass, false, true), 2, "no random bots: an own AddClass account stays one");
    check(AccountTypeAtStart(ownRnd, true, false), 1, "no pool: an own RNDbot account stays one");
    check(AccountTypeAtStart(ownAddClass, true, false), 0, "no pool: an own AddClass account is unassigned");
    check(AccountTypeAtStart(ownPlain, false, false), 0, "both off: an own unassigned account stays unassigned");
    check(AccountTypeAtStart(otherRnd, false, false), 1, "no random bots: another prefix's RNDbot account stays one");
    check(AccountTypeAtStart(otherAddClass, false, false), 2, "no pool: another prefix's AddClass account stays one");

    // lab1 on 2026-12-24: 600 accounts of a second prefix are type 1
    AccountNeeds const lab{10, 50, 0};
    std::vector<AccountRow> lab1;
    add(lab1, 60, ownRnd);
    add(lab1, 50, ownAddClass);
    add(lab1, 5340, ownPlain);
    add(lab1, 600, ownEmpty);
    add(lab1, 600, otherRnd);
    check(CountAccounts(lab1, lab).total, 5450, "lab1 covers its own accounts with characters");
    check(CountAccounts(lab1, lab).otherPrefix, 600, "lab1 names the accounts of the other prefix");
    check(CountAccounts(lab1, lab).unused, 600, "lab1 names its own empty accounts");

    // The invariant: a start makes no account when the last one covered what is needed. The factory makes and fills
    // the own accounts 0 .. total - 1, so a second start finds them all.
    auto nextStart = [&](uint32_t typed, uint32_t total, AccountRow const& made)
    {
        std::vector<AccountRow> rows;
        add(rows, typed, ownRnd);
        add(rows, total - typed, made);
        add(rows, 600, otherRnd);
        add(rows, 5, {2, true, false});
        add(rows, 7, {0, true, false});
        return CountAccounts(rows, {20, 50, 0}).total;
    };
    std::vector<AccountRow> few;
    add(few, 5, ownRnd);
    add(few, 600, otherRnd);
    uint32_t const first = CountAccounts(few, {20, 50, 0}).total;
    check(first, 70, "too few own accounts: the other prefix covers none of what is missing");
    check(nextStart(5, 70, ownPlain), 70, "the next start makes none (the accounts were filled)");
    check(nextStart(5, 70, ownEmpty), 70, "the next start makes none (a capped refill left them empty)");

    check(CountAccounts({}, {20, 50, 0}).total, 70, "a fresh realm gets what is needed");
    std::vector<AccountRow> foreign;
    add(foreign, 9, otherRnd);
    add(foreign, 9, {2, true, false});
    add(foreign, 9, {0, true, false});
    add(foreign, 9, {0, false, false});
    check(CountAccounts(foreign, {20, 50, 0}).total, 70, "rows of another prefix alone: as a fresh realm");
    check(CountAccounts(foreign, {20, 50, 0}).otherPrefix, 36, "every type of the other prefix is skipped");
    check(CountAccounts(foreign, {20, 50, 0}).unused, 0, "an empty account of the other prefix is named once");

    // One prefix: the shares of the unassigned accounts, as before
    std::vector<AccountRow> one;
    add(one, 15, ownRnd);
    add(one, 40, ownAddClass);
    check(CountAccounts(one, {20, 50, 0}).total, 70, "one prefix: both shortfalls are made");
    add(one, 8, ownPlain);
    check(CountAccounts(one, {20, 50, 0}).total, 70, "one prefix: the unassigned ones cover a part");
    add(one, 32, ownPlain);
    check(CountAccounts(one, {20, 50, 0}).total, 95, "one prefix: unassigned ones above the need stay covered");
    check(CountAccounts(one, {5, 0, 0}).total, 95, "one prefix: a smaller need drops no account");

    check(CountAccounts(one, {20, 50, 200}).total, 200, "a larger configured count is taken");
    check(CountAccounts(one, {20, 50, 80}).total, 95, "a smaller configured count is not");
    check(CountAccounts(one, {20, 50, 80}).calculated, 95, "the warning names the calculated count");
    return checks;
}
}  // namespace

int main(int argc, char** argv)
{
    bool full = false;
    uint32_t seed = 1;
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--full") == 0)
            full = true;
        else if (std::strcmp(argv[i], "--seed") == 0 && i + 1 < argc)
            seed = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));

    std::vector<std::string> failures;
    uint32_t const rotation = PopulationPolicy::RotationSelftest(failures, full);
    uint32_t const retire = PopulationPolicy::RetireSelftest(failures, full);
    uint32_t const resize = PopulationPolicy::ResizeSelftest(failures);
    uint32_t const refill = PopulationPolicy::RefillSelftest(failures);
    uint32_t const roster = PopulationPolicy::RosterSelftest(failures);
    uint32_t const logout = PopulationPolicy::LogoutSelftest(failures);
    uint32_t const stream = PopulationPolicy::StreamSelftest(failures, full, seed);
    uint32_t const replace = PopulationPolicy::ReplaceSelftest(failures, full, seed);
    uint32_t const circle = CircleSelftest(failures);
    uint32_t const accounts = AccountCountSelftest(failures);
    uint32_t const checks =
        rotation + retire + resize + refill + roster + logout + stream + replace + circle + accounts;
    for (std::string const& failure : failures)
        std::cout << "FAIL " << failure << "\n";

    std::cout << "rotation: " << rotation << " checks\n";
    std::cout << "retire: " << retire << " checks\n";
    std::cout << "resize: " << resize << " checks\n";
    std::cout << "refill: " << refill << " checks\n";
    std::cout << "logout: " << logout << " checks\n";
    std::cout << "stream: " << stream << " checks, random runs from seed " << seed << "\n";
    std::cout << "replace: " << replace << " checks\n";
    std::cout << "circle: " << circle << " checks\n";
    std::cout << "accounts: " << accounts << " checks\n";

    std::vector<PopulationPolicy::ResizeRange> grow = PopulationPolicy::ResizeCreationFixture();
    PopulationPolicy::ResizePlan(grow, 2050);
    std::cout << "plan 2000 -> 2050: " << PopulationPolicy::ResizePlanText(grow) << "\n";
    std::vector<PopulationPolicy::ResizeRange> shrink = PopulationPolicy::ResizeApply(grow);
    PopulationPolicy::ResizePlan(shrink, 1950);
    std::cout << "plan 2050 -> 1950: " << PopulationPolicy::ResizePlanText(shrink) << "\n";
    std::cout << "stream shares, % of the team, then of the race:\n";
    for (std::string const& line :
         PopulationPolicy::StreamShareText(PopulationPolicy::StreamShares(PopulationPolicy::StreamWotlkPairs())))
        std::cout << line << "\n";

    std::cout << "population selftest: " << checks << " checks, " << failures.size() << " failures"
              << (failures.empty() ? " (PASS)" : "") << "\n";
    return failures.empty() ? 0 : 1;
}
