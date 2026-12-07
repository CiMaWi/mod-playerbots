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
// Also: argv[3] = a single link to check as "<class> <level> <link>".

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "TalentLinkRules.h"

namespace
{
using TalentLinkRules::Tabs;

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

    if (argc > 3)  // one link: "<class> <level> <link>"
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

    std::cout << "talent-link: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
