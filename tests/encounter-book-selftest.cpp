/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the encounter book's rules (living-world pve-development WPE21, EncounterBookRules.h): which clear
// counts, and that one clear opens every difficulty's id of that encounter and no other.
// Build (Git Bash, module root): clang-cl /std:c++20 /EHsc /W4 /WX /I src/Bot tests/encounter-book-selftest.cpp

#include <cstdio>
#include <optional>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

#include "EncounterBookRules.h"

namespace
{
using namespace EncounterBookRules;

int passed = 0;
int failed = 0;

void Check(bool pass, std::string const& name)
{
    std::printf("%s %s\n", pass ? "PASS" : "FAIL", name.c_str());
    (pass ? passed : failed)++;
}

constexpr uint32_t PARTY = 7;
constexpr uint32_t OTHER = 8;
constexpr uint32_t MAP = 540;
constexpr uint32_t TIME = 1000;

std::vector<Present> Bots(uint32_t count, uint32_t group) { return std::vector<Present>(count, {false, group}); }

std::vector<Present> With(std::vector<Present> present, Present const& player)
{
    present.push_back(player);
    return present;
}

void Persons()
{
    Check(!ClearedByPerson({}), "nobody inside: no clear");
    Check(!ClearedByPerson(Bots(5, PARTY)), "a bot-only group: no clear");
    Check(!ClearedByPerson(Bots(1, 0)), "a lone bot: no clear");
    Check(ClearedByPerson(With(Bots(4, PARTY), {true, PARTY})), "a person in the group: a clear");
    Check(ClearedByPerson(With(Bots(39, PARTY), {true, PARTY})), "a person in a raid: a clear");
    Check(!ClearedByPerson(With(Bots(5, PARTY), {true, 0})), "a person without a group beside a bot group: no clear");
    Check(!ClearedByPerson(With(Bots(5, PARTY), {true, OTHER})), "a person of another group: no clear");
    Check(!ClearedByPerson(With(Bots(1, 0), {true, 0})), "a person and a bot, neither grouped: no clear");
    Check(ClearedByPerson({{true, 0}}), "a person alone: a clear");
    Check(ClearedByPerson({{true, PARTY}}), "a person alone, its group elsewhere: a clear");
}

// The heroic mode of the map adds an encounter in the middle, so the client's indexes shift: normal A 10, B 11;
// heroic A 20, the added one 21, B 22. Another map's encounter has B's credit entry.
Book MakeBook()
{
    Book book;
    book.Add(10, 0, {MAP, 0, 100});
    book.Add(11, 0, {MAP, 0, 101});
    book.Add(20, 1, {MAP, 0, 100});
    book.Add(21, 1, {MAP, 0, 102});
    book.Add(22, 1, {MAP, 0, 101});
    book.Add(30, 0, {MAP + 1, 0, 101});
    book.Add(31, 0, {MAP, 1, 101});
    return book;
}

void Opens()
{
    Book book = MakeBook();
    Check(book.Opened().empty() && !book.Find(11), "a new book: nothing is open");

    std::optional<Clear> const first = book.Learn(11, TIME);
    Check(first && first->Encounter == 11 && first->Map == MAP && first->Time == TIME, "the first clear is stored");
    Check(book.Opened() == std::unordered_set<uint32_t>{11, 22}, "it opens that encounter at both difficulties only");
    Check(book.Find(22) && book.Find(22)->Encounter == 11, "the other difficulty finds the first clear");

    Check(!book.Learn(11, TIME + 1) && !book.Learn(22, TIME + 2), "a second clear at any difficulty is none");
    Check(book.Clears().size() == 1 && book.Find(11)->Time == TIME, "a second clear changes nothing");

    Check(!book.Learn(99, TIME) && !book.Exists(99) && book.Clears().size() == 1, "an unknown id opens nothing");

    std::optional<Clear> const forgotten = book.Forget(22);
    Check(forgotten && forgotten->Encounter == 11, "forget by the other difficulty's id names the stored row");
    Check(book.Opened().empty() && !book.Forget(11), "forget closes the encounter, once");
    Check(book.Learn(22, TIME + 3).has_value(), "a closed encounter opens again");
}

// An instance is open once every encounter of that map and difficulty is
void OpensInstances()
{
    Book book = MakeBook();
    Check(book.OpenedInstances().empty(), "a new book: no instance is open");
    book.Learn(10, TIME);
    book.Learn(11, TIME);
    Check(book.OpenedInstances().empty(), "an encounter of the instance is missing: not open");
    book.Learn(31, TIME);
    Check(book.OpenedInstances() == std::set<Instance>{{MAP, 0}},
          "all of the normal mode: open there, not in the heroic mode, which has one more");
    book.Learn(21, TIME);
    Check(book.OpenedInstances() == std::set<Instance>{{MAP, 0}, {MAP, 1}}, "the added one too: open in both");
    book.Forget(20);
    Check(book.OpenedInstances().empty(), "a closed encounter closes both");

    View const none;
    View const all{.All = true};
    Check(!none.Knows(10) && !none.KnowsInstance({MAP, 0}), "an empty view knows nothing");
    Check(all.Knows(10) && all.KnowsInstance({MAP, 0}), "the setting all knows everything");
}

void Words()
{
    Check(KnowledgeOf("cleared") == Knowledge::Cleared && KnowledgeOf("all") == Knowledge::All && !KnowledgeOf("on"),
          "the setting's words");
}
}  // namespace

int main()
{
    Persons();
    Opens();
    OpensInstances();
    Words();
    std::printf("encounter-book: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
