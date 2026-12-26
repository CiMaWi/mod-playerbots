/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of the aura names' spell ids (src/Bot/Engine/AuraNameRules.h): for every name in the code and every
// spell of Spell.dbc, the table's answer is that of the direct comparison of the names (argv[1] = the module root,
// argv[2] = the dbc folder). The names: every string literal of src (and of mod-dungeon-clear's src beside it) that is
// an argument on a HasAura, GetAura or HasAnyAuraOf line or is a spell's name in any case, a sample of the store's own
// names, all of those beyond ASCII, and the odd ones. A table without the length test must differ.
// The core's Utf8toWStr, wstrToLower and Utf8FitTo are repeated here over the core's own utf8 library and wcharToLower.

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "AuraNameRules.h"
#include "Util.h"
#include "utf8.h"

namespace
{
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

bool ToLowerWide(std::string_view text, std::wstring& wide)
{
    wide.clear();
    try
    {
        utf8::utf8to16(text.begin(), text.end(), std::back_inserter(wide));
    }
    catch (std::exception const&)
    {
        wide.clear();
        return false;
    }
    std::transform(wide.begin(), wide.end(), wide.begin(), wcharToLower);
    return true;
}

bool FitsTo(std::string_view text, std::wstring_view search)
{
    std::wstring wide;
    return ToLowerWide(text, wide) && wide.find(search) != std::wstring::npos;
}

std::vector<char> strings;                 // Spell.dbc's string block
std::vector<AuraNameRules::Spell> spells;  // every spell with an English name

bool LoadSpells(std::filesystem::path const& file)
{
    constexpr std::size_t ID = 0;
    constexpr std::size_t NAME = 136;
    std::ifstream in(file, std::ios::binary);
    char magic[4]{};
    std::uint32_t header[4]{};  // records, fields, record size, string block size
    in.read(magic, 4);
    in.read(reinterpret_cast<char*>(header), sizeof(header));
    if (!in || std::string(magic, 4) != "WDBC" || header[2] != header[1] * 4 || header[1] <= NAME)
        return false;

    std::vector<std::uint32_t> fields(static_cast<std::size_t>(header[0]) * header[1]);
    in.read(reinterpret_cast<char*>(fields.data()), static_cast<std::streamsize>(fields.size() * 4));
    strings.resize(static_cast<std::size_t>(header[3]) + 1);
    in.read(strings.data(), header[3]);
    if (!in)
        return false;

    for (std::size_t row = 0; row < header[0]; ++row)
    {
        std::uint32_t const* const record = &fields[row * header[1]];
        if (record[NAME] < header[3] && strings[record[NAME]])
            spells.push_back({std::string_view(&strings[record[NAME]]), record[ID]});
    }
    return true;
}

struct Source
{
    static std::vector<AuraNameRules::Spell> Spells() { return spells; }
    static bool Lower(std::string_view name, std::wstring& lower) { return ToLowerWide(name, lower); }
    static bool Matches(std::string_view spellName, std::wstring_view asked)
    {
        return AuraNameRules::Matches(spellName, asked, FitsTo);
    }
};

struct NoLengthTest : Source
{
    static bool Matches(std::string_view spellName, std::wstring_view asked)
    {
        return !spellName.empty() && FitsTo(spellName, asked);
    }
};

std::string AsciiLower(std::string_view text)
{
    std::string lower(text);
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return lower;
}

// The string literals of one line of code, outside its // comment
std::vector<std::string> Literals(std::string const& line)
{
    std::vector<std::string> found;
    for (std::size_t i = 0; i < line.size(); ++i)
    {
        if (line[i] == '/' && i + 1 < line.size() && line[i + 1] == '/')
            break;
        if (line[i] != '"' && line[i] != '\'')
            continue;
        char const quote = line[i];
        std::string text;
        for (++i; i < line.size() && line[i] != quote; ++i)
        {
            if (line[i] == '\\' && i + 1 < line.size())
                ++i;
            text += line[i];
        }
        if (quote == '"')
            found.push_back(text);
    }
    return found;
}

// Adds the names of every source file below `root`; returns how many literals stood on an aura look-up's line
std::size_t AddCodeNames(std::filesystem::path const& root, std::set<std::string> const& spellNames,
                         std::set<std::string>& names)
{
    std::size_t asked = 0;
    for (auto const& file : std::filesystem::recursive_directory_iterator(root))
    {
        std::string const extension = file.path().extension().string();
        if (extension != ".cpp" && extension != ".h" && extension != ".inc")
            continue;
        std::ifstream in(file.path(), std::ios::binary);
        for (std::string line; std::getline(in, line);)
        {
            bool const lookUp = line.find("HasAura(") != std::string::npos ||
                                line.find("GetAura(") != std::string::npos ||
                                line.find("HasAnyAuraOf(") != std::string::npos;
            for (std::string const& literal : Literals(line))
            {
                if (lookUp)
                    ++asked;
                if (lookUp || spellNames.count(AsciiLower(literal)))
                    names.insert(literal);
            }
        }
    }
    return asked;
}

// The comparison the table stands for, written out: of one aura's spell name with the asked name
bool Direct(std::string_view auraName, bool readable, std::wstring const& wnamepart)
{
    if (!readable)
        return false;
    return !(auraName.empty() || auraName.length() != wnamepart.length() || !FitsTo(auraName, wnamepart));
}

template <class Rules>
std::size_t Differences(std::set<std::string> const& names, std::size_t& hits, std::string& first)
{
    AuraNameRules::Table<Rules> table;
    std::size_t differ = 0;
    for (std::string const& name : names)
    {
        std::wstring lower;
        bool const readable = ToLowerWide(name, lower);
        AuraNameRules::Entry const& entry = table.Of(name);
        if (entry.readable != readable)
            ++differ;
        for (AuraNameRules::Spell const& spell : spells)
        {
            bool const today = Direct(spell.name, readable, lower);
            hits += today;
            if (today == entry.Holds(spell.id))
                continue;
            if (!differ++)
                first = name + " against " + std::string(spell.name) + " (" + std::to_string(spell.id) + ")";
        }
    }
    return differ;
}

void CheckThreads(std::set<std::string> const& names)
{
    AuraNameRules::Table<Source> table;
    std::vector<std::string> const order(names.begin(), names.end());
    constexpr std::size_t THREADS = 4;
    std::vector<std::vector<AuraNameRules::Entry const*>> seen(
        THREADS, std::vector<AuraNameRules::Entry const*>(order.size(), nullptr));
    std::vector<std::thread> threads;
    for (std::size_t t = 0; t < THREADS; ++t)
        threads.emplace_back(
            [&, t]()
            {
                for (std::size_t i = 0; i < order.size(); ++i)
                {
                    std::size_t const at = t % 2 ? order.size() - 1 - i : i;
                    seen[t][at] = &table.Of(order[at]);
                }
            });
    for (std::thread& thread : threads)
        thread.join();

    bool one = true;
    for (std::size_t i = 0; i < order.size(); ++i)
        for (std::size_t t = 0; t < THREADS; ++t)
            one = one && seen[t][i] == &table.Of(order[i]) && seen[t][i]->name == order[i];
    Expect(one, "every thread gets the one entry of a name");
}
}  // namespace

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        std::cout << "usage: aura-name-selftest <module root> <dbc folder>\n";
        return 2;
    }
    std::filesystem::path const repo = argv[1];
    if (!LoadSpells(std::filesystem::path(argv[2]) / "Spell.dbc"))
    {
        std::cout << "Spell.dbc missing or malformed in " << argv[2] << "\n";
        return 2;
    }

    std::set<std::string> spellNames;
    std::set<std::string> names = {"", " ", "renew", "RENEW", "Renew", "renew ", "no such spell", "\xff", "Renew\xc3"};
    for (std::size_t i = 0; i < spells.size(); ++i)
    {
        std::string_view const name = spells[i].name;
        spellNames.insert(AsciiLower(name));
        bool const ascii = std::all_of(name.begin(), name.end(), [](char c) { return !(c & 0x80); });
        if (!ascii || i % 100 == 0)
            names.insert(std::string(name));
    }
    std::size_t asked = AddCodeNames(repo / "src", spellNames, names);
    std::filesystem::path const dungeonClear = repo.parent_path() / "mod-dungeon-clear" / "src";
    if (std::filesystem::exists(dungeonClear))
        asked += AddCodeNames(dungeonClear, spellNames, names);
    Expect(asked > 100, "the code's aura look-ups were read");

    std::size_t hits = 0;
    std::string first;
    std::size_t const differ = Differences<Source>(names, hits, first);
    Expect(differ == 0, std::to_string(differ) + " differences from the direct comparison, first: " + first);
    Expect(hits > names.size(), "the names match spells");

    std::size_t mutantHits = 0;
    std::string mutantFirst;
    std::size_t const mutant = Differences<NoLengthTest>(names, mutantHits, mutantFirst);
    Expect(mutant > 0, "a table without the length test differs");

    CheckThreads(names);

    std::cout << names.size() << " names, " << asked << " literals on look-up lines, " << spells.size() << " spells, "
              << hits << " matches, " << differ << " differences; without the length test " << mutant
              << " (first: " << mutantFirst << ")\n";
    std::cout << "aura-name: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
