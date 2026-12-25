/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of the premade talent links (src/Mgr/Talent/TalentLinkRules.h): every
// Playerbots.PremadeSpecLink.<class>.<spec>.<level> of conf/playerbots.conf.dist against Talent.dbc and
// TalentTab.dbc (argv[1] = the module root, argv[2] = the dbc folder). Today's links are reported (the list of those
// the check refuses is printed, it does not fail the run: their fixing is a later step's); the fixture of bad links
// (tests/fixtures/talent-link-bad.txt) must be refused with the named fault kind, or the run fails.
// Also: argv[3] = a single link to check as "<class> <level> <link>", or "--order" to print each button's level.
// Global progression GP45: the link rule (src/Mgr/Talent/TalentEraRules.h) and the era reset over today's links, with a
// model of the factory's learn (PlayerbotFactory::LearnCapLink) and of Player::LearnTalent; the factory code itself is
// proven live.
// Loadouts WLO10: every premade link at 60, 70 and 80 holds the move-tool talents of its main tree (the fight tables'
// spec::MoveTool rows that are talents) wherever the tree's points reach the talent's row.
// Class matchups VM29: the learning order (src/Mgr/Talent/TalentOrderRules.h) of every premade link.
// Class matchups VM15: no "pvp" link buys a talent that only changes an ability nothing presses.

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "TalentEraRules.h"
#include "TalentLinkRules.h"
#include "TalentOrderRules.h"

namespace
{
using TalentLinkRules::Tabs;

std::set<std::uint32_t> buttons;  // the talents whose first rank is no passive spell (Spell.dbc)

int passed = 0;
int failed = 0;

void Expect(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}

std::vector<std::vector<std::uint32_t>> ReadDbc(std::filesystem::path const& file)
{
    std::ifstream in(file, std::ios::binary);
    char magic[4]{};
    std::uint32_t header[4]{};  // records, fields, record size, string block size
    in.read(magic, 4);
    in.read(reinterpret_cast<char*>(header), sizeof(header));
    if (!in || std::string(magic, 4) != "WDBC" || header[2] != header[1] * 4)
        return {};

    std::vector<std::vector<std::uint32_t>> records(header[0], std::vector<std::uint32_t>(header[1]));
    for (auto& record : records)
        in.read(reinterpret_cast<char*>(record.data()), static_cast<std::streamsize>(header[2]));
    return in ? records : std::vector<std::vector<std::uint32_t>>{};
}

// class id (1..11) -> its three tabs
std::map<std::uint32_t, Tabs> LoadTalents(std::filesystem::path const& dbcDir, std::string& error)
{
    auto const talents = ReadDbc(dbcDir / "Talent.dbc");
    auto const tabs = ReadDbc(dbcDir / "TalentTab.dbc");
    std::map<std::uint32_t, Tabs> result;
    if (talents.empty() || tabs.empty() || talents[0].size() < 17 || tabs[0].size() < 23)
    {
        error = "Talent.dbc or TalentTab.dbc missing or malformed in " + dbcDir.string();
        return result;
    }

    std::map<std::uint32_t, std::vector<std::uint32_t> const*> tabById;
    for (auto const& tab : tabs)
        tabById[tab[0]] = &tab;
    std::set<std::uint32_t> talentIds;
    for (auto const& row : talents)
        talentIds.insert(row[0]);
    for (auto const& row : talents)
    {
        auto const tab = tabById.find(row[1]);
        if (tab == tabById.end())
            continue;
        std::uint32_t const classMask = (*tab->second)[20];
        std::uint32_t const page = (*tab->second)[22];
        if (!classMask || page > 2)
            continue;
        TalentLinkRules::Talent talent;
        talent.id = row[0];
        talent.row = row[2];
        talent.col = row[3];
        for (int r = 0; r < 5; ++r)
            if (row[4 + r])
                ++talent.maxRank;
        // The core ignores a prerequisite that is no talent (Player::LearnTalent): Talent.dbc names such ids
        talent.dependsOn = row[13] && talentIds.count(row[13]) ? row[13] : 0;
        talent.dependsOnRank = row[16];
        for (std::uint32_t cls = 1; cls <= 11; ++cls)
            if (classMask & (1u << (cls - 1)))
                result[cls][page].push_back(talent);
    }
    for (auto& [cls, classTabs] : result)
        for (auto& talents2 : classTabs)
            std::sort(talents2.begin(), talents2.end(),
                      [](TalentLinkRules::Talent const& a, TalentLinkRules::Talent const& b)
                      { return a.row != b.row ? a.row < b.row : a.col < b.col; });
    return result;
}

std::string Trim(std::string text)
{
    while (!text.empty() && (text.back() == ' ' || text.back() == '\r' || text.back() == '\t'))
        text.pop_back();
    std::size_t start = 0;
    while (start < text.size() && (text[start] == ' ' || text[start] == '\t'))
        ++start;
    return text.substr(start);
}

std::vector<std::string> Words(std::string const& line)
{
    std::istringstream in(line);
    std::vector<std::string> words;
    for (std::string word; in >> word;)
        words.push_back(word);
    return words;
}

using TalentOrderRules::Step;

// A premade link row by row: each tab's talents by row and column, the tab with the most steps first (the learning
// order before VM29, and the build a stored loadout stamp hashes)
std::vector<Step> RowByRow(Tabs const& tabs, std::string const& link)
{
    std::vector<std::string> const parts = TalentLinkRules::SplitTabs(link);
    std::vector<std::vector<Step>> orders(3);
    for (std::size_t tab = 0; tab < 3 && tab < parts.size(); ++tab)
        for (std::size_t i = 0; i < parts[tab].size() && i < tabs[tab].size(); ++i)
            if (parts[tab][i] > '0' && parts[tab][i] <= '9')
                orders[tab].push_back({static_cast<std::uint32_t>(tab), tabs[tab][i].row, tabs[tab][i].col,
                                       static_cast<std::uint32_t>(parts[tab][i] - '0')});
    std::stable_sort(orders.begin(), orders.end(), [](auto const& a, auto const& b) { return a.size() > b.size(); });
    std::vector<Step> order;
    for (std::vector<Step> const& tabOrder : orders)
        order.insert(order.end(), tabOrder.begin(), tabOrder.end());
    return order;
}

// GP45, VM29. The learn steps as PlayerbotAIConfig::ParseTempTalentsOrder makes them
std::vector<Step> Order(Tabs const& tabs, std::string const& link)
{
    std::vector<TalentOrderRules::Talent> talents;
    for (Step const& step : RowByRow(tabs, link))
        for (TalentLinkRules::Talent const& talent : tabs[step.tab])
            if (talent.row == step.row && talent.col == step.col)
                talents.push_back({talent.id, step.tab, step.row, step.col, talent.dependsOn, talent.dependsOnRank,
                                   buttons.count(talent.id) != 0, step.rank});
    return TalentOrderRules::ButtonsFirst(talents);
}

// One talent group of a bot, its level and its talent_cap mark
struct Bot
{
    std::map<std::uint32_t, std::uint32_t> ranks;  // talent id -> rank
    std::array<std::uint32_t, 3> tabPoints{};
    std::uint32_t free = 0;
    std::uint32_t level = 0;
    std::uint32_t stamp = 0;
    std::uint32_t respecs = 0;
};

std::uint32_t PointsAt(std::uint32_t level) { return level >= 10 ? level - 9 : 0; }

std::uint32_t Spent(Bot const& bot) { return bot.tabPoints[0] + bot.tabPoints[1] + bot.tabPoints[2]; }

TalentLinkRules::Talent const* Find(Tabs const& tabs, std::uint32_t tab, std::uint32_t row, std::uint32_t col,
                                    std::uint32_t id = 0)
{
    for (TalentLinkRules::Talent const& talent : tabs[tab])
        if (id ? talent.id == id : talent.row == row && talent.col == col)
            return &talent;
    return nullptr;
}

// Player::LearnTalent to a rank (1-based): refused without the points, the row's gate or the prerequisite
void LearnTalent(Bot& bot, std::uint32_t tab, TalentLinkRules::Talent const& talent, std::uint32_t rank)
{
    std::uint32_t const current = bot.ranks[talent.id];
    if (!bot.free || current >= rank || bot.free < rank - current)
        return;
    if (talent.dependsOn && bot.ranks[talent.dependsOn] < talent.dependsOnRank + 1)
        return;
    if (bot.tabPoints[tab] < talent.row * 5)
        return;
    bot.free -= rank - current;
    bot.tabPoints[tab] += rank - current;
    bot.ranks[talent.id] = rank;
}

// PlayerbotFactory's LearnSteps: each step in order as far as the free points go, a prerequisite just before its
// dependant, a talent the bot holds counting its ranks; passes until nothing more is bought
void LearnSteps(Tabs const& tabs, Bot& bot, std::vector<Step> const& steps)
{
    for (std::uint32_t before = bot.free + 1; bot.free && bot.free < before;)
    {
        before = bot.free;
        for (Step const& step : steps)
        {
            if (!bot.free)
                return;
            TalentLinkRules::Talent const* talent = Find(tabs, step.tab, step.row, step.col);
            if (!talent)
                continue;
            if (talent->dependsOn)
                if (TalentLinkRules::Talent const* dep = Find(tabs, step.tab, 0, 0, talent->dependsOn))
                    LearnTalent(bot, step.tab, *dep,
                                std::min(talent->dependsOnRank + 1, bot.free + bot.ranks[dep->id]));
            LearnTalent(bot, step.tab, *talent, std::min(step.rank, bot.free + bot.ranks[talent->id]));
        }
    }
}

void LearnLink(Tabs const& tabs, Bot& bot, std::string const& link) { LearnSteps(tabs, bot, Order(tabs, link)); }

std::map<std::uint32_t, std::uint32_t> RanksOf(Tabs const& tabs, std::string const& link)
{
    std::map<std::uint32_t, std::uint32_t> ranks;
    std::vector<std::string> const parts = TalentLinkRules::SplitTabs(link);
    for (std::size_t tab = 0; tab < 3 && tab < parts.size(); ++tab)
        for (std::size_t i = 0; i < parts[tab].size() && i < tabs[tab].size(); ++i)
            if (parts[tab][i] > '0' && parts[tab][i] <= '9')
                ranks[tabs[tab][i].id] = static_cast<std::uint32_t>(parts[tab][i] - '0');
    return ranks;
}

std::map<std::uint32_t, std::uint32_t> Held(Bot const& bot)
{
    std::map<std::uint32_t, std::uint32_t> held;
    for (auto const& [id, rank] : bot.ranks)
        if (rank)
            held[id] = rank;
    return held;
}

// The bot's talents as a link, for TalentLinkRules::Check
std::string LinkOf(Tabs const& tabs, Bot const& bot)
{
    std::string link;
    for (std::size_t tab = 0; tab < 3; ++tab)
    {
        if (tab)
            link += '-';
        for (TalentLinkRules::Talent const& talent : tabs[tab])
        {
            auto const it = bot.ranks.find(talent.id);
            link += static_cast<char>('0' + (it == bot.ranks.end() ? 0 : it->second));
        }
    }
    return link;
}

bool Within(Bot const& bot, std::map<std::uint32_t, std::uint32_t> const& link)
{
    for (auto const& [id, rank] : Held(bot))
        if (!link.count(id) || link.at(id) < rank)
            return false;
    return true;
}

using SpecLinks = std::map<std::uint32_t, std::string>;  // level -> link of one spec

std::string const& CapLink(SpecLinks const& links, std::uint32_t cap, std::uint32_t level)
{
    static std::string const none;
    std::uint32_t const at =
        TalentEraRules::LinkLevel(cap, level, 100, [&links](std::uint32_t l) { return links.count(l) != 0; });
    return at ? links.at(at) : none;
}

// The creation (and a reset): every point free, the cap's link learned
void Learn(Tabs const& tabs, Bot& bot, SpecLinks const& links, std::uint32_t cap)
{
    bot.ranks.clear();
    bot.tabPoints = {};
    bot.free = PointsAt(bot.level);
    LearnLink(tabs, bot, CapLink(links, cap, bot.level));
}

// The level-ups to a level: one point each, the cap's link learned on
void LevelTo(Tabs const& tabs, Bot& bot, SpecLinks const& links, std::uint32_t cap, std::uint32_t level)
{
    while (bot.level < level)
    {
        ++bot.level;
        bot.free = PointsAt(bot.level) - Spent(bot);
        LearnLink(tabs, bot, CapLink(links, cap, bot.level));
    }
}

// RandomPlayerbotMgr's login, the era part of the reset rule per group (LoadoutRules::ResetOf, proven by
// loadout-reset): a cap above the stamp resets a group with points (one respec row), a player's character is never
// touched
void Login(Tabs const& tabs, Bot& bot, SpecLinks const& links, std::uint32_t cap, bool randomBot = true)
{
    if (!randomBot)
        return;
    if (bot.stamp && bot.stamp < cap && Spent(bot))
    {
        Learn(tabs, bot, links, cap);
        ++bot.respecs;
    }
    if (bot.stamp < cap)
        bot.stamp = cap;
}

// Today's path before GP45 (InitTalentsByTemplate): down to the nearest link, then every link on up to 80
Bot OldPath(Tabs const& tabs, SpecLinks const& links, std::uint32_t level)
{
    Bot bot;
    bot.level = level;
    bot.free = PointsAt(level);
    std::uint32_t start = level;
    while (start > 1 && start < 80 && !links.count(start))
        --start;
    for (std::uint32_t l = start; l <= 80; ++l)
        if (links.count(l))
            LearnLink(tabs, bot, links.at(l));
    return bot;
}

void EraRules()
{
    std::set<std::uint32_t> const caps = {60, 70, 80};
    auto const at = [](std::set<std::uint32_t> const& levels, std::uint32_t cap, std::uint32_t level)
    { return TalentEraRules::LinkLevel(cap, level, 100, [&](std::uint32_t l) { return levels.count(l) != 0; }); };
    Expect(at(caps, 60, 35) == 60, "link: level 35 under cap 60 follows .60");
    Expect(at(caps, 70, 60) == 70, "link: level 60 under cap 70 follows .70");
    Expect(at(caps, 80, 80) == 80, "link: level 80 under cap 80 follows .80");
    Expect(at(caps, 60, 80) == 80, "link: a level-80 bot under cap 60 follows .80");
    Expect(at(caps, 60, 65) == 70, "link: a level-65 bot under cap 60 follows .70");
    Expect(at(caps, 100, 80) == 80, "link: a cap above every link follows the highest");
    Expect(at({40, 60, 65, 70, 80}, 60, 35) == 60, "link: .40 and .65 are not taken under cap 60");
    Expect(at({80}, 60, 35) == 80, "link: a spec with only .80 follows it");
    Expect(at({40}, 60, 35) == 40, "link: a spec with only a link below the cap follows it");
    Expect(at({}, 60, 35) == 0, "link: a spec without links has none");
    Expect(TalentLinkRules::IsLinkText("05-2301-"), "link text: ranks and separators are taken");
    Expect(!TalentLinkRules::IsLinkText("") && !TalentLinkRules::IsLinkText("fire") &&
               !TalentLinkRules::IsLinkText("0536"),
           "link text: empty, words and a rank above 5 are refused");
}

// The five cases of GP45's Do over every spec with links at 60, 70 and 80
void EraCases(std::map<std::uint32_t, Tabs> const& classes, std::map<std::string, SpecLinks> const& specs)
{
    int checked = 0;
    for (auto const& [key, links] : specs)
    {
        std::uint32_t const cls = static_cast<std::uint32_t>(std::stoul(key));
        if (!classes.count(cls) || !links.count(60) || !links.count(70) || !links.count(80))
            continue;
        ++checked;
        Tabs const& tabs = classes.at(cls);
        auto const named = [&key](std::string const& what) { return "spec " + key + ": " + what; };
        auto const l60 = RanksOf(tabs, links.at(60));
        auto const l70 = RanksOf(tabs, links.at(70));
        auto const l80 = RanksOf(tabs, links.at(80));

        // A level-60 bot under cap 60: its first login stamps it, its creation learns .60 alone
        Bot bot;
        bot.level = 60;
        Login(tabs, bot, links, 60);
        Expect(bot.stamp == 60 && bot.respecs == 0, named("first login under 60 stamps 60, no reset"));
        Learn(tabs, bot, links, 60);
        Expect(Held(bot) == l60 && !bot.free, named("a level-60 bot under cap 60 holds .60"));

        // The same under cap 70: one reset, .70 as far as 51 points go
        Login(tabs, bot, links, 70);
        Expect(bot.stamp == 70 && bot.respecs == 1, named("under cap 70 one reset"));
        Expect(Spent(bot) == 51 && Within(bot, l70), named("the reset learns .70 to 51 points"));
        std::string const fault = TalentLinkRules::Check(tabs, LinkOf(tabs, bot), 60);
        Expect(fault.empty(), named("the reset's talents are legal at 60: " + fault));
        auto const afterReset = Held(bot);

        // A second login under 70: nothing; a lower cap: nothing
        Login(tabs, bot, links, 70);
        Login(tabs, bot, links, 60);
        Expect(bot.respecs == 1 && bot.stamp == 70 && Held(bot) == afterReset, named("no second reset under 70 or 60"));
        LevelTo(tabs, bot, links, 70, 70);
        Expect(Held(bot) == l70 && !bot.free, named("levelled to 70 under cap 70 it holds .70"));
        Login(tabs, bot, links, 80);
        Expect(bot.respecs == 2 && Spent(bot) == 61 && Within(bot, l80), named("cap 80: one more reset, into .80"));

        // A player's character keeps its talents
        Bot alt;
        alt.level = 60;
        Learn(tabs, alt, links, 60);
        Login(tabs, alt, links, 70, false);
        Expect(alt.stamp == 0 && alt.respecs == 0 && Held(alt) == l60, named("a player's character is untouched"));

        // A level-35 bot: its first 26 points of the cap's link, then the build as it levels
        Bot low;
        low.level = 35;
        Login(tabs, low, links, 60);
        Learn(tabs, low, links, 60);
        std::string const lowFault = TalentLinkRules::Check(tabs, LinkOf(tabs, low), 35);
        Expect(Spent(low) == 26 && Within(low, l60) && lowFault.empty(),
               named("a level-35 bot holds 26 points of .60 " + lowFault));
        LevelTo(tabs, low, links, 60, 60);
        Expect(Held(low) == l60 && !low.free, named("levelled to 60 it holds .60"));

        // A bot below 10 at a raise: the new stamp, no respec
        Bot young;
        young.level = 5;
        Login(tabs, young, links, 60);
        Login(tabs, young, links, 70);
        Expect(young.stamp == 70 && young.respecs == 0, named("a bot without points is restamped, no respec"));

        // Where the cap is 80: a level-80 bot gets the talents of today's path
        Bot top;
        top.level = 80;
        Learn(tabs, top, links, 80);
        Expect(Held(top) == Held(OldPath(tabs, links, 80)) && Held(top) == l80 && !top.free,
               named("cap 80, level 80: today's .80 talents"));
    }
    Expect(checked >= 60, "era: specs with links at 60, 70 and 80: " + std::to_string(checked));
    std::cout << "era: " << checked << " specs through the five cases\n";
}

// VM29. Buttons first, over every link at 60, 70 and 80: the order starts in the link's main tree, every point of it is
// legal, levelling from 10 leaves no point over and ends in the link, no main-tree button comes later than row by row,
// and a bot that learned row by row up to any level goes on into the same link. argv[3] = "--order"
// prints each button's level
void OrderCases(std::map<std::uint32_t, Tabs> const& classes, std::map<std::string, SpecLinks> const& specs,
                std::map<std::string, std::string> const& names, bool print)
{
    int checked = 0;
    int earlier = 0;
    int bears = 0;
    auto const levels = [](Tabs const& tabs, SpecLinks const& links, std::uint32_t cap, std::vector<Step> const& steps,
                           std::string const& what)
    {
        std::map<std::uint32_t, std::uint32_t> first;  // talent id -> the level it is learned at
        Bot bot;
        for (bot.level = 10; bot.level <= cap; ++bot.level)
        {
            bot.free = PointsAt(bot.level) - Spent(bot);
            LearnSteps(tabs, bot, steps);
            std::string const fault = TalentLinkRules::Check(tabs, LinkOf(tabs, bot), bot.level);
            if (bot.free || !fault.empty())
                Expect(false, what + " at " + std::to_string(bot.level) + ": " + std::to_string(bot.free) +
                                  " points over " + fault);
            for (auto const& [id, rank] : Held(bot))
                first.emplace(id, bot.level);
        }
        Expect(Held(bot) == RanksOf(tabs, links.at(cap)), what + " ends in the link");
        return first;
    };
    for (auto const& [key, links] : specs)
    {
        std::uint32_t const cls = static_cast<std::uint32_t>(std::stoul(key));
        if (!classes.count(cls))
            continue;
        Tabs const& tabs = classes.at(cls);
        for (std::uint32_t const cap : {60u, 70u, 80u})
        {
            if (!links.count(cap))
                continue;
            ++checked;
            std::string const what = "order: " + key + "." + std::to_string(cap);
            std::vector<Step> const old = RowByRow(tabs, links.at(cap));
            std::vector<Step> const steps = Order(tabs, links.at(cap));
            std::uint32_t const main = old.front().tab;
            Expect(steps.front().tab == main, what + " starts in the main tree");
            std::map<std::uint32_t, std::uint32_t> const then = levels(tabs, links, cap, steps, what);
            std::map<std::uint32_t, std::uint32_t> const now = levels(tabs, links, cap, old, what + " row by row");
            for (std::uint32_t tab = 0; tab < 3; ++tab)
                for (TalentLinkRules::Talent const& talent : tabs[tab])
                    if (buttons.count(talent.id) && then.count(talent.id))
                    {
                        Expect(tab != main || then.at(talent.id) <= now.at(talent.id),
                               what + " brings talent " + std::to_string(talent.id) + " no later");
                        earlier += then.at(talent.id) < now.at(talent.id);
                        if (print)
                            std::cout << "button\t" << cap << "\t" << key << "\t"
                                      << (names.count(key) ? names.at(key) : "") << "\t" << talent.id << "\t"
                                      << now.at(talent.id) << "\t" << then.at(talent.id) << "\n";
                    }
            if (RanksOf(tabs, links.at(cap)).count(TalentOrderRules::TALENT_THICK_HIDE))
            {
                ++bears;
                Bot bear;
                bear.level = 20;  // Cat Form's level: from here on the talent tells the bear from the cat
                bear.free = PointsAt(bear.level);
                LearnSteps(tabs, bear, steps);
                Expect(Held(bear)[TalentOrderRules::TALENT_THICK_HIDE] == 3, what + " is a bear at 20");
            }
            for (std::uint32_t level = 10; level < cap; ++level)
            {
                Bot bot;
                bot.level = level;
                bot.free = PointsAt(level);
                LearnSteps(tabs, bot, old);
                LevelTo(tabs, bot, links, cap, cap);
                if (Held(bot) != RanksOf(tabs, links.at(cap)))
                    Expect(false, what + ": row by row to " + std::to_string(level) + ", then buttons first");
            }
        }
    }
    Expect(checked >= 150, "order: links at 60, 70 and 80: " + std::to_string(checked));
    Expect(bears >= 3, "order: links of bears: " + std::to_string(bears));
    Expect(earlier >= 150, "order: buttons that come earlier: " + std::to_string(earlier));
    std::cout << "order: " << checked << " links, " << earlier << " buttons earlier\n";
}

// WLO10. The move tools of the fight tables (spec::MoveTool rows in src/Ai/Class/*/Table and RaceRows.h) that are
// talents; the others are trained spells or racials. Each is found by its id and checked by its rank-1 spell.
struct MoveTool
{
    std::uint32_t cls = 0;
    char const* name = "";
    std::uint32_t talentId = 0;
    std::uint32_t spell = 0;  // rank 1
    std::uint32_t tab = 0;
    std::uint32_t row = 0;
};

std::array<MoveTool, 7> const moveTools = {{
    {1, "heroic fury", 1868, 60970, 1, 8},      // FuryTable.h
    {6, "lichborne", 2215, 49039, 1, 2},        // DeathKnightRows.h FreeRows
    {7, "thunderstorm", 2053, 51490, 0, 10},    // ShamanRows.h, ElementalTable.h
    {8, "blast wave", 32, 11113, 1, 4},         // MageRows.h FireMoveRows
    {8, "dragon's breath", 1735, 31661, 1, 8},  // MageRows.h FireMoveRows
    {11, "typhoon", 1923, 50516, 0, 8},         // DruidBalanceTable.h
    {11, "feral charge", 804, 49377, 1, 4},     // DruidCatTable.h
}};

// A link's main tree is the tab with the most points; it demands each move tool of that tab whose row its points there
// reach (5 per row). The link holds it, the modelled learn under the link's cap holds it at the cap, and levelling from
// 10 under that cap prints the first level it is held.
void MoveToolCases(std::map<std::uint32_t, Tabs> const& classes, std::map<std::string, SpecLinks> const& specs,
                   std::map<std::string, std::string> const& names,
                   std::map<std::uint32_t, std::uint32_t> const& spellOf)
{
    for (MoveTool const& tool : moveTools)
    {
        TalentLinkRules::Talent const* talent =
            classes.count(tool.cls) ? Find(classes.at(tool.cls), tool.tab, 0, 0, tool.talentId) : nullptr;
        auto const spell = spellOf.find(tool.talentId);
        Expect(talent && talent->row == tool.row && spell != spellOf.end() && spell->second == tool.spell,
               std::string("move tools: ") + tool.name + " is talent " + std::to_string(tool.talentId) + " in tab " +
                   std::to_string(tool.tab) + " row " + std::to_string(tool.row) + " with spell " +
                   std::to_string(tool.spell));
    }

    int checked = 0;
    int misses = 0;
    for (auto const& [key, links] : specs)
    {
        std::uint32_t const cls = static_cast<std::uint32_t>(std::stoul(key));
        if (!classes.count(cls))
            continue;
        Tabs const& tabs = classes.at(cls);
        std::string const name = names.count(key) ? names.at(key) : "";
        for (std::uint32_t const cap : {60u, 70u, 80u})
        {
            if (!links.count(cap))
                continue;
            auto const ranks = RanksOf(tabs, links.at(cap));
            std::array<std::uint32_t, 3> points{};
            for (std::size_t tab = 0; tab < 3; ++tab)
                for (TalentLinkRules::Talent const& talent : tabs[tab])
                    if (ranks.count(talent.id))
                        points[tab] += ranks.at(talent.id);
            std::size_t const main =
                static_cast<std::size_t>(std::max_element(points.begin(), points.end()) - points.begin());
            for (MoveTool const& tool : moveTools)
            {
                if (tool.cls != cls || tool.tab != main || points[main] < 5 * tool.row)
                    continue;
                ++checked;
                bool const inLink = ranks.count(tool.talentId) != 0;
                Bot bot;
                bot.level = cap;
                Learn(tabs, bot, links, cap);
                bool const learned = Held(bot).count(tool.talentId) != 0;
                Bot grow;
                grow.level = 9;
                std::uint32_t first = 0;
                while (grow.level < cap)
                {
                    LevelTo(tabs, grow, links, cap, grow.level + 1);
                    auto const it = grow.ranks.find(tool.talentId);
                    if (!first && it != grow.ranks.end() && it->second)
                        first = grow.level;
                }
                bool const ok = inLink && learned && first;
                misses += !ok;
                std::string const what = key + "." + std::to_string(cap) + " (" + name + ") " + tool.name + " (tab " +
                                         std::to_string(main) + " " + std::to_string(points[main]) + " points)";
                if (ok)
                    std::cout << "move tools: " << what << " held from level " << first << "\n";
                Expect(ok, "move tools: " + what + " missing: link " + (inLink ? "holds" : "lacks") + " it, learn " +
                               (learned ? "holds" : "lacks") + " it");
            }
        }
    }
    std::cout << "move tools: " << checked << " checked, " << misses << " misses\n";
}

// Class matchups VM15. A talent that only changes an ability nothing presses is no choice for a "pvp" build: the row
// comes first, then the point. userTab: the main tree whose bots do press it, NO_TAB for none.
struct IdleTalent
{
    std::uint32_t cls = 0;
    char const* name = "";
    std::uint32_t talentId = 0;
    std::size_t userTab = 0;
};

constexpr std::size_t NO_TAB = 3;

std::array<IdleTalent, 5> const idleTalents = {{
    {2, "improved righteous fury", 1501, 1},       // PaladinRows.h ThreatRows: the option "bthreat", protection's
    {4, "throwing specialization", 2072, NO_TAB},  // Deadly Throw
    {4, "preparation", 284, 2},                    // RogueSubtletyTable.h
    {6, "corpse explosion", 1985, NO_TAB},
    {9, "improved succubus", 1243, NO_TAB},  // WarlockPetRule.h brings no Succubus
}};

void IdleTalentCases(std::map<std::uint32_t, Tabs> const& classes, std::map<std::string, SpecLinks> const& specs,
                     std::map<std::string, std::string> const& names)
{
    int checked = 0;
    for (auto const& [key, links] : specs)
    {
        std::uint32_t const cls = static_cast<std::uint32_t>(std::stoul(key));
        if (!classes.count(cls) || !names.count(key) || !names.at(key).ends_with(" pvp"))
            continue;
        for (auto const& [level, link] : links)
        {
            auto const ranks = RanksOf(classes.at(cls), link);
            std::array<std::uint32_t, 3> points{};
            for (std::size_t tab = 0; tab < 3; ++tab)
                for (TalentLinkRules::Talent const& talent : classes.at(cls)[tab])
                    if (ranks.count(talent.id))
                        points[tab] += ranks.at(talent.id);
            std::size_t const main =
                static_cast<std::size_t>(std::max_element(points.begin(), points.end()) - points.begin());
            ++checked;
            for (IdleTalent const& idle : idleTalents)
                Expect(idle.cls != cls || idle.userTab == main || !ranks.count(idle.talentId),
                       "idle talents: " + key + "." + std::to_string(level) + " (" + names.at(key) + ") buys " +
                           idle.name + ", which nothing presses");
        }
    }
    Expect(checked >= 90, "idle talents: links of the pvp builds: " + std::to_string(checked));
    for (IdleTalent const& idle : idleTalents)
    {
        bool known = false;
        for (std::vector<TalentLinkRules::Talent> const& tab : classes.at(idle.cls))
            known |= std::any_of(tab.begin(), tab.end(),
                                 [&idle](TalentLinkRules::Talent const& talent) { return talent.id == idle.talentId; });
        Expect(known, std::string("idle talents: ") + idle.name + " is a talent of its class");
    }
}
}  // namespace

int main(int argc, char** argv)
{
    std::filesystem::path const root = argc > 1 ? argv[1] : ".";
    std::filesystem::path const dbcDir = argc > 2 ? argv[2] : "C:/Games/AzerothCore/Server/data/dbc";

    std::string error;
    std::map<std::uint32_t, Tabs> const classes = LoadTalents(dbcDir, error);
    if (!error.empty())
    {
        std::cout << "talent-link: " << error << "\n";
        return 2;
    }

    bool const printOrder = argc > 3 && std::string(argv[3]) == "--order";
    if (argc > 3 && !printOrder)  // one link: "<class> <level> <link>"
    {
        std::vector<std::string> const words = Words(argv[3]);
        if (words.size() != 3 || !classes.count(static_cast<std::uint32_t>(std::stoul(words[0]))))
        {
            std::cout << "talent-link: expected \"<class> <level> <link>\"\n";
            return 2;
        }
        std::string const fault = TalentLinkRules::Check(classes.at(static_cast<std::uint32_t>(std::stoul(words[0]))),
                                                         words[2], static_cast<std::uint32_t>(std::stoul(words[1])));
        std::cout << (fault.empty() ? "ok" : "refused: " + fault) << "\n";
        return fault.empty() ? 0 : 1;
    }

    // The DBC's shape: 9 classes with 3 tabs of talents; a prerequisite is a talent of the same tab in an earlier
    // row (DependsOn holds a talent id, the rank needed is DependsOnRank + 1: printed once for the record)
    Expect(classes.size() == 10, "10 classes carry talents, found " + std::to_string(classes.size()));
    bool shown = false;
    for (auto const& [cls, tabs] : classes)
    {
        for (std::size_t tab = 0; tab < 3; ++tab)
        {
            Expect(!tabs[tab].empty(), "class " + std::to_string(cls) + " tab " + std::to_string(tab) + " has talents");
            for (TalentLinkRules::Talent const& talent : tabs[tab])
            {
                if (!talent.dependsOn)
                    continue;
                auto const dep = std::find_if(tabs[tab].begin(), tabs[tab].end(), [&](TalentLinkRules::Talent const& t)
                                              { return t.id == talent.dependsOn; });
                bool const sane =
                    dep != tabs[tab].end() && dep->row <= talent.row && talent.dependsOnRank + 1 <= dep->maxRank;
                Expect(sane, "class " + std::to_string(cls) + " talent " + std::to_string(talent.id) +
                                 " has a prerequisite of its tab in the same or an earlier row within its max rank");
                if (!shown && sane)
                {
                    shown = true;
                    std::cout << "prerequisite: class " << cls << " tab " << tab << " talent id " << talent.id
                              << " (row " << talent.row << " col " << talent.col << ") needs id " << dep->id << " (row "
                              << dep->row << " col " << dep->col << ", max rank " << dep->maxRank << ") at rank "
                              << talent.dependsOnRank + 1 << "\n";
                }
            }
        }
    }

    // The fixture of bad links: each is refused with its named kind
    std::ifstream fixture(root / "tests/fixtures/talent-link-bad.txt");
    Expect(static_cast<bool>(fixture), "fixture tests/fixtures/talent-link-bad.txt opens");
    int refusedRows = 0;
    for (std::string line; std::getline(fixture, line);)
    {
        line = Trim(line);
        if (line.empty() || line[0] == '#')
            continue;
        std::vector<std::string> const words = Words(line);
        if (words.size() != 4 || !classes.count(static_cast<std::uint32_t>(std::stoul(words[0]))))
        {
            Expect(false, "fixture row is \"<class> <level> <link> <kind>\": " + line);
            continue;
        }
        std::string const fault = TalentLinkRules::Check(classes.at(static_cast<std::uint32_t>(std::stoul(words[0]))),
                                                         words[2], static_cast<std::uint32_t>(std::stoul(words[1])));
        bool const ok = fault.rfind(words[3] + ":", 0) == 0;
        Expect(ok, "bad link refused as " + words[3] + ": " + line + " -> " + (fault.empty() ? "accepted" : fault));
        refusedRows += ok;
    }
    std::cout << "fixture: " << refusedRows << " bad links refused with the right kind\n";

    // Links with a prerequisite in a higher column of the same row: the factory learns it first, so they are legal
    std::vector<std::string> const sameRow = {
        "7 60 -30305003105021333031121131051",
        "7 80 053030152-30305003105021333031131131051",
        "7 80 0503351-02305203105001333211131231251",
        "8 60 -0055030011302231053120321341",
        "8 80 -2305032012303331053120321351-023302031",
        "8 60 --3533203210203100232102231151",
        "8 80 23032103010203--3533203210203100232102231151",
    };
    for (std::string const& row : sameRow)
    {
        std::vector<std::string> const words = Words(row);
        std::string const fault = TalentLinkRules::Check(classes.at(static_cast<std::uint32_t>(std::stoul(words[0]))),
                                                         words[2], static_cast<std::uint32_t>(std::stoul(words[1])));
        Expect(fault.empty(), "same-row prerequisite accepted: " + row + " -> " + fault);
    }

    // Today's links: reported, not gated
    std::ifstream conf(root / "conf/playerbots.conf.dist");
    Expect(static_cast<bool>(conf), "conf/playerbots.conf.dist opens");
    std::map<std::string, std::string> names;
    std::vector<std::vector<std::string>> links;  // class, spec, level, link
    std::string const linkKey = "Playerbots.PremadeSpecLink.";
    std::string const nameKey = "Playerbots.PremadeSpecName.";
    for (std::string line; std::getline(conf, line);)
    {
        line = Trim(line);
        bool const isLink = line.rfind(linkKey, 0) == 0;
        if (!isLink && line.rfind(nameKey, 0) != 0)
            continue;
        std::size_t const eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        std::string const key = Trim(
            line.substr(isLink ? linkKey.size() : nameKey.size(), eq - (isLink ? linkKey.size() : nameKey.size())));
        std::string value = Trim(line.substr(eq + 1));
        std::vector<std::string> parts;
        std::stringstream keys(key);
        for (std::string part; std::getline(keys, part, '.');)
            parts.push_back(part);
        if (!isLink)
        {
            names[key] = value;
            continue;
        }
        if (parts.size() != 3)
            continue;
        parts.push_back(value);
        links.push_back(parts);
    }
    int refused = 0;
    int atCaps = 0;
    int checkedAtCaps = 0;
    for (std::vector<std::string> const& entry : links)
    {
        std::uint32_t const cls = static_cast<std::uint32_t>(std::stoul(entry[0]));
        std::uint32_t const level = static_cast<std::uint32_t>(std::stoul(entry[2]));
        bool const cap = level == 60 || level == 70 || level == 80;
        atCaps += cap;
        auto const it = classes.find(cls);
        std::string const fault =
            it == classes.end() ? "class: no talents" : TalentLinkRules::Check(it->second, entry[3], level);
        if (cap)
            checkedAtCaps += fault.empty();
        if (fault.empty())
            continue;
        ++refused;
        std::string const name = names.count(entry[0] + "." + entry[1]) ? names[entry[0] + "." + entry[1]] : "";
        std::cout << "LINK REFUSED " << entry[0] << "." << entry[1] << "." << entry[2] << " (" << name << "): " << fault
                  << "\n";
    }
    Expect(!links.empty(), "conf.dist holds premade links");
    std::cout << "links: " << links.size() << " read, " << refused << " refused (" << atCaps - checkedAtCaps << " of "
              << atCaps << " at level 60/70/80)\n";

    std::map<std::string, SpecLinks> specs;  // "<class>.<spec>" -> its links
    for (std::vector<std::string> const& entry : links)
        specs[entry[0] + "." + entry[1]][static_cast<std::uint32_t>(std::stoul(entry[2]))] = entry[3];
    std::map<std::uint32_t, std::uint32_t> spellOf;  // talent id -> rank-1 spell
    for (auto const& row : ReadDbc(dbcDir / "Talent.dbc"))
        spellOf[row[0]] = row[4];
    std::set<std::uint32_t> active;
    for (auto const& row : ReadDbc(dbcDir / "Spell.dbc"))
        if (row.size() > 4 && !(row[4] & 0x40))  // Attributes, SPELL_ATTR0_PASSIVE
            active.insert(row[0]);
    for (auto const& [talent, spell] : spellOf)
        if (active.count(spell))
            buttons.insert(talent);
    Expect(buttons.size() >= 150, "buttons among the talents: " + std::to_string(buttons.size()));

    EraRules();
    EraCases(classes, specs);
    OrderCases(classes, specs, names, printOrder);
    MoveToolCases(classes, specs, names, spellOf);
    IdleTalentCases(classes, specs, names);

    std::cout << "talent-link: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
