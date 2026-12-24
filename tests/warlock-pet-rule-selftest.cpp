/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Class combat KC11d-2 (KC.34): the warlock's pet by band, spec and group (WarlockPetRule::PetFor) and the summon it
// casts now (SummonFor), at every band, tab and group state, with a hand-set pet and without shards. Each mutant (a
// rule with one fault) must fail at least one case, so the cases tell the rule from its faults. Exit code 1 on a
// failed check.
#include <iostream>
#include <string>
#include <vector>

#include "WarlockPetRule.h"

using namespace WarlockPetRule;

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

// A bot that knows every summon its level allows (a levelling bot that trained them), the Felguard only with the
// Demonology talent
Facts Bot(uint32_t level, Tab tab, bool grouped, Pet handSet = Pet::None)
{
    Facts facts;
    facts.level = level;
    facts.tab = tab;
    facts.grouped = grouped;
    facts.handSet = handSet;
    for (Pet pet : {Pet::Imp, Pet::Voidwalker, Pet::Succubus, Pet::Felhunter})
        facts.knows[static_cast<size_t>(pet)] = level >= LearnLevel(pet);
    facts.knows[static_cast<size_t>(Pet::Felguard)] = tab == Tab::Demonology && level >= LearnLevel(Pet::Felguard);
    return facts;
}

struct PetCase
{
    std::string name;
    Facts facts;
    Pet expected;
};

std::vector<PetCase> PetCases()
{
    std::vector<PetCase> cases;
    Tab const tabs[] = {Tab::Affliction, Tab::Demonology, Tab::Destruction};
    char const* const tabNames[] = {"affliction", "demonology", "destruction"};
    for (uint32_t level : {1u, 5u, 9u, 10u, 20u, 29u, 30u, 40u, 49u, 50u, 60u, 70u, 80u})
        for (size_t t = 0; t < 3; ++t)
            for (bool grouped : {false, true})
            {
                Tab const tab = tabs[t];
                Pet expected = Pet::Imp;
                if (level >= 10 && !grouped)
                    expected = tab == Tab::Demonology && level >= 50 ? Pet::Felguard : Pet::Voidwalker;
                else if (level >= 10 && grouped)
                {
                    if (tab == Tab::Affliction && level >= 30)
                        expected = Pet::Felhunter;
                    else if (tab == Tab::Demonology && level >= 50)
                        expected = Pet::Felguard;
                    else if (tab == Tab::Demonology && level >= 30)
                        expected = Pet::Felhunter;
                }
                cases.push_back(
                    {std::string(tabNames[t]) + " " + std::to_string(level) + (grouped ? " grouped" : " solo"),
                     Bot(level, tab, grouped), expected});
            }

    // Among players (class matchups VM10): Destruction brings the Felhunter from 30, the others stay as they are
    auto const amongPlayers = [](uint32_t level, Tab tab, bool grouped)
    {
        Facts facts = Bot(level, tab, grouped);
        facts.amongPlayers = true;
        return facts;
    };
    cases.push_back({"destruction 80 in an arena", amongPlayers(80, Tab::Destruction, true), Pet::Felhunter});
    cases.push_back({"destruction 30 alone in an arena", amongPlayers(30, Tab::Destruction, false), Pet::Felhunter});
    cases.push_back({"destruction 29 in a battleground", amongPlayers(29, Tab::Destruction, true), Pet::Imp});
    cases.push_back({"demonology 80 in an arena", amongPlayers(80, Tab::Demonology, true), Pet::Felguard});
    cases.push_back({"affliction 80 in an arena", amongPlayers(80, Tab::Affliction, true), Pet::Felhunter});

    // a pool bot lowered below a summon's level keeps the spell: the band decides
    cases.push_back({"a demonology bot of 40 that kept the felguard",
                     []
                     {
                         Facts f = Bot(40, Tab::Demonology, false);
                         f.knows[static_cast<size_t>(Pet::Felguard)] = true;
                         return f;
                     }(),
                     Pet::Voidwalker});
    Facts lowAffli = Bot(29, Tab::Affliction, true);
    lowAffli.knows[static_cast<size_t>(Pet::Felhunter)] = true;
    cases.push_back({"a grouped affliction bot of 29 that kept the felhunter", lowAffli, Pet::Imp});
    // an untrained summon: the next choice
    Facts noVoid = Bot(30, Tab::Destruction, false);
    noVoid.knows[static_cast<size_t>(Pet::Voidwalker)] = false;
    cases.push_back({"a solo destruction bot without the voidwalker", noVoid, Pet::Imp});
    Facts noFelguard = Bot(60, Tab::Demonology, true);
    noFelguard.knows[static_cast<size_t>(Pet::Felguard)] = false;
    cases.push_back({"a grouped demonology bot without the felguard", noFelguard, Pet::Felhunter});
    Facts nothing = Bot(5, Tab::Affliction, false);
    nothing.knows[static_cast<size_t>(Pet::Imp)] = false;
    cases.push_back({"a bot that knows no summon", nothing, Pet::None});
    // a hand-set pet wins, in a group and solo, at any band
    cases.push_back({"hand-set succubus, solo", Bot(40, Tab::Affliction, false, Pet::Succubus), Pet::Succubus});
    cases.push_back(
        {"hand-set voidwalker, grouped", Bot(60, Tab::Destruction, true, Pet::Voidwalker), Pet::Voidwalker});
    cases.push_back({"hand-set imp, demonology", Bot(80, Tab::Demonology, false, Pet::Imp), Pet::Imp});
    return cases;
}

struct SummonCase
{
    std::string name;
    Pet wanted;
    Pet out;
    bool anyPetOut;
    bool wantedSummonable;
    bool impSummonable;
    Pet expected;
};

std::vector<SummonCase> SummonCases()
{
    return {
        {"the wanted pet out: nothing", Pet::Voidwalker, Pet::Voidwalker, true, true, true, Pet::None},
        {"no pet, the wanted one summonable", Pet::Voidwalker, Pet::None, false, true, true, Pet::Voidwalker},
        {"no pet and no shard: the imp", Pet::Voidwalker, Pet::None, false, false, true, Pet::Imp},
        {"no pet, nothing summonable", Pet::Felhunter, Pet::None, false, false, false, Pet::None},
        {"the imp out, the voidwalker summonable: replaced", Pet::Voidwalker, Pet::Imp, true, true, true,
         Pet::Voidwalker},
        {"the imp out and no shard: the imp stays", Pet::Voidwalker, Pet::Imp, true, false, true, Pet::None},
        {"the felhunter out, the imp wanted: replaced", Pet::Imp, Pet::Felhunter, true, true, true, Pet::Imp},
        {"a pet out, no pet wanted: it stays", Pet::None, Pet::Imp, true, false, true, Pet::None},
        {"the voidwalker out without a shard, the felhunter wanted: it stays", Pet::Felhunter, Pet::Voidwalker, true,
         false, true, Pet::None},
    };
}

using PetRule = Pet (*)(Facts const&);
using SummonRule = Pet (*)(Pet, Pet, bool, bool, bool);

int FailedPetCases(PetRule rule, bool report)
{
    int failures = 0;
    for (PetCase const& c : PetCases())
        if (rule(c.facts) != c.expected)
        {
            ++failures;
            if (report)
                Check(false, "PetFor: " + c.name);
        }
        else if (report)
            Check(true, c.name);
    return failures;
}

int FailedSummonCases(SummonRule rule, bool report)
{
    int failures = 0;
    for (SummonCase const& c : SummonCases())
        if (rule(c.wanted, c.out, c.anyPetOut, c.wantedSummonable, c.impSummonable) != c.expected)
        {
            ++failures;
            if (report)
                Check(false, "SummonFor: " + c.name);
        }
        else if (report)
            Check(true, c.name);
    return failures;
}

// The mutants: the rule with one fault each
Pet NoHandSet(Facts const& f)
{
    Facts g = f;
    g.handSet = Pet::None;
    return PetFor(g);
}
Pet NoGroup(Facts const& f)
{
    Facts g = f;
    g.grouped = false;
    return PetFor(g);
}
Pet AlwaysGrouped(Facts const& f)
{
    Facts g = f;
    g.grouped = true;
    return PetFor(g);
}
Pet NoLevelGate(Facts const& f)
{
    Facts g = f;
    g.level = 80;
    return PetFor(g);
}
// the old factory: one pet per spec at every band
Pet OldFactory(Facts const& f)
{
    if (f.tab == Tab::Destruction)
        return Pet::Imp;
    if (f.tab == Tab::Demonology && Has(f, Pet::Felguard))
        return Pet::Felguard;
    if (Has(f, Pet::Felhunter))
        return Pet::Felhunter;
    if (Has(f, Pet::Succubus))
        return Pet::Succubus;
    return Has(f, Pet::Voidwalker) ? Pet::Voidwalker : Pet::Imp;
}
Pet DemoSoloNoFelguard(Facts const& f)
{
    if (f.tab == Tab::Demonology && !f.grouped && f.handSet == Pet::None)
        return Has(f, Pet::Voidwalker) ? Pet::Voidwalker : Pet::Imp;
    return PetFor(f);
}
Pet DemoGroupNoFelhunter(Facts const& f)
{
    if (f.tab == Tab::Demonology && f.grouped && f.handSet == Pet::None && !Has(f, Pet::Felguard))
        return Pet::Imp;
    return PetFor(f);
}

Pet SummonNoImpFallback(Pet wanted, Pet out, bool any, bool summonable, bool)
{
    return SummonFor(wanted, out, any, summonable, false);
}
Pet SummonOverPetOut(Pet wanted, Pet out, bool, bool summonable, bool imp)
{
    return SummonFor(wanted, out, false, summonable, imp);
}
Pet SummonIgnoresShard(Pet wanted, Pet out, bool any, bool, bool imp) { return SummonFor(wanted, out, any, true, imp); }
}  // namespace

int main()
{
    // the rule itself
    static_assert(PetFor(Facts{}) == Pet::None, "a bot that knows no summon wants none");
    FailedPetCases(&PetFor, true);
    FailedSummonCases(&SummonFor, true);

    // every mutant fails at least one case
    struct PetMutant
    {
        char const* name;
        PetRule rule;
    };
    for (PetMutant const& m : {PetMutant{"hand-set ignored", &NoHandSet}, PetMutant{"group ignored", &NoGroup},
                               PetMutant{"always grouped", &AlwaysGrouped}, PetMutant{"no level gate", &NoLevelGate},
                               PetMutant{"the old factory", &OldFactory},
                               PetMutant{"demonology solo without the felguard", &DemoSoloNoFelguard},
                               PetMutant{"demonology grouped without the felhunter", &DemoGroupNoFelhunter}})
        Check(FailedPetCases(m.rule, false) > 0, std::string("mutant caught: ") + m.name);
    struct SummonMutant
    {
        char const* name;
        SummonRule rule;
    };
    for (SummonMutant const& m : {SummonMutant{"no imp without a shard", &SummonNoImpFallback},
                                  SummonMutant{"the pet out replaced by the imp", &SummonOverPetOut},
                                  SummonMutant{"the shard not asked", &SummonIgnoresShard}})
        Check(FailedSummonCases(m.rule, false) > 0, std::string("mutant caught: ") + m.name);

    std::cout << "warlock-pet-rule: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
