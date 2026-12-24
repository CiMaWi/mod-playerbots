/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of who partners whom (src/Bot/Factory/PartnerRules.h). Exit code 1 on a failed check.
#include <cmath>
#include <cstdint>
#include <iostream>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "PartnerRules.h"

using namespace PartnerRules;

namespace
{
int failed = 0;
int checks = 0;

void Check(bool ok, std::string const& what)
{
    ++checks;
    if (ok)
        return;
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

std::vector<std::string> const Specs = {"deathknight/blooddps",
                                        "deathknight/frostdps",
                                        "deathknight/unholydps",
                                        "druid/balance",
                                        "druid/feraldps",
                                        "druid/resto",
                                        "hunter/beast",
                                        "hunter/marks",
                                        "hunter/surv",
                                        "mage/arcane",
                                        "mage/fire",
                                        "mage/frost",
                                        "paladin/holy",
                                        "paladin/prot",
                                        "paladin/retrib",
                                        "priest/disc",
                                        "priest/holy",
                                        "priest/shadow",
                                        "rogue/assas",
                                        "rogue/combat",
                                        "rogue/subtle",
                                        "shaman/elem",
                                        "shaman/enhance",
                                        "shaman/resto",
                                        "warlock/afflic",
                                        "warlock/demo",
                                        "warlock/destro",
                                        "warrior/arms",
                                        "warrior/fury",
                                        "warrior/prot"};

class Rng
{
public:
    explicit Rng(std::uint32_t seed) : _random(seed) {}
    float operator()() { return static_cast<float>(_random() >> 8) / static_cast<float>(1u << 24); }

private:
    std::mt19937 _random;
};

std::vector<Partner> Bots(std::size_t count, Rng& roll)
{
    std::vector<Partner> bots;
    for (std::size_t i = 0; i < count; ++i)
        bots.push_back(
            {Specs[static_cast<std::size_t>(roll() * Specs.size()) % Specs.size()], true, 20.0f + 60.0f * roll()});

    return bots;
}

// A made-up table: the later a spec stands in the list, the stronger, from -1 to 1
CompStrength::SizeTable Strengths()
{
    CompStrength::SizeTable table;
    for (std::size_t i = 0; i < Specs.size(); ++i)
        table.Specs[Specs[i]] = -1.0f + 2.0f * static_cast<float>(i) / static_cast<float>(Specs.size() - 1);

    return table;
}

struct Ladder
{
    std::vector<std::vector<std::size_t>> Teams;
    Field Known;
    std::uint32_t Short = 0;
};

// Founds teams as LadderTeams does: a founder, then partners by the rule
Ladder Found(std::vector<Partner> const& bots, std::uint32_t size, std::uint32_t wanted, float percentile,
             CompStrength::SizeTable const* strengths, std::uint32_t seed)
{
    Rng roll(seed);
    Settings const settings;
    Ladder out;
    out.Known.LineUpCap = LineUpCap(wanted);
    std::vector<bool> taken(bots.size(), false);
    for (std::size_t founder = 0; founder < bots.size() && out.Teams.size() < wanted; ++founder)
    {
        if (taken[founder])
            continue;

        Team team{size, percentile, HealerExpected(size, static_cast<std::uint32_t>(out.Teams.size())), {}};
        team.Members.push_back(bots[founder]);
        std::vector<bool> trial = taken;
        trial[founder] = true;
        std::vector<std::size_t> members = Fill(team, bots, trial, strengths, out.Known, settings, roll);
        if (members.size() + 1 < size)
        {
            ++out.Short;
            continue;
        }

        taken = std::move(trial);
        members.insert(members.begin(), founder);
        std::vector<std::string> specs;
        for (std::size_t i : members)
            specs.push_back(bots[i].Spec);

        out.Known.Add(specs, size);
        out.Teams.push_back(std::move(members));
    }

    return out;
}

float MeanStrength(Ladder const& ladder, std::vector<Partner> const& bots, CompStrength::SizeTable const& table)
{
    float sum = 0.0f;
    for (std::vector<std::size_t> const& team : ladder.Teams)
        for (std::size_t i : team)
            sum += CompStrength::SpecStrength(table, bots[i].Spec);

    return sum / static_cast<float>(ladder.Teams.size());
}

void TestScore()
{
    Settings const settings;
    Field const none;
    CompStrength::SizeTable const table = Strengths();
    Team team{2, 0.0f, false, {{"priest/disc", true, 50.0f}}};
    Partner const mage{"mage/frost", true, 52.0f};
    Partner far = mage;
    far.Skill = 85.0f;
    Check(Score(team, mage, nullptr, none, settings) > Score(team, far, nullptr, none, settings),
          "closer skill scores higher");
    team.Percentile = 1.0f;
    Check(Score(team, far, nullptr, none, settings) == Unfit, "the top refuses a gap of 35 points");
    team.Percentile = 0.0f;
    Check(Score(team, far, nullptr, none, settings) > 0.0f, "the bottom takes it");
    Partner unknown{"mage/frost", false, 0.0f};
    Check(Score(team, unknown, nullptr, none, settings) > 0.0f, "an unknown skill is neutral");

    Partner const weak{"deathknight/blooddps", true, 50.0f};
    Partner const strong{"warrior/fury", true, 50.0f};
    Check(Score(team, strong, &table, none, settings) > Score(team, weak, &table, none, settings),
          "the stronger line-up scores higher");
    Check(std::fabs(Score(team, strong, nullptr, none, settings) - Score(team, weak, nullptr, none, settings)) < 1e-6f,
          "without strengths two damage dealers of other classes are alike");
    Check(Score(team, {"priest/shadow", true, 50.0f}, nullptr, none, settings) <
              Score(team, strong, nullptr, none, settings),
          "without strengths the same class is worse");

    Field common;
    common.Add({"warrior/fury", "warrior/fury"}, 2);
    common.Add({"mage/frost", "rogue/combat"}, 2);
    Check(Score(team, strong, &table, common, settings) < Score(team, strong, &table, none, settings) - 0.05f,
          "a common spec loses the bonus of a rare one");
}

void TestLimits()
{
    Settings const settings;
    Field field;
    field.LineUpCap = 1;
    field.Add({"mage/frost", "priest/disc"}, 2);
    Team pair{2, 0.0f, false, {{"priest/disc", true, 50.0f}}};
    Check(Score(pair, {"mage/frost", true, 50.0f}, nullptr, field, settings) == Unfit, "a line-up over its cap");
    Check(Score(pair, {"mage/fire", true, 50.0f}, nullptr, field, settings) > 0.0f, "another line-up");
    Check(Score(pair, {"shaman/resto", true, 50.0f}, nullptr, field, settings) == Unfit, "two healers in a pair");
    Check(LineUpCap(5) == 1 && LineUpCap(200) == 20, "a tenth of the teams");

    Team three{3, 0.0f, true, {{"mage/frost", true, 50.0f}, {"rogue/subtle", true, 50.0f}}};
    Check(Score(three, {"warrior/arms", true, 50.0f}, nullptr, field, settings) == Unfit,
          "the last place is a healer's");
    Check(Score(three, {"druid/resto", true, 50.0f}, nullptr, field, settings) > 0.0f, "a healer takes it");
    three.HealerExpected = false;
    Check(Score(three, {"warrior/arms", true, 50.0f}, nullptr, field, settings) > 0.0f, "a team without a healer");
    Check(IsHealer("priest") && !IsHealer("priest/shadow") && !IsHealer("mage"), "healers by spec, else by class");
}

void TestPick()
{
    Settings const settings;
    std::vector<float> const fits = {0.3f, Unfit, 0.7f, 0.5f};
    Rng roll(5);
    std::uint32_t top[4] = {};
    std::uint32_t bottom[4] = {};
    for (int i = 0; i < 4000; ++i)
    {
        ++top[Pick(fits, 1.0f, settings, roll())];
        ++bottom[Pick(fits, 0.0f, settings, roll())];
    }

    Check(!top[1] && !bottom[1], "never an unfit one");
    Check(top[2] > 3900, "strict at the top: the best " + std::to_string(top[2]) + " of 4000");
    Check(bottom[2] < 2800 && bottom[0] > 200 && bottom[2] > bottom[3] && bottom[3] > bottom[0],
          "loose at the bottom, a better one more often");
    Check(Pick({Unfit, Unfit}, 0.5f, settings, 0.5f) == 2 && Pick({}, 0.5f, settings, 0.5f) == 0, "nobody fits");
    Check(Pick(fits, 0.0f, settings, 0.0f) == 0 && Pick(fits, 0.0f, settings, 1.0f) == 3, "the ends of the roll");
}

void TestFounding()
{
    CompStrength::SizeTable const table = Strengths();
    for (std::uint32_t size : {2u, 3u, 5u})
    {
        std::string const name = std::to_string(size) + "v" + std::to_string(size) + ": ";
        Rng seed(size);
        std::uint32_t const wanted = 40;
        std::vector<Partner> const bots = Bots(static_cast<std::size_t>(size) * wanted * 2, seed);
        Ladder const ladder = Found(bots, size, wanted, 0.5f, &table, 11);
        Check(ladder.Teams.size() == wanted, name + std::to_string(ladder.Teams.size()) + " teams founded");
        Check(ladder.Teams == Found(bots, size, wanted, 0.5f, &table, 11).Teams, name + "same bots, same teams");

        std::set<std::size_t> used;
        std::uint32_t withHealer = 0;
        bool once = true;
        bool whole = true;
        for (std::vector<std::size_t> const& team : ladder.Teams)
        {
            std::uint32_t healers = 0;
            whole = whole && team.size() == size;
            for (std::size_t i : team)
            {
                once = once && used.insert(i).second;
                healers += IsHealer(bots[i].Spec);
            }

            whole = whole && healers <= MaxHealers(size);
            withHealer += healers > 0;
        }

        Check(once, name + "a bot is in one team");
        Check(whole, name + "exact rosters, not too many healers");
        Check(size < 5 || withHealer == wanted, name + "a healer in every team");
        Check(size != 3 || (withHealer >= wanted * 8 / 10), name + "a healer in most teams");

        std::uint32_t most = 0;
        for (auto const& [lineUp, count] : ladder.Known.LineUps)
            most = std::max(most, count);

        Check(most <= wanted / 10, name + "one line-up has " + std::to_string(most) + " teams");

        // Over many ladders: against teams that know nothing of the strengths, and the top against the bottom
        float known = 0.0f;
        float blind = 0.0f;
        float strict = 0.0f;
        float loose = 0.0f;
        constexpr std::uint32_t Runs = 20;
        for (std::uint32_t run = 1; run <= Runs; ++run)
        {
            Rng roll(100 * run + size);
            std::vector<Partner> const some = Bots(static_cast<std::size_t>(size) * wanted * 2, roll);
            known += MeanStrength(Found(some, size, wanted, 0.5f, &table, run), some, table) / Runs;
            blind += MeanStrength(Found(some, size, wanted, 0.5f, nullptr, run), some, table) / Runs;
            strict += MeanStrength(Found(some, size, wanted, 1.0f, &table, run), some, table) / Runs;
            loose += MeanStrength(Found(some, size, wanted, 0.0f, &table, run), some, table) / Runs;
        }

        std::cout << name << "mean strength " << blind << " blind, " << known << " known, " << loose << " bottom, "
                  << strict << " top\n";
        Check(known > blind + 0.1f, name + "stronger than teams that know no strengths");
        Check(strict > loose + 0.1f, name + "the top's teams are the stronger ones");
    }
}

// The same bot scores alike whether it is online or not: the rule never asks. A team that lost a member is filled again
void TestRefill()
{
    Settings const settings;
    Field const none;
    std::vector<Partner> const bots = {
        {"mage/frost", true, 50.0f}, {"shaman/resto", true, 52.0f}, {"warrior/arms", true, 49.0f}};
    std::vector<bool> taken(bots.size(), false);
    Team team{3, 0.5f, true, {{"rogue/subtle", true, 50.0f}, {"hunter/marks", true, 51.0f}}};
    Rng roll(1);
    std::vector<std::size_t> const joined = Fill(team, bots, taken, nullptr, none, settings, roll);
    Check(joined == std::vector<std::size_t>{1} && team.Members.size() == 3 && taken[1] && !taken[0],
          "the missing healer is found again");
    Check(Fill(team, bots, taken, nullptr, none, settings, roll).empty(), "a whole team takes nobody");
}
}  // namespace

int main()
{
    TestScore();
    TestLimits();
    TestPick();
    TestFounding();
    TestRefill();
    std::cout << "partner-rules: " << checks - failed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
