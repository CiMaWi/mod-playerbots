/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of which bag items the equip pass puts on (planner-4 PW19, src/Ai/World/Rpg/EquipPassRules.h).
// The model's usage says what the engine says today: an entry is wanted when its most durable copy (worn or in the
// bags) is not broken, so a broken bag copy is "wanted" whenever a whole copy exists (the w7 bot 639 loop with the
// Bard's Belt). The rule must leave a broken copy out and still pick the whole one, and of two copies of one item the
// better one (EC49: an enchanted copy over a bare one). Cases C1 to C9, then six mutants of the rule (a second function
// copy with one change each), each of which must fail its named case. Usage: equip-pass-selftest. Exit code 1 on a
// failed check or a surviving mutant.
#include <algorithm>
#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "EquipPassRules.h"

using EquipPass::BagCopy;
using Result = std::vector<uint64_t>;

namespace
{
constexpr uint32_t BELT = 6558;
constexpr uint32_t RING = 1000;
constexpr uint32_t MAX_DURABILITY = 100;

int passed = 0;
int failed = 0;
std::string currentFailures;

void Check(bool condition, std::string const& name, std::set<std::string>& failures, std::string const& caseName)
{
    if (condition)
    {
        ++passed;
        return;
    }
    ++failed;
    failures.insert(caseName);
    std::cout << "FAIL: " << name << "\n";
}

// The rule with one fault each. mutant 0 is the production rule
template <class UsageFn, class ScoreFn>
Result MutantSelect(int mutant, std::vector<BagCopy> const& copies, UsageFn usage, ScoreFn score)
{
    if (mutant == 0)
        return EquipPass::Select(copies, usage, score);

    std::vector<std::pair<float, uint64_t>> candidates;
    std::unordered_set<std::string> judged;
    for (BagCopy const& copy : copies)
    {
        if (!copy.equippable)
            continue;

        bool broken = EquipPass::IsBroken(copy.durability, copy.maxDurability);
        if (mutant == 3)
            broken = copy.durability < copy.maxDurability;
        if (mutant == 4)
            broken = copy.durability == 0;
        if (mutant != 1 && mutant != 2 && broken)
            continue;

        std::string key = std::to_string(copy.entry) + "," + std::to_string(copy.suffix);
        if (!judged.insert(key).second)
            continue;
        if (mutant == 2 && broken)
            continue;

        if (usage(copy.entry, copy.suffix))
            candidates.emplace_back(score(copy), copy.guid);
    }
    if (mutant != 5)
        std::stable_sort(candidates.begin(), candidates.end(),
                         [](auto const& a, auto const& b) { return a.first < b.first; });
    Result result;
    for (auto const& candidate : candidates)
        result.push_back(candidate.second);
    return result;
}

struct Model
{
    std::vector<BagCopy> bags;
    std::vector<BagCopy> worn;
    std::map<std::pair<uint32_t, int32_t>, float> scores;
    std::map<uint64_t, float> pieces;  // a copy's own score (its enchant), over its entry's

    // The engine as it behaves today: the entry's most durable copy decides, a broken lone copy is not wanted
    bool Wants(uint32_t entry, int32_t /*suffix*/) const
    {
        bool whole = false;
        for (auto const* list : {&bags, &worn})
            for (BagCopy const& copy : *list)
                if (copy.entry == entry && !EquipPass::IsBroken(copy.durability, copy.maxDurability))
                    whole = true;
        return whole;
    }

    float ScoreOf(BagCopy const& copy) const
    {
        auto it = pieces.find(copy.guid);
        return it == pieces.end() ? Score(copy.entry, copy.suffix) : it->second;
    }

    float Score(uint32_t entry, int32_t suffix) const
    {
        auto it = scores.find({entry, suffix});
        return it == scores.end() ? 1.0f : it->second;
    }
};

BagCopy Copy(uint64_t guid, uint32_t entry, int32_t suffix, uint32_t durability,
             uint32_t maxDurability = MAX_DURABILITY)
{
    return {guid, entry, suffix, durability, maxDurability, true};
}

using SelectFn = std::function<Result(Model const&)>;

Result Run(int mutant, Model const& model)
{
    return MutantSelect(
        mutant, model.bags, [&model](uint32_t e, int32_t s) { return model.Wants(e, s); },
        [&model](BagCopy const& c) { return model.ScoreOf(c); });
}

// All cases against the rule with `mutant`; returns the names of the cases that failed
std::set<std::string> RunCases(int mutant, bool print)
{
    std::set<std::string> failures;
    auto check = [&](bool ok, std::string const& caseName) { Check(ok, caseName, failures, caseName.substr(0, 2)); };
    if (!print)
        std::cout.setstate(std::ios::failbit);

    {  // C1: the finding, a whole copy worn, one broken copy in the bags that scores higher
        Model m;
        m.worn = {Copy(1, BELT, 0, 80)};
        m.bags = {Copy(2, BELT, 0, 0)};
        m.scores[{BELT, 0}] = 9.0f;
        check(Run(mutant, m).empty(), "C1 broken bag copy with a whole copy worn: no candidate");
    }
    {  // C2: broken copy first, whole copy second, same entry and suffix
        Model m;
        m.bags = {Copy(10, BELT, 0, 0), Copy(11, BELT, 0, 70)};
        Result const r = Run(mutant, m);
        check(r == Result{11}, "C2 broken copy met first does not hide the whole copy");
    }
    {  // C3: a whole copy alone
        Model m;
        m.bags = {Copy(20, BELT, 0, 100)};
        check(Run(mutant, m) == Result{20}, "C3 a whole copy is still an upgrade");
    }
    {  // C4: two suffixes
        Model m;
        m.bags = {Copy(30, BELT, 5, 0), Copy(31, BELT, 7, 50)};
        check(Run(mutant, m) == Result{31}, "C4 the whole copy of the other suffix is chosen, the broken one not");
    }
    {  // C5: damaged, not broken
        Model m;
        m.bags = {Copy(40, BELT, 0, 1)};
        check(Run(mutant, m) == Result{40}, "C5 durability 1 of 100 is not broken");
    }
    {  // C6: no durability at all
        Model m;
        m.bags = {Copy(50, RING, 0, 0, 0)};
        check(Run(mutant, m) == Result{50}, "C6 an item with maximum durability 0 is not broken");
    }
    {  // C7: order
        Model m;
        m.bags = {Copy(60, 2001, 0, 100), Copy(61, 2002, 0, 100)};
        m.scores[{2001, 0}] = 3.0f;
        m.scores[{2002, 0}] = 1.5f;
        check(Run(mutant, m) == Result{61, 60}, "C7 lowest score first");
    }
    {  // C9: the enchanted copy behind a bare one wins; with no enchant the first copy stands (control)
        Model m;
        m.bags = {Copy(70, RING, 0, 100), Copy(71, RING, 0, 100)};
        m.scores[{RING, 0}] = 2.0f;
        check(Run(mutant, m) == Result{70}, "C9 two bare copies: one candidate, the first");
        m.pieces[71] = 5.0f;
        check(Run(mutant, m) == Result{71}, "C9 the enchanted copy wins over the bare one");
    }
    {  // C8: invariants over random bags
        constexpr uint32_t SEED = 20261221;
        std::mt19937 rng(SEED);
        if (print)
            std::cout << "C8 seed " << SEED << ", 2000 bags\n";
        bool noBroken = true;
        bool oncePerKey = true;
        bool sorted = true;
        bool again = true;
        for (int bag = 0; bag < 2000; ++bag)
        {
            Model m;
            int const count = static_cast<int>(rng() % 13);
            std::map<uint64_t, BagCopy> byGuid;
            for (int i = 0; i < count; ++i)
            {
                uint32_t const entry = 100 + rng() % 6;
                int32_t const suffix = static_cast<int32_t>(rng() % 2) * 9;
                uint32_t const maxDur = rng() % 5 == 0 ? 0 : MAX_DURABILITY;
                uint32_t const dur = maxDur && rng() % 3 ? 0 : rng() % (maxDur + 1);
                BagCopy c = Copy(1000 + i, entry, suffix, dur, maxDur);
                m.bags.push_back(c);
                byGuid[c.guid] = c;
                m.scores[{entry, suffix}] = static_cast<float>(rng() % 50) / 4.0f;
            }
            if (rng() % 2)
                m.worn.push_back(Copy(5000, 100 + rng() % 6, 0, 100));

            Result const r = Run(mutant, m);
            if (r != Run(mutant, m))
                again = false;
            std::set<std::pair<uint32_t, int32_t>> seen;
            for (uint64_t guid : r)
            {
                BagCopy const& c = byGuid[guid];
                if (EquipPass::IsBroken(c.durability, c.maxDurability))
                    noBroken = false;
                if (!seen.insert({c.entry, c.suffix}).second)
                    oncePerKey = false;
            }
            for (size_t i = 1; i < r.size(); ++i)
                if (m.Score(byGuid[r[i]].entry, byGuid[r[i]].suffix) <
                    m.Score(byGuid[r[i - 1]].entry, byGuid[r[i - 1]].suffix))
                    sorted = false;
            // every whole, wanted (entry, suffix) appears once
            std::set<std::pair<uint32_t, int32_t>> expected;
            for (BagCopy const& c : m.bags)
                if (!EquipPass::IsBroken(c.durability, c.maxDurability) && m.Wants(c.entry, c.suffix))
                    expected.insert({c.entry, c.suffix});
            if (expected != seen)
                oncePerKey = false;
        }
        check(noBroken, "C8 no broken copy in a result");
        check(oncePerKey, "C8 every whole wanted (entry, suffix) exactly once");
        check(sorted, "C8 sorted by score ascending");
        check(again, "C8 deterministic");
    }

    if (!print)
        std::cout.clear();
    return failures;
}
}  // namespace

int main()
{
    std::set<std::string> const base = RunCases(0, true);
    std::cout << "production rule: " << (base.empty() ? "all cases pass" : "CASES FAIL") << "\n";

    std::map<int, std::string> const named = {{1, "C1"}, {2, "C2"}, {3, "C5"}, {4, "C6"}, {5, "C7"}, {6, "C9"}};
    int survivors = 0;
    for (auto const& [mutant, caseName] : named)
    {
        int const before = failed;
        std::set<std::string> const failures = RunCases(mutant, false);
        failed = before;  // a mutant's failures are expected, not failures of the rule
        if (failures.count(caseName))
            std::cout << "mutant M" << mutant << " killed by " << caseName << "\n";
        else
        {
            ++survivors;
            std::cout << "FAIL: mutant M" << mutant << " survived (" << caseName << " did not fail)\n";
        }
    }

    failed += survivors;
    std::cout << "\nequip-pass: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
