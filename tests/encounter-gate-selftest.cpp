/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the encounter gate (living-world pve-development WPE22, WPE22a; EncounterGate.h):
//  1. with a made-up table: everything, nothing and one encounter opened install exactly the right rules, in order, and
//     the others are deleted; a strategy without a table waits for its whole instance;
//  2. a scan of the instance strategies' sources: every trigger, multiplier and exclusion of a strategy with a table
//     stands in it, and every row names one of them. The scan has made-up sources of its own that it must refuse.
// The server's console checks the same on the built strategies (`playerbots encounter check`).
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Bot /I src/Bot/Engine tests/encounter-gate-selftest.cpp

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "EncounterGate.h"

namespace
{
namespace fs = std::filesystem;
using namespace EncounterGate;
using EncounterBookRules::View;

int passed = 0;
int failed = 0;

void Check(bool pass, std::string const& name)
{
    std::printf("%s %s\n", pass ? "PASS" : "FAIL", name.c_str());
    (pass ? passed : failed)++;
}

struct Node
{
    static inline int alive = 0;
    std::string name;

    explicit Node(std::string text) : name(std::move(text)) { ++alive; }
    ~Node() { --alive; }
    std::string const& getName() const { return name; }
};

constexpr Row TABLE[] = {
    {Kind::Trigger, "ground", GENERAL}, {Kind::Trigger, "first", 10},  {Kind::Trigger, "shared", 10},
    {Kind::Trigger, "shared", 11},      {Kind::Trigger, "second", 11}, {Kind::Multiplier, "first", 11},
    {Kind::Exclusion, "adds", 10},
};

// The names left of an engine that already held one node of another strategy
std::string Left(Table table, bool instanceKnown, View const& view, Kind what = Kind::Trigger)
{
    std::vector<Node*> nodes;
    for (char const* name : {"other strategy", "second", "ground", "first", "shared", "first", "no row"})
        nodes.push_back(new Node(name));
    DropHeld(nodes, 1, what, Gate{table, instanceKnown, view});
    std::string left;
    for (Node* node : nodes)
    {
        left += (left.empty() ? "" : ",") + node->name;
        delete node;
    }
    return Node::alive ? "leaked" : left;
}

void Filter()
{
    std::string const every = "other strategy,second,ground,first,shared,first,no row";
    View const nothing;
    View const all{.All = true};
    View const first{.Opened = {10}};
    View const second{.Opened = {11}};
    Check(Left(TABLE, false, all) == every, "everything known: nothing is left out, the order stays");
    Check(Left(TABLE, false, nothing) == "other strategy,ground", "nothing known: the general rule alone");
    Check(Left(TABLE, false, first) == "other strategy,ground,first,shared,first",
          "one opened: its rules, one of two encounters too");
    Check(Left(TABLE, false, second) == "other strategy,second,ground,shared", "the other one opened: its rules");
    Check(Left(TABLE, true, View{.Opened = {10, 11}}) == every, "the instance opened: a rule without a row too");
    Check(Left(TABLE, false, second, Kind::Multiplier) == "other strategy,first,first",
          "a row is of one kind: the multiplier of the same name has its own encounter");
    Check(Left({}, false, nothing) == "other strategy", "no table, nothing known: nothing is installed");
    Check(Left({}, false, first) == "other strategy", "no table, one opened: nothing is installed");
    Check(Left({}, true, nothing) == every && Left({}, false, all) == every,
          "no table: installed whole with the instance opened, or everything known");

    auto const excludes = [](Table table, bool instanceKnown, View const& view)
    { return Gate{table, instanceKnown, view}.InstallsAny(Kind::Exclusion); };
    Check(!excludes(TABLE, false, nothing) && !excludes(TABLE, false, second) && excludes(TABLE, false, first) &&
              excludes(TABLE, false, all),
          "exclusions: asked only once one of them is known");
    Check(!excludes({}, false, first) && excludes({}, true, nothing), "exclusions without a table: the whole instance");
}

std::string ReadFile(fs::path const& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

using Names = std::set<std::pair<std::string, std::string>>;  // kind and name

struct Scan
{
    Names Rules;
    Names Rows;
    std::vector<std::string> Unread;  // rules whose name the scan cannot read
};

// `source`: the .cpp files of a strategy's folder in one text, comments out; `headers`: its .h files
Scan Read(std::string const& source, std::string const& headers)
{
    auto const each = [](std::string const& text, char const* pattern, auto&& take)
    {
        std::regex const regex(pattern);
        for (std::sregex_iterator match(text.begin(), text.end(), regex), end; match != end; ++match)
            take(*match);
    };

    Scan scan;
    each(source, R"re(\{\s*Kind::(\w+),\s*"([^"]+)",\s*\w+\s*\})re",
         [&](std::smatch const& match) { scan.Rows.emplace(match[1], match[2]); });
    each(source + headers, R"re(\bnew\s+TriggerNode\s*\(\s*("([^"]+)")?)re",
         [&](std::smatch const& match)
         {
             if (match[1].matched)
                 scan.Rules.emplace("Trigger", match[2]);
             else
                 scan.Unread.push_back("a trigger node's name is no literal");
         });
    each(source, R"re(\btriggers\s*\.\s*(emplace_back|insert|push_back)\s*\(\s*(new\s+TriggerNode)?)re",
         [&](std::smatch const& match)
         {
             if (!match[2].matched)
                 scan.Unread.push_back("a trigger node is added without `new TriggerNode`");
         });
    each(source, R"re(\bmultipliers\s*\.\s*(?:emplace_back|insert|push_back)\s*\(\s*(?:new\s+(\w+))?)re",
         [&](std::smatch const& match)
         {
             std::string const type = match[1];
             std::smatch name;
             std::regex const constructor("\\b" + type +
                                          R"re(\s*\(\s*PlayerbotAI\s*\*\s*\w+\s*\)\s*:\s*\w+\(\s*\w+,\s*"([^"]+)")re");
             if (!type.empty() && std::regex_search(headers, name, constructor))
                 scan.Rules.emplace("Multiplier", name[1]);
             else
                 scan.Unread.push_back("a multiplier's name is not found: '" + type + "'");
         });
    each(source, R"re(\bExclude\s*\(\s*exclusions,\s*("([^"]+)")?)re",
         [&](std::smatch const& match)
         {
             if (match[1].matched)
                 scan.Rules.emplace("Exclusion", match[2]);
             else
                 scan.Unread.push_back("an exclusion's name is no literal");
         });
    each(source, R"re(\bexclusions\s*\.\s*(insert|emplace|merge)\b)re",
         [&](std::smatch const&) { scan.Unread.push_back("a target is excluded past Strategy::Exclude"); });
    return scan;
}

// What is wrong, empty when nothing
std::string Faults(Scan const& scan)
{
    std::string faults;
    for (std::string const& unread : scan.Unread)
        faults += unread + "; ";
    for (auto const& [kind, name] : scan.Rules)
        if (!scan.Rows.contains({kind, name}))
            faults += "no row for " + kind + " '" + name + "'; ";
    for (auto const& [kind, name] : scan.Rows)
        if (!scan.Rules.contains({kind, name}))
            faults += "the row " + kind + " '" + name + "' names nothing; ";
    return faults;
}

std::string StripComments(std::string const& text)
{
    return std::regex_replace(text, std::regex(R"re(("[^"\n]*")|//[^\n]*|/\*[^*]*\*+(?:[^/*][^*]*\*+)*/)re"), "$1");
}

void ScanCases()
{
    std::string const headers = "class M : public Multiplier { M(PlayerbotAI* botAI) : Multiplier(botAI, \"m\") {} };";
    std::string const rows =
        "{Kind::Trigger, \"t\", GENERAL}, {Kind::Multiplier, \"m\", 5}, {Kind::Exclusion, \"e\", 5}";
    std::string const rules =
        "triggers.push_back(new TriggerNode(\"t\", {})); multipliers.push_back(new M(botAI)); "
        "Exclude(exclusions, \"e\", guid);";
    auto const faulty = [&](std::string const& source) { return !Faults(Read(source, headers)).empty(); };
    Check(!faulty(rows + rules), "scan: a complete table passes");
    Check(faulty(rows + rules + "triggers.push_back(new TriggerNode(\"u\", {}));"), "scan: a trigger without a row");
    Check(faulty("{Kind::Trigger, \"t\", 5}, {Kind::Exclusion, \"e\", 5}" + rules), "scan: a multiplier without a row");
    Check(faulty(rows + rules + "Exclude(exclusions, \"f\", guid);"), "scan: an exclusion without a row");
    Check(faulty(rows + ", {Kind::Trigger, \"m\", 5}" + rules), "scan: a row of the wrong kind names nothing");
    Check(faulty(rows + rules + "auto* node = new TriggerNode(name, {});"),
          "scan: a helper's trigger, name not literal");
    Check(faulty(rows + rules + "for (auto* node : Shared()) triggers.push_back(node);"), "scan: a helper's node");
    Check(faulty(rows + rules + "multipliers.push_back(new N(botAI));"), "scan: a multiplier of another file");
    Check(faulty(rows + rules + "exclusions.insert(guid);"), "scan: a target excluded past the gate");
}

void ScanSources()
{
    int tables = 0;
    for (char const* root : {"src/Ai/Raid", "src/Ai/Dungeon"})
        for (auto const& folder : fs::directory_iterator(root))
        {
            if (!folder.is_directory())
                continue;
            std::string source;
            std::string headers;
            for (auto const& file : fs::recursive_directory_iterator(folder))
                if (file.path().extension() == ".cpp")
                    source += ReadFile(file.path());
                else if (file.path().extension() == ".h")
                    headers += ReadFile(file.path());
            if ((source + headers).find("GetEncounterTable") == std::string::npos)
                continue;

            ++tables;
            Scan const scan = Read(StripComments(source), StripComments(headers));
            std::string const faults = Faults(scan);
            Check(faults.empty() && !scan.Rules.empty(), folder.path().filename().string() + ": " +
                                                             std::to_string(scan.Rules.size()) + " rules, " +
                                                             (faults.empty() ? "each with a row" : faults));
        }
    Check(tables >= 2, "strategies with a table: " + std::to_string(tables));
}
}  // namespace

int main()
{
    Filter();
    ScanCases();
    ScanSources();
    std::printf("encounter-gate: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
