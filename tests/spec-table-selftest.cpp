/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the spec table's pure part (combat-foundation CF6; src/Bot/Engine/Table/SpecTable.h): the
// invariant first (persistent pushes only give today's baskets and relevances, tick after tick); a table yields its
// nodes in order at the relevances of its bands; bands map from kinds; no two rows of a band share a relevance; a
// row with an unknown spell, an unmet requirement or an option that is off is not live, in the rule's order; the
// merge and end-of-tick rules of fresh pushes; two rows on one interval trigger; the static checks; executed
// relevances back to rows; the startup row checks on fake resolvers; CFK2's additions (INTERFACE §15.11): the Form
// band and wait with the queue's count of actions pushed again, the Opener rule, a row whose action is no spell, and
// the role nodes another role or an option adds; CF9f's Builder and Recover rules (I-C2, I-C3) and, over the 34 real
// class tables (compiled with tests/stubs/table's Strategy.h), every Builder of a resource has a Spender of it;
// CF14d3's yield gate of the Heal rows (CF.153); KC5a-8's relieve use of Control (KC.23, src/Ai/Base/Table/
// RelieveRowRules.h) with its mutant.
// Build (Git Bash, module root; the class table folders too, as tests/selftests.json lists them):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Bot/Engine/Table /I tests/stubs/table /I src/Ai/Class/<Class>/Table ...
//   tests/spec-table-selftest.cpp

#define SPEC_TABLE_MUTANTS
#define RELIEVE_ROW_MUTANTS
#define ROGUE_SAP_MUTANTS
#define RESOLVE_RULES_MUTANTS

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "ArmsTable.h"
#include "BeastMasteryTable.h"
#include "DeathKnightBloodTable.h"
#include "DeathKnightFrostTable.h"
#include "DeathKnightUnholyTable.h"
#include "DefensiveRules.h"
#include "DiscTable.h"
#include "DruidBalanceTable.h"
#include "DruidBearTable.h"
#include "DruidCatTable.h"
#include "DruidRestoTable.h"
#include "ElementalTable.h"
#include "EnhancementTable.h"
#include "ExclusiveRowRules.h"
#include "FuryTable.h"
#include "HolyDpsTable.h"
#include "HolyHealTable.h"
#include "HolyTable.h"
#include "MageArcaneTable.h"
#include "MageFireTable.h"
#include "MageFrostTable.h"
#include "MageFrostfireTable.h"
#include "MarksmanshipTable.h"
#include "OffhealTable.h"
#include "PaladinProtectionTable.h"
#include "PriestManaLine.h"
#include "ProtectionTable.h"
#include "RelieveRowRules.h"
#include "ResolveRules.h"
#include "RestoTable.h"
#include "RetributionTable.h"
#include "RogueAssassinationTable.h"
#include "RogueCombatTable.h"
#include "RogueSapRules.h"
#include "RogueSubtletyTable.h"
#include "ShadowTable.h"
#include "SpecTable.h"
#include "SurvivalTable.h"
#include "ThreatRules.h"
#include "TotemRecallRules.h"
#include "WarlockAfflictionTable.h"
#include "WarlockDemonologyTable.h"
#include "WarlockDestructionTable.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool pass, std::string const& name)
{
    std::printf("%s %s\n", pass ? "PASS" : "FAIL", name.c_str());
    (pass ? passed : failed)++;
}

// A queue of baskets by action name, as Queue does it: the new rule and today's (updateExistingBasket: the higher
// relevance wins; nothing at the end of a tick)
struct ModelQueue
{
    std::vector<std::pair<std::string, spec::BasketRelevance>> baskets;
    std::vector<bool> again;  // per basket: pushed again after its prerequisites (the basket's flag)
    spec::AgainCount count;   // as Queue keeps it

    // again: an "again" push (Engine::PushAgain); merged into an existing basket it keeps that basket's flag
    void Push(std::string const& name, float relevance, bool fresh, bool pushedAgain = false)
    {
        for (auto& basket : baskets)
        {
            if (basket.first == name)
            {
                spec::Merge(basket.second, spec::PushOf(relevance, fresh));
                return;
            }
        }
        baskets.emplace_back(name, spec::PushOf(relevance, fresh));
        again.push_back(pushedAgain);
        count.Added(pushedAgain);
    }

    void Erase(size_t i)
    {
        count.Removed(again[i]);
        baskets.erase(baskets.begin() + static_cast<std::ptrdiff_t>(i));
        again.erase(again.begin() + static_cast<std::ptrdiff_t>(i));
    }

    // ExpireActionTime passed for the basket
    void Expire(std::string const& name)
    {
        for (size_t i = 0; i < baskets.size(); ++i)
        {
            if (baskets[i].first == name)
            {
                Erase(i);
                return;
            }
        }
    }

    std::string Pop()
    {
        size_t best = baskets.size();
        float max = -1.0f;
        for (size_t i = 0; i < baskets.size(); ++i)
        {
            if (baskets[i].second.relevance > max)
            {
                max = baskets[i].second.relevance;
                best = i;
            }
        }
        if (best == baskets.size())
            return {};
        std::string const name = baskets[best].first;
        Erase(best);
        return name;
    }

    void EndOfTick()
    {
        for (size_t i = 0; i < baskets.size();)
        {
            if (spec::EndOfTick(baskets[i].second))
                ++i;
            else
                Erase(i);
        }
    }

    float RelevanceOf(std::string const& name) const
    {
        for (auto const& basket : baskets)
            if (basket.first == name)
                return basket.second.relevance;
        return -1.0f;
    }
};

struct TodayQueue
{
    std::vector<std::pair<std::string, float>> baskets;

    void Push(std::string const& name, float relevance)
    {
        for (auto& basket : baskets)
        {
            if (basket.first == name)
            {
                if (basket.second < relevance)
                    basket.second = relevance;
                return;
            }
        }
        baskets.emplace_back(name, relevance);
    }

    std::string Pop()
    {
        size_t best = baskets.size();
        float max = -1.0f;
        for (size_t i = 0; i < baskets.size(); ++i)
        {
            if (baskets[i].second > max)
            {
                max = baskets[i].second;
                best = i;
            }
        }
        if (best == baskets.size())
            return {};
        std::string const name = baskets[best].first;
        baskets.erase(baskets.begin() + static_cast<std::ptrdiff_t>(best));
        return name;
    }
};

bool Same(ModelQueue const& model, TodayQueue const& today)
{
    if (model.baskets.size() != today.baskets.size())
        return false;
    for (size_t i = 0; i < model.baskets.size(); ++i)
    {
        if (model.baskets[i].first != today.baskets[i].first ||
            model.baskets[i].second.relevance != today.baskets[i].second ||
            model.baskets[i].second.kept != model.baskets[i].second.relevance)
            return false;
    }
    return true;
}

void TestInvariant()
{
    // Hand-written nodes never push fresh: the queue must behave exactly as today, pushes, pops and tick ends mixed
    std::vector<std::string> const names = {"melee", "shoot", "reach melee", "flee", "lightning bolt", "racial"};
    std::vector<float> const relevances = {5.0f, 10.0f, 10.002f, 10.001f, 20.0f, 21.0f, 30.0f, 90.0f, 10.003f};
    ModelQueue model;
    TodayQueue today;
    uint32_t seed = 12345;
    auto next = [&seed](uint32_t bound)
    {
        seed = seed * 1103515245u + 12345u;
        return (seed >> 16) % bound;
    };

    bool same = true;
    bool popsSame = true;
    for (int tick = 0; tick < 2000 && same && popsSame; ++tick)
    {
        uint32_t const pushes = next(6);
        for (uint32_t i = 0; i < pushes; ++i)
        {
            std::string const& name = names[next(static_cast<uint32_t>(names.size()))];
            float const relevance = relevances[next(static_cast<uint32_t>(relevances.size()))];
            model.Push(name, relevance, false);
            today.Push(name, relevance);
        }
        uint32_t const pops = next(3);
        for (uint32_t i = 0; i < pops; ++i)
            popsSame &= model.Pop() == today.Pop();
        model.EndOfTick();
        same = Same(model, today);
    }
    Check(same && popsSame, "invariant: persistent pushes only give today's baskets, pops and relevances");
}

void TestMergeAndEndOfTick()
{
    spec::BasketRelevance fresh = spec::PushOf(9.94f, true);
    Check(fresh.relevance == 9.94f && fresh.kept == 0.0f, "a fresh push holds its relevance and no kept");
    Check(!spec::EndOfTick(fresh), "a basket of fresh pushes only goes at the tick's end");

    spec::BasketRelevance persistent = spec::PushOf(10.0f, false);
    spec::Merge(persistent, spec::PushOf(8.0f, false));
    Check(persistent.relevance == 10.0f && persistent.kept == 10.0f, "a lower persistent push changes nothing");
    spec::Merge(persistent, spec::PushOf(12.0f, false));
    Check(persistent.relevance == 12.0f && persistent.kept == 12.0f, "a higher persistent push raises both");
    Check(spec::EndOfTick(persistent) && persistent.relevance == 12.0f, "a persistent basket stays at kept");

    spec::BasketRelevance mixed = spec::PushOf(10.0f, false);
    spec::Merge(mixed, spec::PushOf(34.94f, true));
    Check(mixed.relevance == 34.94f && mixed.kept == 10.0f, "a higher fresh push raises the relevance only");
    Check(spec::EndOfTick(mixed) && mixed.relevance == 10.0f && mixed.kept == 10.0f,
          "at the tick's end a mixed basket falls back to kept");

    spec::BasketRelevance freshFirst = spec::PushOf(9.94f, true);
    spec::Merge(freshFirst, spec::PushOf(9.941f, false));
    Check(freshFirst.relevance == 9.941f && freshFirst.kept == 9.941f, "a persistent push into a fresh basket keeps");

    spec::BasketRelevance lowerFresh = spec::PushOf(20.0f, false);
    spec::Merge(lowerFresh, spec::PushOf(9.94f, true));
    Check(lowerFresh.relevance == 20.0f && lowerFresh.kept == 20.0f, "a lower fresh push changes nothing");

    // Two rows of one action (a proc row high, a dump row low) merge at the higher live row's relevance
    ModelQueue queue;
    queue.Push("lava burst", 9.94f, true);
    queue.Push("lava burst", 9.79f, true);
    queue.Push("lightning bolt", 9.74f, true);
    queue.Push("melee", 5.0f, false);
    Check(queue.baskets.size() == 3 && queue.RelevanceOf("lava burst") == 9.94f,
          "two rows of one action share a basket at the higher row's relevance");
    Check(queue.Pop() == "lava burst" && queue.Pop() == "lightning bolt", "rows pop top-down within the tick");
    queue.Push("lava burst", 9.79f, true);
    queue.EndOfTick();
    Check(queue.baskets.size() == 1 && queue.RelevanceOf("melee") == 5.0f,
          "a row not popped leaves nothing behind; a persistent push stays");
    queue.Push("lava burst", 9.79f, true);
    Check(queue.RelevanceOf("lava burst") == 9.79f, "a row live in the next tick comes back at its own relevance");
}

// The example of INTERFACE §2, with a two-row group joined in place
inline constexpr auto SurviveGroup = spec::Rows(spec::Defensive("healing wave", spec::HealthTier::Critical),
                                                spec::Defensive("lesser healing wave", spec::HealthTier::Low));
inline constexpr auto ExampleRows = spec::Rows(
    SurviveGroup, spec::Interrupt("wind shear"), spec::Cooldown("elemental mastery", spec::CooldownUse::Damage),
    spec::Aoe("chain lightning", spec::Centre::Target, 2).Option("aoe"),
    spec::Renewal("flame shock", spec::Subject::TargetMine),
    spec::Spender("lava burst").When(spec::TargetHas("flame shock", spec::Mine)),
    spec::Spender("earth shock").Requires(spec::NotKnows("lava burst")), spec::Spender("lightning bolt"),
    spec::Filler("melee"));
inline constexpr spec::Table ExampleTable{"ele", spec::Role::Ranged, 1u, ExampleRows};

void TestNodes()
{
    std::vector<spec::Node> const nodes = spec::Nodes(ExampleTable.View());
    std::vector<std::pair<std::string, uint32_t>> const expected = {
        {"healing wave", 9499},   {"lesser healing wave", 9494},
        {"wind shear", 4499},     {"elemental mastery", 999},
        {"chain lightning", 994}, {"flame shock", 989},
        {"lava burst", 984},      {"earth shock", 979},
        {"lightning bolt", 974},  {"melee", 599}};
    bool inOrder = nodes.size() == expected.size();
    for (size_t i = 0; inOrder && i < nodes.size(); ++i)
    {
        inOrder = nodes[i].action == expected[i].first && nodes[i].hundredths == expected[i].second &&
                  nodes[i].relevance == static_cast<float>(expected[i].second) / 100.0f &&
                  nodes[i].trigger == "spec row::ele#" + std::to_string(i);
    }
    Check(inOrder, "a table yields one node per row, in order, at its band's relevances (groups joined in place)");
    Check(ExampleRows.Size() == 10 && ExampleRows[1].action == "lesser healing wave", "Rows flattens a row group");
    Check(ExampleRows[6].whenCount == 1 && ExampleRows[6].when[0].owner == spec::Owner::Mine &&
              ExampleRows[7].needCount == 1 && ExampleRows[4].option == "aoe",
          "modifiers set when, requires and option");

    std::string_view strategy;
    size_t index = 0;
    Check(spec::ParseRowQualifier("holy heal#12", strategy, index) && strategy == "holy heal" && index == 12,
          "a row qualifier parses back into strategy and index");
    Check(!spec::ParseRowQualifier("ele", strategy, index) && !spec::ParseRowQualifier("#3", strategy, index) &&
              !spec::ParseRowQualifier("ele#", strategy, index) && !spec::ParseRowQualifier("ele#3a", strategy, index),
          "a malformed row qualifier is refused");
}

void TestBands()
{
    using spec::Band;
    using spec::Kind;
    std::vector<std::pair<Kind, Band>> const map = {
        {Kind::Defensive, Band::Survive}, {Kind::Dispel, Band::Dispel},    {Kind::Interrupt, Band::Interrupt},
        {Kind::MoveTool, Band::Move},     {Kind::Opener, Band::Move},      {Kind::Heal, Band::Heal},
        {Kind::Form, Band::Move},         {Kind::Renewal, Band::Rotation}, {Kind::Proc, Band::Rotation},
        {Kind::Cooldown, Band::Rotation}, {Kind::Recover, Band::Rotation}, {Kind::Aoe, Band::Rotation},
        {Kind::Control, Band::Rotation},  {Kind::Pet, Band::Rotation},     {Kind::Builder, Band::Rotation},
        {Kind::Spender, Band::Rotation},  {Kind::Filler, Band::Filler},    {Kind::Taunt, Band::Interrupt},
        {Kind::Shed, Band::Survive},      {Kind::Redirect, Band::Rotation}};
    bool mapped = map.size() == spec::KIND_COUNT;
    for (auto const& [kind, band] : map)
        mapped &= spec::BandOf(kind) == band;
    Check(mapped, "every kind maps to its band");

    // first row, last possible row and capacity per band (INTERFACE §5)
    struct Expect
    {
        Band band;
        uint32_t first;
        uint32_t last;
        uint32_t capacity;
    };
    std::vector<Expect> const table = {{Band::Survive, 9499, 9004, 100},   {Band::Dispel, 5499, 5004, 100},
                                       {Band::Interrupt, 4499, 4004, 100}, {Band::Move, 3999, 3504, 100},
                                       {Band::Heal, 3499, 3004, 100},      {Band::Rotation, 999, 604, 80},
                                       {Band::Filler, 599, 504, 20}};
    bool bands = true;
    for (Expect const& expect : table)
    {
        bands &= spec::RowHundredths(expect.band, 0) == expect.first &&
                 spec::BandCapacity(expect.band) == expect.capacity &&
                 spec::RowHundredths(expect.band, expect.capacity - 1) == expect.last;
    }
    Check(bands, "each band's first row, last possible row and capacity are as designed");

    // A band filled to capacity: distinct relevances, all in the band, none a round number, and the engine's
    // follow-up pushes (+0.001 to +0.003) stay below the row above
    bool distinct = true;
    bool roundFree = true;
    for (size_t band = 0; band < spec::BAND_COUNT; ++band)
    {
        Band const b = static_cast<Band>(band);
        std::set<uint32_t> seen;
        for (uint32_t k = 0; k < spec::BandCapacity(b); ++k)
        {
            uint32_t const hundredths = spec::RowHundredths(b, k);
            distinct &= seen.insert(hundredths).second && hundredths > spec::BandInfo(b).floor &&
                        hundredths < spec::BandInfo(b).top;
            roundFree &= hundredths % 5 == 4;
            if (k)
                distinct &= spec::RowRelevance(b, k) + 0.003f < spec::RowRelevance(b, k - 1);
        }
    }
    Check(distinct, "no two rows of a band share a relevance, and every row stays inside its band");
    Check(roundFree, "every row ends in 4 or 9 hundredths");
}

void TestLive()
{
    spec::Row const lavaBurst = spec::Spender("lava burst").When(spec::TargetHas("flame shock", spec::Mine));
    int ruleCalls = 0;
    int termCalls = 0;
    auto rule = [&ruleCalls](bool answer)
    {
        return [&ruleCalls, answer]()
        {
            ++ruleCalls;
            return answer;
        };
    };
    auto terms = [&termCalls](bool answer)
    {
        return [&termCalls, answer](spec::Term const&)
        {
            ++termCalls;
            return answer;
        };
    };

    spec::StandingFacts known;
    known.castsSpell = true;
    Check(spec::IsLive(lavaBurst, spec::StandingOf(known), rule(true), terms(true)),
          "a standing row whose rule and terms hold is live");

    spec::StandingFacts unknown = known;
    unknown.spellKnown = false;
    ruleCalls = termCalls = 0;
    Check(spec::StandingOf(unknown) == spec::Standing::UnknownSpell &&
              !spec::IsLive(lavaBurst, spec::StandingOf(unknown), rule(true), terms(true)) && !ruleCalls && !termCalls,
          "a row with an unknown spell is not live, and its rule is not asked");

    spec::StandingFacts noSpell;
    noSpell.castsSpell = false;
    noSpell.spellKnown = false;
    Check(spec::StandingOf(noSpell) == spec::Standing::Known, "an action that casts no spell needs no known spell");

    spec::StandingFacts unmet = known;
    unmet.requirementsHold = false;
    Check(spec::StandingOf(unmet) == spec::Standing::Requirement &&
              !spec::IsLive(lavaBurst, spec::StandingOf(unmet), rule(true), terms(true)),
          "a row with an unmet requirement is not live");

    spec::StandingFacts optionOff = known;
    optionOff.optionOn = false;
    Check(spec::StandingOf(optionOff) == spec::Standing::OptionOff &&
              !spec::IsLive(lavaBurst, spec::StandingOf(optionOff), rule(true), terms(true)),
          "a row whose option is off is not live");

    spec::StandingFacts noAction = known;
    noAction.actionExists = false;
    Check(spec::StandingOf(noAction) == spec::Standing::NoAction, "a row without its action is not standing");

    ruleCalls = termCalls = 0;
    Check(!spec::IsLive(lavaBurst, spec::Standing::Known, rule(false), terms(true)) && ruleCalls == 1 && !termCalls,
          "the terms are not read when the kind's rule does not hold");
    Check(!spec::IsLive(lavaBurst, spec::Standing::Known, rule(true), terms(false)), "a failed term stops the row");

    spec::Row const fallback = spec::Spender("earth shock").Requires(spec::NotKnows("lava burst"));
    spec::Row const wand = spec::Builder("shoot").Requires(spec::Wields(spec::Gear::Wand), spec::Knows("shoot"));
    auto knowsLavaBurst = [](spec::Requirement const& requirement) { return requirement.spell == "lava burst"; };
    auto wieldsNothing = [](spec::Requirement const& requirement) { return requirement.need != spec::Need::Wields; };
    auto knowsNothing = [](spec::Requirement const&) { return false; };
    auto everything = [](spec::Requirement const&) { return true; };
    Check(!spec::RequirementsHold(fallback, knowsLavaBurst) && spec::RequirementsHold(fallback, knowsNothing),
          "NotKnows holds until the better spell is known");
    Check(!spec::RequirementsHold(wand, wieldsNothing) && spec::RequirementsHold(wand, everything) &&
              !spec::RequirementsHold(wand, knowsNothing),
          "Wields and Knows must all hold");
}

void TestSharedTrigger()
{
    // Two rows name one registered trigger with a 1 s interval: one answer, asked once per interval, seen by both
    spec::SharedAnswer shared;
    int asks = 0;
    bool truth = false;
    auto ask = [&]()
    {
        ++asks;
        return truth;
    };
    bool both = true;
    uint32_t const interval = 1000;
    for (uint32_t now = 1000; now <= 5000; now += 100)
    {
        truth = (now / interval) % 2 == 1;
        bool const first = shared.Read(now, interval, ask);
        bool const second = shared.Read(now, interval, ask);
        both &= first == second && first == truth;
    }
    Check(both, "two rows on one interval trigger both see each new answer");
    Check(asks == 5, "the shared trigger is asked once per interval, not once per row");

    spec::SharedAnswer everyTick;
    asks = 0;
    truth = true;
    everyTick.Read(100, 0, ask);
    everyTick.Read(100, 0, ask);
    everyTick.Read(117, 0, ask);
    Check(asks == 2, "an interval of 0 asks once per tick");
}

// Each static fault through the fault function
inline constexpr auto BadOrder =
    spec::Rows(spec::Spender("lightning bolt"), spec::Interrupt("wind shear"), spec::Filler("melee"));
inline constexpr auto NoFiller = spec::Rows(spec::Spender("lightning bolt"));
inline constexpr auto ConditionalFiller = spec::Rows(spec::Filler("shoot").Requires(spec::Wields(spec::Gear::Wand)));
inline constexpr auto WhenFiller = spec::Rows(spec::Filler("melee").When(spec::Solo()));
inline constexpr auto OptionFiller = spec::Rows(spec::Filler("melee").Option("aoe"));
inline constexpr auto ReservedKind = spec::Rows(spec::Pet("set pet stance"), spec::Filler("melee"));
// CF.162: a Control row without Instead holds (its owned rule); one with Instead keeps that reason's trigger
inline constexpr auto HoldRow = spec::Rows(spec::Control("polymorph"), spec::Filler("melee"));
inline constexpr auto ControlWithInstead =
    spec::Rows(spec::Control("hamstring").Instead("fleeing in reach"), spec::Filler("melee"));
// CFK2: Form rows head the Move band; an Opener row has a rule; a row whose action is no spell passes
inline constexpr auto FormHeadsMove =
    spec::Rows(spec::Form("battle stance"), spec::Form("berserker stance"),
               spec::MoveTool("charge", spec::Purpose::Close), spec::Spender("victory rush"), spec::Filler("melee"));
inline constexpr auto FormAfterMove =
    spec::Rows(spec::MoveTool("charge", spec::Purpose::Close), spec::Form("battle stance"), spec::Filler("melee"));
inline constexpr auto FormAfterOpener =
    spec::Rows(spec::Opener("garrote"), spec::Form("stealth").Instead("no stealth"), spec::Filler("melee"));
inline constexpr auto FormInRotation =
    spec::Rows(spec::Spender("victory rush"), spec::Form("battle stance"), spec::Filler("melee"));
inline constexpr auto OpenerAlone =
    spec::Rows(spec::Opener("garrote").When(spec::PowerAtLeast(60)), spec::Filler("melee"));
inline constexpr auto Unstealth = spec::Rows(spec::Filler("unstealth").Instead("unstealth"), spec::Filler("melee"));
inline constexpr auto ReservedSubject =
    spec::Rows(spec::Renewal("searing totem", spec::Subject::Totem), spec::Filler("melee"));
inline constexpr auto ReservedWithInstead =
    spec::Rows(spec::Renewal("searing totem", spec::Subject::Totem).Instead("searing totem"), spec::Filler("melee"));
inline constexpr auto ProcNoEffect =
    spec::Rows(spec::Proc("lava burst", "", spec::Subject::Target), spec::Filler("melee"));
inline constexpr auto AoeOne = spec::Rows(spec::Aoe("chain lightning", spec::Centre::Target, 1), spec::Filler("melee"));
inline constexpr auto AoeFive =
    spec::Rows(spec::Aoe("chain lightning", spec::Centre::Target, 5), spec::Filler("melee"));
// CF.191: a Free row names what it frees, unless an Instead trigger decides it
inline constexpr auto FreeNoMask =
    spec::Rows(spec::MoveTool("escape artist", spec::Purpose::Free), spec::Filler("melee"));
inline constexpr auto FreeMask =
    spec::Rows(spec::MoveTool("escape artist", spec::Purpose::Free).Frees(spec::MechanicMask(spec::Mechanic::Root)),
               spec::Filler("melee"));
inline constexpr auto FreeInstead =
    spec::Rows(spec::MoveTool("escape artist", spec::Purpose::Free).Instead("x"), spec::Filler("melee"));
inline constexpr auto TooManyWhen =
    spec::Rows(spec::Spender("x").When(spec::Solo(), spec::Solo(), spec::Solo(), spec::Solo(), spec::Solo()),
               spec::Filler("melee"));
inline constexpr auto TooManyNeeds = spec::Rows(
    spec::Spender("x").Requires(spec::Knows("a"), spec::Knows("b")).Requires(spec::Knows("c")), spec::Filler("melee"));
// CFK3: a Taunt row shares the Interrupt band in either order, and stands above the Move band
inline constexpr auto TauntThenInterrupt =
    spec::Rows(spec::Taunt("taunt"), spec::Interrupt("shield bash"), spec::Filler("melee"));
inline constexpr auto InterruptThenTaunt =
    spec::Rows(spec::Interrupt("shield bash"), spec::Taunt("taunt"), spec::Filler("melee"));
inline constexpr auto TauntAfterMove =
    spec::Rows(spec::MoveTool("charge", spec::Purpose::Close), spec::Taunt("taunt"), spec::Filler("melee"));
inline constexpr auto RageRecover = spec::Rows(spec::Recover("bloodrage"), spec::Filler("melee"));
inline constexpr auto RageNamed = spec::Rows(spec::Recover("bloodrage", spec::Resource::Rage), spec::Filler("melee"));
inline constexpr auto ManaNamed = spec::Rows(spec::Recover("evocation", spec::Resource::Mana), spec::Filler("melee"));
constexpr spec::Row TierAndResourceRow()
{
    spec::Row row = spec::Recover("evocation", spec::ManaTier::Low);
    row.resource = spec::Resource::Rage;
    return row;
}
inline constexpr auto TierAndResource = spec::Rows(TierAndResourceRow(), spec::Filler("melee"));
inline constexpr auto EmptyAura = spec::Rows(spec::Spender("x").When(spec::Has("")), spec::Filler("melee"));

template <size_t N>
constexpr auto FullFillerBand()
{
    spec::RowList<N> list{};
    for (size_t i = 0; i < N; ++i)
        list.rows[i] = spec::Filler("melee");
    return list;
}

static_assert(spec::Check(ExampleRows) == spec::Fault::None);
static_assert(spec::Check(spec::RowList<0>{}) == spec::Fault::Empty);
static_assert(spec::Check(BadOrder) == spec::Fault::BandOrder);
static_assert(spec::Check(NoFiller) == spec::Fault::NoFinalFiller);
static_assert(spec::Check(ConditionalFiller) == spec::Fault::FinalFillerConditional);
static_assert(spec::Check(WhenFiller) == spec::Fault::FinalFillerConditional);
static_assert(spec::Check(OptionFiller) == spec::Fault::FinalFillerConditional);
static_assert(spec::Check(ReservedKind) == spec::Fault::PetWithoutUse);
static_assert(spec::Check(HoldRow) == spec::Fault::None);
static_assert(spec::Check(ControlWithInstead) == spec::Fault::None);
static_assert(spec::Check(FormHeadsMove) == spec::Fault::None);
static_assert(spec::Check(FormAfterMove) == spec::Fault::BandOrder);
static_assert(spec::Check(FormAfterOpener) == spec::Fault::BandOrder);
static_assert(spec::Check(FormInRotation) == spec::Fault::BandOrder);
static_assert(spec::Check(OpenerAlone) == spec::Fault::None);
static_assert(spec::Check(Unstealth) == spec::Fault::None);
static_assert(spec::CheckExtra(spec::Also(spec::SecondRole(spec::Role::Healer))) == spec::Fault::None);
static_assert(spec::CheckExtra(spec::Also(spec::OptionRole(spec::Role::Ranged, "x"))) ==
              spec::Fault::ExtraRoleWithoutNode);
static_assert(spec::CheckExtra(spec::Also(spec::SecondRole(spec::Role::Tank))) == spec::Fault::None);
static_assert(spec::CheckExtra(spec::Also(spec::StateRole(spec::Role::Melee, "immolation aura active"))) ==
              spec::Fault::None);
static_assert(spec::CheckExtra(spec::Also(spec::StateRole(spec::Role::Melee, {}))) == spec::Fault::StateWithoutTrigger);
static_assert(spec::CheckExtra(spec::Also(spec::StateRole(spec::Role::Ranged, "x"))) ==
              spec::Fault::ExtraRoleWithoutNode);
static_assert(spec::Check(TauntThenInterrupt) == spec::Fault::None);
static_assert(spec::Check(InterruptThenTaunt) == spec::Fault::None);
static_assert(spec::Check(TauntAfterMove) == spec::Fault::BandOrder);
static_assert(spec::Check(ReservedSubject) == spec::Fault::ReservedWithoutInstead);
static_assert(spec::Check(ReservedWithInstead) == spec::Fault::None);
static_assert(spec::Check(ProcNoEffect) == spec::Fault::ProcWithoutEffect);
static_assert(spec::Check(AoeOne) == spec::Fault::AoeCount);
static_assert(spec::Check(AoeFive) == spec::Fault::AoeCount);
static_assert(spec::Check(FreeNoMask) == spec::Fault::FreeWithoutMask);
static_assert(spec::Check(FreeMask) == spec::Fault::None);
static_assert(spec::Check(FreeInstead) == spec::Fault::None);
static_assert(spec::MechanicMask(spec::Mechanic::Root, spec::Mechanic::Snare) == ((1ULL << 7) | (1ULL << 11)));
static_assert(spec::Check(TooManyWhen) == spec::Fault::TooManyTerms);
static_assert(spec::Check(TooManyNeeds) == spec::Fault::TooManyTerms);
static_assert(spec::Check(RageRecover) == spec::Fault::MissingInput);
static_assert(spec::Check(RageNamed) == spec::Fault::None);
static_assert(spec::Check(ManaNamed) == spec::Fault::MissingInput);
static_assert(spec::Check(TierAndResource) == spec::Fault::MissingInput);
static_assert(spec::Check(EmptyAura) == spec::Fault::EmptyName);
static_assert(spec::Check(FullFillerBand<20>()) == spec::Fault::None);
static_assert(spec::Check(FullFillerBand<21>()) == spec::Fault::OverCapacity);

void TestStaticChecks()
{
    // The static_asserts above are the proof; this records that they compiled
    Check(true, "the static checks refuse band order, final filler, capacity, reserved, proc, aoe and term faults");
    Check(true,
          "a Recover row names a mana tier or another resource, never both or neither, or carries Instead "
          "(CF9f)");
    Check(true,
          "Form rows head the Move band: a Form row after a Move tool or an Opener, or in the Rotation band, is a "
          "band-order fault; an Opener row and a non-spell Filler with Instead pass; an extra role without a "
          "reach node is refused");
    Check(ExampleTable.View().count == 10 && ExampleTable.View().name == "ele" &&
              ExampleTable.View().role == spec::Role::Ranged,
          "a valid table compiles and gives its view");
}

// CFK2 (INTERFACE §15.11 item 1): a Form row heads the Move band, above every other Move row and the melee role's
// reach node (ACTION_HIGH + 1 = 21); with Fury's layout the stances take 39.99 and 39.94 and the tools follow
void TestFormBand()
{
    constexpr float REACH_MELEE = 21.0f;
    std::vector<spec::Node> const nodes =
        spec::Nodes(spec::TableView{"fury", spec::Role::Melee, 1u, FormHeadsMove.rows.data(), 5});
    Check(nodes[0].hundredths == 3999 && nodes[1].hundredths == 3994 && nodes[2].hundredths == 3989 &&
              nodes[3].hundredths == 999 && nodes[4].hundredths == 599,
          "Form rows take the head of the Move band, the Move tool and the rotation follow");
    bool above = true;
    for (uint32_t k = 0; k < spec::BandCapacity(spec::Band::Move); ++k)
        above &= spec::RowRelevance(spec::Band::Move, k) > REACH_MELEE;
    Check(above && nodes[0].relevance > nodes[2].relevance, "every Move row lies above the melee reach node (21)");
}

// CFK2 item 1: the Form rule is the form missing and no action pushed again waiting, for each of the four
// combinations, Instead or not; the gate asks the queue every call
void TestFormWait()
{
    spec::Row const form = spec::Form("battle stance");
    spec::Row const formInstead = spec::Form("stealth").Instead("no stealth");
    auto const due = [](spec::Row const& row, bool formMissing, bool againQueued)
    { return spec::GateOpen(spec::GateOf(row), againQueued, false) && formMissing; };
    Check(due(form, true, false) && !due(form, true, true) && !due(form, false, false) && !due(form, false, true),
          "a Form row is due only while the form is missing and no action pushed again is queued");
    Check(spec::GateOf(formInstead) == spec::Gate::NoAgainQueued && !due(formInstead, true, true) &&
              due(formInstead, true, false),
          "a Form row with Instead waits too");
    Check(spec::GateOf(spec::Spender("x")) == spec::Gate::None &&
              spec::GateOf(spec::Opener("x").Instead("y")) == spec::Gate::None,
          "rows of other kinds and an Opener with Instead have no gate");
}

// CFK2 item 1: the queue's count. An "again" basket counts once; a push merged into it adds nothing; a push merged
// into a basket that was not pushed again keeps that basket's flag; the pop, the end of a tick and the expiry take it
// back to zero (a count left above zero would hold every Form row for good)
void TestAgainCount()
{
    ModelQueue queue;
    queue.Push("heal", 40.0f, false, true);
    queue.Push("heal", 40.001f, false, true);
    queue.Push("heal", 40.0f, true);
    Check(queue.count.count == 1 && queue.count.Queued(), "an again push counts once, pushes merged into it add none");
    queue.Push("battle stance", 40.002f, false);
    Check(queue.Pop() == "battle stance" && queue.count.count == 1, "popping another action leaves the count");
    Check(queue.Pop() == "heal" && queue.count.count == 0 && !queue.count.Queued(), "its pop takes it back to zero");

    queue.Push("rebirth", 30.0f, false, true);
    queue.EndOfTick();
    Check(queue.count.count == 1, "a persistent again basket outlives the tick and still counts");
    queue.Expire("rebirth");
    Check(queue.count.count == 0 && queue.baskets.empty(), "its expiry takes it back to zero");

    queue.Push("charge", 39.89f, true);
    queue.Push("charge", 39.891f, false, true);
    Check(queue.count.count == 0, "an again push merged into a fresh basket keeps that basket's flag: no count");
    queue.EndOfTick();
    Check(queue.Pop() == "charge" && queue.count.count == 0 && queue.baskets.empty(),
          "that basket stays kept and its pop leaves zero");

    queue.Push("a", 10.0f, true, true);
    queue.EndOfTick();
    Check(queue.count.count == 0 && queue.baskets.empty(),
          "a fresh-only again basket dropped at the tick's end counts "
          "back");
    spec::AgainCount floor;
    floor.Removed(true);
    floor.Removed(false);
    Check(floor.count == 0, "the count never falls below zero");
}

// CF.162: Control is no reserved kind; a row without Instead takes the hold (KindRule::Make's owned trigger on the
// row's spell), a row with Instead keeps its own reason
void TestHoldRow()
{
    spec::Row const hold = spec::Control("polymorph");
    spec::Row const hinder = spec::Control("hamstring").Instead("fleeing in reach");
    Check(!spec::IsReserved(hold) && hold.instead.empty() && spec::CheckRow(hold) == spec::Fault::None,
          "a Control row without Instead is valid and takes the hold's owned rule");
    Check(!spec::IsReserved(hinder) && hinder.instead == "fleeing in reach" &&
              spec::CheckRow(hinder) == spec::Fault::None,
          "a Control row with Instead keeps its trigger");
    Check(!spec::IsReserved(spec::Pet("set pet stance")), "Pet is no longer reserved (KC.19)");
}

// CFK2 item 2: an Opener row without Instead is due only while the bot is stealthed, its When terms after that
void TestOpener()
{
    spec::Row const garrote = spec::Opener("garrote").When(spec::PowerAtLeast(60));
    Check(spec::GateOf(garrote) == spec::Gate::Stealthed && spec::GateOpen(spec::GateOf(garrote), false, true) &&
              !spec::GateOpen(spec::GateOf(garrote), false, false) &&
              !spec::GateOpen(spec::GateOf(garrote), true, false),
          "an Opener row is due only while stealthed");
    Check(!spec::IsReserved(garrote) && spec::CheckRow(garrote) == spec::Fault::None, "an Opener row needs no Instead");
    spec::StandingFacts known;
    known.castsSpell = true;
    bool const stealthed = true;
    Check(
        spec::IsLive(
            garrote, spec::StandingOf(known), [&]() { return spec::GateOpen(spec::GateOf(garrote), false, stealthed); },
            [](spec::Term const&) { return false; }) == false &&
            spec::IsLive(
                garrote, spec::StandingOf(known),
                [&]() { return spec::GateOpen(spec::GateOf(garrote), false, stealthed); },
                [](spec::Term const&) { return true; }),
        "in stealth its When terms decide");
}

// CFK2 item 3: a row whose action is no spell passes the checks and is never skipped as unlearned
void TestNonSpellRow()
{
    spec::Row const unstealth = spec::Filler("unstealth").Instead("unstealth");
    spec::StandingFacts facts;
    facts.castsSpell = false;
    facts.spellKnown = false;
    Check(spec::CheckRow(unstealth) == spec::Fault::None && spec::StandingOf(facts) == spec::Standing::Known,
          "a non-spell row passes CheckRow and stands whatever the bot knows");
    Check(spec::IsLive(
              unstealth, spec::StandingOf(facts), []() { return true; }, [](spec::Term const&) { return true; }) &&
              !spec::IsLive(
                  unstealth, spec::StandingOf(facts), []() { return false; }, [](spec::Term const&) { return true; }),
          "it is live while its Instead trigger fires and only then");
}

// CFK2 item 4: the role nodes a table emits: its own role's, a second role's reach node, an option's reach node
inline constexpr spec::Table OffhealTable{"offheal", spec::Role::Melee, 1u, Unstealth,
                                          spec::Also(spec::SecondRole(spec::Role::Healer))};
inline constexpr spec::Table CatTable{"cat", spec::Role::Melee, 1u, Unstealth,
                                      spec::Also(spec::OptionRole(spec::Role::Healer, "offheal"))};
inline constexpr spec::Table FireTable{"fire", spec::Role::Ranged, 1u, Unstealth,
                                       spec::Also(spec::OptionRole(spec::Role::Melee, "firestarter"))};
inline constexpr spec::Table HealerTwice{"holy", spec::Role::Healer, 1u, Unstealth,
                                         spec::Also(spec::SecondRole(spec::Role::Healer))};
inline constexpr spec::Table TankAlsoMelee{"prot", spec::Role::Tank, 1u, Unstealth,
                                           spec::Also(spec::SecondRole(spec::Role::Melee))};
inline constexpr spec::Table RangedAlsoHealer{"ele", spec::Role::Ranged, 1u, Unstealth,
                                              spec::Also(spec::SecondRole(spec::Role::Healer))};
inline constexpr spec::Table RangedOwnFlee{
    "hunt", spec::Role::Ranged, 1u, Unstealth, {}, "enemy too close for auto shot"};
inline constexpr spec::Table RangedAlsoMelee{"fire", spec::Role::Ranged, 1u, Unstealth,
                                             spec::Also(spec::SecondRole(spec::Role::Melee))};

inline constexpr spec::Table RangedTrapWeave{
    "hunt2", spec::Role::Ranged, 1u, Unstealth,
    spec::Also(spec::OptionRole(spec::Role::Melee, "trap weave", "immolation trap no cd"))};
inline constexpr spec::Table MeleeTrapWeave{
    "surv", spec::Role::Melee, 1u, Unstealth,
    spec::Also(spec::OptionRole(spec::Role::Melee, "trap weave", "immolation trap no cd"))};
inline constexpr spec::Table BadTriggers{
    "bad",
    spec::Role::Ranged,
    1u,
    Unstealth,
    spec::Also(spec::OptionRole(spec::Role::Melee, "offheal", "no such role trigger")),
    "no such flee trigger"};
inline constexpr spec::Table RangedMetaState{"demo", spec::Role::Ranged, 1u, Unstealth,
                                             spec::Also(spec::StateRole(spec::Role::Melee, "immolation aura active"))};
inline constexpr spec::Table MeleeMetaState{"demo2", spec::Role::Melee, 1u, Unstealth,
                                            spec::Also(spec::StateRole(spec::Role::Melee, "immolation aura active"))};

// CF.119/CF.120: every extra role's node (second role, option, state) is marked extra and goes through "spec role",
// whose grant the engine ends with the node; a table's own nodes are not
bool ExtraNodesMarked()
{
    std::vector<spec::RoleNodeEntry> const meta = spec::RoleNodes(RangedMetaState.View());
    std::vector<spec::RoleNodeEntry> const cat = spec::RoleNodes(CatTable.View());
    std::vector<spec::RoleNodeEntry> const offheal = spec::RoleNodes(OffhealTable.View());
    std::vector<spec::RoleNodeEntry> const melee = spec::RoleNodes(MeleeMetaState.View());
    return meta.size() == 2 && !meta[0].extra && meta[1].extra && cat.size() == 2 && !cat[0].extra && cat[1].extra &&
           offheal.size() == 2 && !offheal[0].extra && offheal[1].extra && melee.size() == 1 && !melee[0].extra;
}

std::string RoleNodeText(spec::TableView const& table)
{
    static char const* const words[] = {"reach melee", "reach heal", "flee"};
    std::string text;
    for (spec::RoleNodeEntry const& entry : spec::RoleNodes(table))
    {
        text += text.empty() ? "" : ",";
        text += words[static_cast<size_t>(entry.node)];
        if (!entry.option.empty())
            text += "@" + std::string(entry.option);
    }
    return text;
}

void TestRoleNodes()
{
    Check(RoleNodeText(spec::TableView{"m", spec::Role::Melee}) == "reach melee" &&
              RoleNodeText(spec::TableView{"h", spec::Role::Healer}) == "reach heal,flee" &&
              RoleNodeText(spec::TableView{"r", spec::Role::Ranged}) == "flee" &&
              RoleNodeText(spec::TableView{"t", spec::Role::Tank}) == "reach melee",
          "a table without extra roles emits its own role's nodes; a tank's is the melee's");
    Check(RoleNodeText(OffhealTable.View()) == "reach melee,reach heal",
          "the offheal table emits the melee's node and the healer's reach node");
    Check(RoleNodeText(CatTable.View()) == "reach melee,reach heal@offheal" &&
              RoleNodeText(FireTable.View()) == "flee,reach melee@firestarter",
          "an option's reach node carries the option");
    Check(RoleNodeText(HealerTwice.View()) == "reach heal,flee",
          "an extra role the table's own role gives adds nothing");
    Check(RoleNodeText(TankAlsoMelee.View()) == "reach melee",
          "a tank table with the melee as second role emits its node once");
    Check(RoleNodeText(RangedAlsoHealer.View()) == "flee,reach heal" &&
              RoleNodeText(RangedAlsoMelee.View()) == "flee,reach melee",
          "a ranged table with a second role emits the flee once and that role's reach node");
    Check(RoleNodeText(RangedOwnFlee.View()) == "flee" &&
              RangedOwnFlee.View().fleeTrigger == "enemy too close for auto shot" &&
              RangedAlsoMelee.View().fleeTrigger.empty() && FireTable.View().fleeTrigger.empty(),
          "a table carries its own flee trigger into the view; without it the field is empty (the role's)");
    std::vector<spec::RoleNodeEntry> const weave = spec::RoleNodes(RangedTrapWeave.View());
    Check(weave.size() == 2 && weave[1].option == "trap weave" && weave[1].trigger == "immolation trap no cd" &&
              weave[0].trigger.empty() && spec::RoleNodes(FireTable.View())[1].trigger.empty(),
          "an option role carries its own trigger into the node entry; without one it is empty (the role's)");
    Check(RoleNodeText(MeleeTrapWeave.View()) == "reach melee",
          "a melee table with a melee option role still has one reach node");
    std::vector<spec::RoleNodeEntry> const cat = spec::RoleNodes(CatTable.View());
    Check(spec::RoleNodeDue(cat[0], false) && spec::RoleNodeDue(cat[1], true) && !spec::RoleNodeDue(cat[1], false),
          "an option's node is due only while the option is on");
    std::vector<spec::RoleNodeEntry> const meta = spec::RoleNodes(RangedMetaState.View());
    Check(RoleNodeText(RangedMetaState.View()) == "flee,reach melee" && meta.size() == 2 && meta[1].option.empty() &&
              meta[1].trigger == "immolation aura active" && spec::RoleNodeDue(meta[1], false),
          "a ranged table's state emits flee then reach melee with no option, its own trigger, due by it alone");
    Check(RoleNodeText(MeleeMetaState.View()) == "reach melee",
          "a melee table's melee state merges into its own reach node as an option role does");
    Check(ExtraNodesMarked(), "option, second-role and state nodes are extra, a table's own nodes are not");
    spec::mutant = spec::Mutant::ExtraNodeDirect;
    bool const directCaught = !ExtraNodesMarked();
    spec::mutant = spec::Mutant::None;
    Check(directCaught, "mutant ExtraNodeDirect (a state's node not marked extra) is caught");

    spec::RowResolvers resolve;
    resolve.hasTrigger = [](std::string_view) { return true; };
    resolve.hasStrategy = [](std::string_view name) { return name == "offheal"; };
    resolve.spell = [](std::string_view) { return spec::SpellName::Active; };
    resolve.actionSpell = [](std::string_view) { return std::string(); };
    resolve.inSiblingGroup = [](std::string_view) { return true; };
    resolve.lifeKept = [](std::string_view) { return true; };
    std::vector<spec::RowFinding> const catFound = spec::RowChecks(CatTable.View(), resolve);
    std::vector<spec::RowFinding> const fireFound = spec::RowChecks(FireTable.View(), resolve);
    Check(catFound.empty() && fireFound.size() == 1 && fireFound[0].kind == "row-option" &&
              fireFound[0].name == "firestarter",
          "row checks list an extra role's unknown option");
    spec::RowResolvers noTriggers = resolve;
    noTriggers.hasTrigger = [](std::string_view) { return false; };
    std::vector<spec::RowFinding> const badFound = spec::RowChecks(BadTriggers.View(), noTriggers);
    size_t triggerFindings = 0;
    for (spec::RowFinding const& finding : badFound)
        triggerFindings += finding.kind == "row-trigger" &&
                           (finding.name == "no such role trigger" || finding.name == "no such flee trigger");
    Check(triggerFindings == 2,
          "row checks list an extra role's and a table's flee trigger that no trigger is registered for");
}

// The row travels with the queued action: it is the row of the push that gave the relevance
void TestRowWithPush()
{
    spec::BasketRelevance basket = spec::PushOf(9.84f, true, 6);
    spec::Merge(basket, spec::PushOf(9.83f, true, 7));
    Check(basket.row == 6, "a lower push of the same action leaves the row");
    spec::Merge(basket, spec::PushOf(9.85f, true, 3));
    Check(basket.row == 3, "a push that raises the relevance brings its row");
    basket = spec::PushOf(9.841f, false, 6);
    spec::Merge(basket, spec::PushOf(9.9f, true, 2));
    Check(basket.row == 2 && spec::EndOfTick(basket) && basket.row == 6,
          "the tick's end brings back the row of the kept relevance");
}

// The startup row checks on fake resolvers
inline constexpr auto CheckedRows =
    spec::Rows(spec::Interrupt("wind shear").Instead("no such trigger"),
               spec::Proc("lava burst", "lava flows", spec::Subject::Target)
                   .When(spec::Trigger("known trigger"), spec::Has("no such aura")),
               spec::Spender("earth shock").Requires(spec::Knows("passive talent")).Option("no such option"),
               spec::Spender("lightning bolt").Option("aoe"), spec::Filler("melee"));
inline constexpr spec::Table CheckedTable{"ele", spec::Role::Ranged, 1u, CheckedRows};

// Target renewals and the life time their actions keep (CF.18)
inline constexpr auto LifeRows =
    spec::Rows(spec::Renewal("flame shock", spec::Subject::TargetMine), spec::Renewal("rend", spec::Subject::Target),
               spec::Renewal("searing totem", spec::Subject::Totem).Instead("known trigger"),
               spec::Renewal("serpent sting", spec::Subject::Target).Instead("known trigger"),
               spec::Renewal("water shield", spec::Subject::Self), spec::Filler("melee"));
inline constexpr spec::Table LifeTable{"life", spec::Role::Ranged, 1u, LifeRows};

void TestRowChecks()
{
    std::set<std::string> const triggers = {"known trigger"};
    std::set<std::string> const strategies = {"aoe"};
    std::set<std::string> const active = {"wind shear", "lava burst", "earth shock", "lightning bolt"};
    std::set<std::string> const passive = {"passive talent", "lava flows"};
    spec::RowResolvers resolve;
    resolve.hasTrigger = [&](std::string_view name) { return triggers.count(std::string(name)) > 0; };
    resolve.hasStrategy = [&](std::string_view name) { return strategies.count(std::string(name)) > 0; };
    resolve.spell = [&](std::string_view name)
    {
        std::string const key(name);
        return active.count(key) ? spec::SpellName::Active
                                 : (passive.count(key) ? spec::SpellName::Passive : spec::SpellName::Unknown);
    };
    resolve.actionSpell = [](std::string_view action)
    {
        return action == "melee" ? std::string() : (action == "lightning bolt" ? "lightnin bolt" : std::string(action));
    };
    resolve.inSiblingGroup = [](std::string_view) { return true; };
    resolve.lifeKept = [](std::string_view) { return true; };

    std::vector<std::string> found;
    for (spec::RowFinding const& finding : spec::RowChecks(CheckedTable.View(), resolve))
        found.push_back(std::string(finding.kind) + ":" + finding.name);
    std::vector<std::string> const expected = {"row-trigger:no such trigger", "row-spell:no such aura",
                                               "row-option:no such option", "row-spell:passive talent",
                                               "row-spell:lightnin bolt"};
    Check(found == expected,
          "row checks list an unknown Instead trigger, option, aura and action spell, and a passive Knows name");

    resolve.inSiblingGroup = [](std::string_view) { return false; };
    resolve.handWritten = {989, 1000};  // lightning bolt's row and a round hand-written number
    found.clear();
    for (spec::RowFinding const& finding : spec::RowChecks(CheckedTable.View(), resolve))
        if (finding.kind == "row-group" || finding.kind == "row-clash")
            found.push_back(std::string(finding.kind) + ":" + finding.name);
    Check(found == std::vector<std::string>{"row-group:ele", "row-clash:ele#3"},
          "row checks list a table outside a sibling group and a hand-written node on a row's relevance");

    resolve.inSiblingGroup = [](std::string_view) { return true; };
    resolve.handWritten = {};
    resolve.lifeKept = [](std::string_view action) { return action == "flame shock"; };
    found.clear();
    for (spec::RowFinding const& finding : spec::RowChecks(LifeTable.View(), resolve))
        if (finding.kind == "row-life")
            found.push_back(std::string(finding.kind) + ":" + finding.name);
    Check(found == std::vector<std::string>{"row-life:life#1"},
          "a target renewal whose action keeps no life time is listed; one that keeps it, an Instead row and a self "
          "renewal are not");
}

// KC5a-1 (INTERFACE section 16): the header forms, the Pet fault and the row-life damage clause, each with its mutant
void TestKc5a1()
{
    spec::Row const summon = spec::Pet("summon imp", spec::PetUse::Summon);
    spec::Row const order = spec::Pet("set pet stance", spec::PetUse::Order);
    spec::Row const bare = spec::Pet("set pet stance");
    spec::Row const old = spec::Pet("set pet stance").Instead("has pet");
    Check(summon.petUse == spec::PetUse::Summon && order.petUse == spec::PetUse::Order &&
              bare.petUse == spec::PetUse::None,
          "a Pet row carries its use");
    Check(spec::CheckRow(summon) == spec::Fault::None && spec::CheckRow(order) == spec::Fault::None &&
              spec::CheckRow(old) == spec::Fault::None && !spec::IsReserved(summon),
          "a Pet row with a use, or with Instead, is valid and Pet is not reserved");
    Check(spec::CheckRow(bare) == spec::Fault::PetWithoutUse,
          "a Pet row with neither a use nor Instead is PetWithoutUse");
    spec::mutant = spec::Mutant::PetStillReserved;
    bool const reservedCaught = spec::CheckRow(summon) == spec::Fault::ReservedWithoutInstead;
    spec::mutant = spec::Mutant::PetFaultDropped;
    bool const faultCaught = spec::CheckRow(bare) == spec::Fault::None;
    spec::mutant = spec::Mutant::None;
    Check(reservedCaught, "mutant PetStillReserved (Pet reserved again) is caught");
    Check(faultCaught, "mutant PetFaultDropped (a bare Pet row passes) is caught");

    Check(spec::IsReserved(spec::Renewal("searing totem", spec::Subject::Totem)) &&
              !spec::IsReserved(spec::Renewal("mend pet", spec::Subject::Pet)) &&
              !spec::IsReserved(spec::Renewal("beacon of light", spec::Subject::Tank)),
          "Subject Totem stays reserved; Pet and Tank are not");
    Check(spec::Heal("mend pet", spec::HealthTier::Medium, spec::HealScope::Pet).scope == spec::HealScope::Pet &&
              spec::Heal("hand of protection", spec::HealthTier::Critical, spec::HealScope::Protect).scope ==
                  spec::HealScope::Protect,
          "Heal takes the Pet and Protect scopes");
    Check(spec::Control("polymorph").controlUse == spec::ControlUse::Cc &&
              spec::Control("hand of freedom", spec::ControlUse::Relieve).controlUse == spec::ControlUse::Relieve,
          "Control defaults to Cc and takes Relieve");
    spec::Row const ward = spec::Renewal("fire ward", spec::Subject::Self).When(spec::CastAtMe());
    Check(ward.whenCount == 1 && ward.when[0].atom == spec::Atom::CastAtMe && spec::CheckRow(ward) == spec::Fault::None,
          "the CastAtMe atom is a nameless term of a valid row");
    Check(static_cast<uint32_t>(spec::DispelType::Enrage) == 9 &&
              spec::CheckRow(spec::Dispel("tranquilizing shot", spec::DispelOn::Enemy, spec::DispelType::Enrage)) ==
                  spec::Fault::None,
          "DispelType::Enrage is the core's 9");

    // KC.30: the damage-on-cast clause
    Check(spec::DealsDamageOnCast({2, 0, 0}) && spec::DealsDamageOnCast({6, 31, 0}) &&
              spec::DealsDamageOnCast({0, 0, 121}) && spec::DealsDamageOnCast({17, 0, 0}) &&
              spec::DealsDamageOnCast({58, 0, 0}),
          "DealsDamageOnCast is true for school, weapon and normalized weapon damage");
    Check(!spec::DealsDamageOnCast({6, 0, 0}) && !spec::DealsDamageOnCast({6, 3, 0}) &&
              !spec::DealsDamageOnCast({0, 0, 0}),
          "DealsDamageOnCast is false for an aura-only spell");
    using Ranks = std::vector<std::array<uint32_t, 3>>;
    Ranks const hits = {{6, 0, 0}, {2, 6, 0}};
    Ranks const dot = {{6, 0, 0}};
    Check(spec::LifeKeptBy(true, {}) && spec::LifeKeptBy(false, hits) && !spec::LifeKeptBy(false, dot) &&
              !spec::LifeKeptBy(false, {}),
          "a debuff action keeps the life; a plain action does when a rank deals damage, not for a pure dot");
    spec::RowResolvers resolve;
    resolve.hasTrigger = [](std::string_view) { return true; };
    resolve.hasStrategy = [](std::string_view) { return true; };
    resolve.spell = [](std::string_view) { return spec::SpellName::Active; };
    resolve.actionSpell = [](std::string_view) { return std::string(); };
    resolve.inSiblingGroup = [](std::string_view) { return true; };
    // "flame shock" is a plain cast that deals damage, "rend" a plain pure dot
    resolve.lifeKept = [&](std::string_view action)
    { return spec::LifeKeptBy(false, action == "flame shock" ? hits : dot); };
    std::vector<std::string> found;
    for (spec::RowFinding const& finding : spec::RowChecks(LifeTable.View(), resolve))
        if (finding.kind == "row-life")
            found.push_back(std::string(finding.name));
    Check(found == std::vector<std::string>{"life#1"},
          "row-life passes a plain cast that deals damage and lists a plain pure dot");
    spec::mutant = spec::Mutant::DamageClauseDropped;
    found.clear();
    for (spec::RowFinding const& finding : spec::RowChecks(LifeTable.View(), resolve))
        if (finding.kind == "row-life")
            found.push_back(std::string(finding.name));
    spec::mutant = spec::Mutant::None;
    Check(found == std::vector<std::string>{"life#0", "life#1"},
          "mutant DamageClauseDropped lists the damaging plain cast too, so the clause is what passes it");
}

// CF9f, I-C2 (INTERFACE §3.1): a Builder is held only while every resource its spell builds is full
// KD12: a row resolves again when the known spells change. The engine-bound Resolve is stood in for by what it takes
// from a spell id, through the pure rules: a big defence, a family, a big cooldown (KC29's successor)
struct ResolvedRow
{
    ResolveRules::Stamp seen;
    bool bigDefence = false;
    bool family = false;
    bool cooldown = false;
    bool kept = false;  // a relieve row's tool, kept for a cast
    int resolves = 0;

    void Ask(std::uint32_t build, std::uint32_t version, bool known)
    {
        auto const standing = [version]() { return version; };
        if (!ResolveRules::Due(seen, build, standing))
            return;

        ++resolves;
        seen = {build, version, true};
        bigDefence = known;
        ExclusiveRowRules::SpellFacts const own{100, 9, ExclusiveRowRules::Scope::PerCaster};
        ExclusiveRowRules::SpellFacts const other = known ? own : ExclusiveRowRules::SpellFacts{};
        family = ExclusiveRowRules::SameFamily(spec::Renewal("curse of agony", spec::Subject::Target), own,
                                               spec::Renewal("curse of the elements", spec::Subject::Target), other);
        cooldown = ResolveRules::KeepsCooldown(known ? 1719u : 0u, [](std::uint32_t) { return true; });
        spec::Row const interrupt = spec::Interrupt("shield bash");
        std::uint32_t const id = known ? 72u : 0u;
        kept = RelieveRowRules::KeptForCasts(&interrupt, 1, id, [id](spec::Row const&) { return id; });
    }
};

void TestResolveAgain()
{
    // Two big defences: one waits while the other runs, a row that is not big does not
    DefensiveRules::Facts hurt;
    hurt.healthPct = 20.0f;
    hurt.linePct = 45.0f;
    hurt.danger = 0.5f;
    auto const running = []() { return true; };

    ResolvedRow row;
    row.Ask(1, 1, false);
    row.Ask(1, 1, false);
    Check(row.resolves == 1, "the same build and standing resolve once");
    Check(DefensiveRules::Due(hurt, row.bigDefence, running) && !row.family && !row.cooldown && !row.kept,
          "an unknown spell reads not big, no family, no cooldown rule, nothing kept");
    row.Ask(1, 2, true);
    Check(row.resolves == 2 && !DefensiveRules::Due(hurt, row.bigDefence, running) && row.family && row.cooldown &&
              row.kept,
          "a spell learned in between turns the big defence, family, big cooldown and relieve row right");
    row.Ask(2, 2, true);
    Check(row.resolves == 3, "a new engine build resolves again");

    std::uint32_t asked = 0;
    ResolveRules::Due(row.seen, 3,
                      [&asked]()
                      {
                          ++asked;
                          return 2u;
                      });
    Check(!asked, "after a new build the old table is not asked");
    Check(!ResolveRules::KeepsCooldown(871u, [](std::uint32_t) { return false; }), "a short spell keeps no rule");

    ResolveRules::mutant = ResolveRules::Mutant::BuildOnly;
    ResolvedRow stale;
    stale.Ask(1, 1, false);
    stale.Ask(1, 2, true);
    Check(!stale.family && !stale.cooldown, "mutant BuildOnly (the standing not asked) is caught");
    ResolveRules::mutant = ResolveRules::Mutant::None;
}

void TestBuilderRule()
{
    spec::BuilderGains const comboOnly{1, 0};
    Check(spec::BuilderHeld(comboOnly, 5, 0, 100) && !spec::BuilderHeld(comboOnly, 4, 100, 100),
          "a combo builder is held at 5 combo points and not at 4, whatever its power");
    spec::BuilderGains const powerOnly{0, 100};
    Check(spec::BuilderHeld(powerOnly, 0, 901, 1000) && !spec::BuilderHeld(powerOnly, 0, 900, 1000) &&
              !spec::BuilderHeld(powerOnly, 5, 0, 1000),
          "a power builder is held when its gain passes the maximum, not when it reaches it exactly");
    spec::BuilderGains const both{1, 100};
    Check(spec::BuilderHeld(both, 5, 950, 1000) && !spec::BuilderHeld(both, 4, 950, 1000) &&
              !spec::BuilderHeld(both, 5, 500, 1000),
          "a builder of two resources is held only when both are full");
    Check(!spec::BuilderHeld(spec::BuilderGains{}, 5, 1000, 1000), "a builder of nothing the rule reads is never held");
}

// The Renewal rule's window (CF.79): the lead's maths and I-C4, a renewal never due at its stack target with more than
// its lead left
void TestRenewalWindow()
{
    using spec::EffectState;
    using spec::Subject;
    uint32_t const instant = spec::RenewalLeadMs(0, 1.0f);
    Check(instant == 1500, "an instant's lead is one global cooldown, 1.5 s");
    Check(spec::RenewalLeadMs(2000, 1.0f) == 3500, "a cast's lead adds its cast time now");
    Check(spec::RenewalLeadMs(0, 0.8f) == 1200 && spec::RenewalLeadMs(1600, 0.8f) == 2800,
          "haste shortens the global cooldown (the cast time comes hasted from the core)");
    Check(spec::RenewalLeadMs(0, 0.5f) == 1000, "the global cooldown is at least 1 s");

    Check(spec::RenewalDue(EffectState{}, 1, instant), "a missing effect is due");
    Check(spec::RenewalDue(EffectState{true, 4, 20000}, 5, instant) &&
              !spec::RenewalDue(EffectState{true, 5, 20000}, 5, instant),
          "an effect below its stack target is due with its whole time left; at the target it is not");
    Check(spec::RenewalDue(EffectState{true, 1, 1500}, 1, instant) &&
              !spec::RenewalDue(EffectState{true, 1, 1501}, 1, instant),
          "the lead's boundary: due at the lead, not a millisecond before");
    Check(spec::RenewalDue(EffectState{true, 1, 3500}, 1, spec::RenewalLeadMs(2000, 1.0f)) &&
              !spec::RenewalDue(EffectState{true, 1, 3501}, 1, spec::RenewalLeadMs(2000, 1.0f)),
          "a cast with a cast time is due earlier by its cast time");
    Check(!spec::RenewalDue(EffectState{true, 1, -1}, 1, instant),
          "an effect without a duration is never due while it is there");

    // whose effect counts: a mine subject counts only the bot's own; another's effect leaves it missing
    EffectState const own{};
    EffectState const another{true, 1, 20000};
    auto const counted = [&](Subject subject) { return spec::CountsOwnOnly(subject) ? own : another; };
    Check(spec::RenewalDue(counted(Subject::TargetMine), 1, instant) &&
              spec::RenewalDue(counted(Subject::Attacker), 1, instant) &&
              !spec::RenewalDue(counted(Subject::Target), 1, instant) &&
              !spec::RenewalDue(counted(Subject::Self), 1, instant),
          "TargetMine and Attacker count the bot's own effect, Target and Self anyone's");

    static_assert(spec::Renewal("lacerate", Subject::TargetMine).Stacks(5).stacks == 5);
    static_assert(spec::Renewal("rake", Subject::TargetMine).stacks == 1);

    // I-C4 over the whole range: stack targets, stacks, time left, cast times and haste
    bool holds = true;
    for (uint32_t target = 1; target <= 5; ++target)
        for (uint32_t stacks = 0; stacks <= 6; ++stacks)
            for (int32_t left = -1; left <= 40000; left += left < 0 ? 1 : 125)
                for (uint32_t cast = 0; cast <= 3500; cast += 500)
                    for (float const haste : {1.0f, 0.85f, 0.7f, 0.5f})
                    {
                        uint32_t const lead = spec::RenewalLeadMs(cast, haste);
                        EffectState const state{stacks > 0, stacks, left};
                        bool const due = spec::RenewalDue(state, target, lead);
                        if (due && state.present && stacks >= target &&
                            (left < 0 || static_cast<uint32_t>(left) > lead))
                            holds = false;
                        if (!due &&
                            (!state.present || stacks < target || (left >= 0 && static_cast<uint32_t>(left) <= lead)))
                            holds = false;
                    }
    Check(holds, "I-C4: never due at the stack target with more than the lead left; always due otherwise");
}

// What each Builder of the real tables builds and each Spender spends, of the resources the Builder rule reads
// (declared here: the spell data is the server's); a Builder missing from the list fails the harness
enum class Built
{
    Nothing,
    Combo,
    RunicPower
};

std::map<std::string, Built> const BUILDS = {{"blood strike", Built::RunicPower},
                                             {"death strike", Built::RunicPower},
                                             {"heart strike", Built::RunicPower},
                                             {"horn of winter", Built::RunicPower},
                                             {"icy touch", Built::RunicPower},
                                             {"obliterate", Built::RunicPower},
                                             {"pestilence", Built::RunicPower},
                                             {"plague strike", Built::RunicPower},
                                             {"scourge strike", Built::RunicPower},
                                             {"ambush", Built::Combo},
                                             {"backstab", Built::Combo},
                                             {"claw", Built::Combo},
                                             {"hemorrhage", Built::Combo},
                                             {"mangle (cat)", Built::Combo},
                                             {"mutilate", Built::Combo},
                                             {"premeditation", Built::Combo},
                                             {"shred", Built::Combo},
                                             {"sinister strike", Built::Combo},
                                             {"searing pain", Built::Nothing}};

std::map<std::string, Built> const SPENDS = {{"death coil", Built::RunicPower},
                                             {"frost strike", Built::RunicPower},
                                             {"rune strike", Built::RunicPower},
                                             {"envenom", Built::Combo},
                                             {"eviscerate", Built::Combo},
                                             {"ferocious bite", Built::Combo},
                                             {"maim", Built::Combo},
                                             {"rip", Built::Combo},
                                             {"rupture", Built::Combo}};

std::vector<spec::TableView> RealTables()
{
    return {deathknight::BloodTable.View(),   deathknight::FrostTable.View(),   deathknight::UnholyTable.View(),
            druid::BalanceTable.View(),       druid::BearTable.View(),          druid::CatTable.View(),
            druid::RestoTable.View(),         hunter::BeastMasteryTable.View(), hunter::MarksmanshipTable.View(),
            hunter::SurvivalTable.View(),     mage::ArcaneTable.View(),         mage::FireTable.View(),
            mage::FrostTable.View(),          mage::FrostfireTable.View(),      paladin::HolyTable.View(),
            paladin::OffhealTable.View(),     paladin::ProtectionTable.View(),  paladin::RetributionTable.View(),
            priest::DiscTable.View(),         priest::HolyDpsTable.View(),      priest::HolyHealTable.View(),
            priest::ShadowTable.View(),       rogue::AssassinationTable.View(), rogue::CombatTable.View(),
            rogue::SubtletyTable.View(),      shaman::ElementalTable.View(),    shaman::EnhancementTable.View(),
            shaman::RestoTable.View(),        warlock::AfflictionTable.View(),  warlock::DemonologyTable.View(),
            warlock::DestructionTable.View(), warrior::ArmsTable.View(),        warrior::FuryTable.View(),
            warrior::ProtectionTable.View()};
}

// CF9f's harness over the 34 class tables: every Builder is known, every table with a Builder of a resource has a
// Spender of it; I-C3's input: every Recover row has a mana tier or names its resource, but the class-combat Instead
// rows (soul shards, the last Life Tap)
void TestRealTables()
{
    std::vector<spec::TableView> const tables = RealTables();
    std::vector<std::string> unknown;
    std::vector<std::string> unspent;
    std::vector<std::string> recover;
    std::vector<std::string> holdOption;
    std::set<std::string> const classCombat = {"create soul shard", "destroy soul shard", "life tap"};
    size_t builders = 0;
    for (spec::TableView const& table : tables)
    {
        std::set<Built> built;
        std::set<Built> spent;
        for (size_t i = 0; i < table.count; ++i)
        {
            spec::Row const& row = table.rows[i];
            std::string const action(row.action);
            if (row.kind == spec::Kind::Builder)
            {
                ++builders;
                auto const found = BUILDS.find(action);
                if (found == BUILDS.end())
                    unknown.push_back(std::string(table.name) + ":" + action);
                else if (found->second != Built::Nothing)
                    built.insert(found->second);
            }
            else if (row.kind == spec::Kind::Spender)
            {
                auto const found = SPENDS.find(action);
                if (found != SPENDS.end())
                    spent.insert(found->second);
            }
            else if (row.kind == spec::Kind::Recover)
            {
                bool const named = row.mana != spec::ManaTier::None || row.resource != spec::Resource::None;
                if (named == !row.instead.empty() || (!named && !classCombat.count(action)))
                    recover.push_back(std::string(table.name) + ":" + action);
            }
            else if (row.kind == spec::Kind::Control && row.controlUse == spec::ControlUse::Cc && row.instead.empty() &&
                     !row.option.empty())
                // a relieve row (KC.23) is no hold: shockwave's waits for the aoe option as before
                holdOption.push_back(std::string(table.name) + ":" + action);
        }
        for (Built const resource : built)
            if (!spent.count(resource))
                unspent.push_back(std::string(table.name));
    }
    Check(tables.size() == 34 && builders > 0, "the harness reads the 34 class tables and their Builder rows");
    Check(unknown.empty(), "every Builder row of the class tables is a known builder" +
                               (unknown.empty() ? std::string() : " (unknown: " + unknown.front() + ")"));
    Check(unspent.empty(), "every table with a Builder of a resource has a Spender of it" +
                               (unspent.empty() ? std::string() : " (not: " + unspent.front() + ")"));
    Check(recover.empty(), "every Recover row has a mana tier or a resource, but the class-combat Instead rows" +
                               (recover.empty() ? std::string() : " (not: " + recover.front() + ")"));
    Check(holdOption.empty(), "no hold row of the class tables waits for an option (CF.162)" +
                                  (holdOption.empty() ? std::string() : " (not: " + holdOption.front() + ")"));
}

// CF10b's harness (CF.80): the states in which a table's Filler rows must hold a possible one. The target is in melee
// reach, or (a ranged or healing role only: a melee bot's reach ends at melee) at range; the bot carries nothing
// ranged, a wand, or a ranged weapon with ammunition
enum class FillerReach : uint8_t
{
    Melee,
    Range
};

enum class Kit : uint8_t
{
    None,
    Wand,
    RangedAmmo
};

// A filler action's reach and gear. Melee swings in melee reach with any weapon or none; shoot (the wand) and auto
// shot only beyond melee reach (the core's Spell::CheckRange: a ranged spell is too close within its minimum range plus
// melee range); unstealth is the rogue's row without a target (never a filler at one)
struct FillerModel
{
    FillerReach reach = FillerReach::Melee;
    spec::Gear gear = spec::Gear::None;
    bool targetless = false;
};

std::map<std::string, FillerModel> const FILLERS = {{"melee", {FillerReach::Melee, spec::Gear::None, false}},
                                                    {"shoot", {FillerReach::Range, spec::Gear::Wand, false}},
                                                    {"auto shot", {FillerReach::Range, spec::Gear::Ranged, false}},
                                                    {"unstealth", {FillerReach::Melee, spec::Gear::None, true}}};

bool Carries(Kit kit, spec::Gear gear)
{
    return gear == spec::Gear::None || (gear == spec::Gear::Wand && kit == Kit::Wand) ||
           (gear == spec::Gear::Ranged && kit == Kit::RangedAmmo);
}

// The row is possible for the state: a known filler action in its reach, its gear and the row's Wields carried
bool FillerPossible(spec::Row const& row, FillerReach reach, Kit kit, bool& unknown)
{
    auto const found = FILLERS.find(std::string(row.action));
    if (found == FILLERS.end())
    {
        unknown = true;
        return false;
    }
    FillerModel const& model = found->second;
    if (model.targetless || model.reach != reach || !Carries(kit, model.gear))
        return false;
    for (uint8_t i = 0; i < row.needCount; ++i)
        if (row.needs[i].need == spec::Need::Wields && !Carries(kit, row.needs[i].gear))
            return false;
    return true;
}

// Reads each table's Filler rows (the Filler band at its end) in every state and lists the states without a possible
// one. The one the user accepted (CF.86, CF.87): a ranged bot without its ranged filler's gear (or a class with no
// ranged filler) with its target at range waits as today; every other state has a filler.
void TestFillers()
{
    std::vector<spec::TableView> const tables = RealTables();
    std::vector<std::string> missing;
    std::vector<std::string> unknownActions;
    // per table in RealTables' order (two tables share the name resto): its name and the kits it has no filler with
    std::vector<std::pair<std::string, std::vector<std::string>>> accepted;
    std::array<char const*, 3> const kitWords = {"nothing ranged", "a wand", "a ranged weapon and ammunition"};
    size_t states = 0;
    size_t rangedFillers = 0;
    for (spec::TableView const& table : tables)
    {
        size_t first = table.count;
        while (first > 0 && table.rows[first - 1].kind == spec::Kind::Filler)
            --first;
        bool const ranged = table.role == spec::Role::Ranged || table.role == spec::Role::Healer;
        accepted.push_back({std::string(table.name), {}});
        for (FillerReach const reach : {FillerReach::Melee, FillerReach::Range})
        {
            if (reach == FillerReach::Range && !ranged)
                continue;
            for (Kit const kit : {Kit::None, Kit::Wand, Kit::RangedAmmo})
            {
                ++states;
                bool unknown = false;
                bool possible = false;
                bool rangedGearCarried = false;
                for (size_t i = first; i < table.count; ++i)
                {
                    spec::Row const& row = table.rows[i];
                    possible = FillerPossible(row, reach, kit, unknown) || possible;
                    auto const found = FILLERS.find(std::string(row.action));
                    if (found != FILLERS.end() && found->second.reach == FillerReach::Range &&
                        Carries(kit, found->second.gear))
                        rangedGearCarried = true;
                    if (unknown)
                        unknownActions.push_back(std::string(table.name) + ":" + std::string(row.action));
                    unknown = false;
                }
                std::string const state = std::string(table.name) + " (" +
                                          (reach == FillerReach::Melee ? "melee reach" : "at range") + ", " +
                                          kitWords[static_cast<size_t>(kit)] + ")";
                if (possible)
                {
                    rangedFillers += reach == FillerReach::Range ? 1 : 0;
                    continue;
                }
                if (reach == FillerReach::Range && !rangedGearCarried)
                    accepted.back().second.push_back(kitWords[static_cast<size_t>(kit)]);
                else
                    missing.push_back(state);
            }
        }
    }
    std::printf(
        "fillers: %zu states over %zu tables, %zu at range with a filler; without a filler (accepted, CF.86):\n",
        states, tables.size(), rangedFillers);
    for (auto const& [name, kits] : accepted)
    {
        if (kits.empty())
            continue;
        std::string line;
        for (std::string const& kit : kits)
            line += (line.empty() ? "" : ", ") + kit;
        std::printf("  %s at range: %s\n", name.c_str(), line.c_str());
    }
    for (std::string const& state : missing)
        std::printf("  NOT ACCEPTED: %s\n", state.c_str());
    Check(unknownActions.empty(),
          "every Filler row's action has a model" +
              (unknownActions.empty() ? std::string() : " (not: " + unknownActions.front() + ")"));
    Check(missing.empty(), "every table has a possible filler in each state but the accepted one (CF.80, CF.86)" +
                               (missing.empty() ? std::string() : " (not: " + missing.front() + ")"));
    auto const kitsOf = [&accepted](std::string const& name)
    {
        for (auto const& [table, kits] : accepted)
            if (table == name)
                return kits.size();
        return size_t{9};
    };
    Check(kitsOf("fire") == 2 && kitsOf("bm") == 2 && kitsOf("balance") == 3 && kitsOf("arms") == 0,
          "the accepted states are a ranged bot at range without its ranged filler's gear (a mage with no wand, a "
          "hunter with no ammunition, a druid in any gear)");
}

// CF14d3 (CF.153): every Heal row, one patient or a group, carries the yield gate; the gate is shut exactly while the
// heal yields, and the other gates ignore the yield fact (a Form, an Opener, a row with none)
void TestHealYieldGate()
{
    spec::Row const one = spec::Heal("greater heal", spec::HealthTier::Medium);
    spec::Row const group = spec::Heal("prayer of healing", spec::HealthTier::Critical, spec::HealScope::Group);
    Check(spec::GateOf(one) == spec::Gate::HealYield && spec::GateOf(group) == spec::Gate::HealYield,
          "a Heal row of one patient or a group has the yield gate");
    Check(spec::GateOpen(spec::Gate::HealYield, false, false, false) &&
              !spec::GateOpen(spec::Gate::HealYield, false, false, true),
          "the yield gate is shut exactly while the heal yields");
    Check(spec::GateOpen(spec::Gate::HealYield, true, false, false) &&
              spec::GateOpen(spec::Gate::HealYield, false, true, false),
          "the yield gate reads neither the queue nor stealth");
    Check(spec::GateOpen(spec::Gate::None, false, false, true) &&
              spec::GateOpen(spec::Gate::NoAgainQueued, false, false, true) &&
              spec::GateOpen(spec::Gate::Stealthed, false, true, true),
          "the other gates ignore the yield");
    Check(spec::GateOf(spec::Control("hammer of justice on snare target").Instead("x")) == spec::Gate::None &&
              spec::GateOf(spec::Defensive("lay on hands", spec::HealthTier::Critical)) == spec::Gate::None,
          "a Control or Defensive row has no yield gate");
}

// CF17c (CF.189, CF.190): the race heals are self-heals of scope Self, under the defensive rule (no Instead), once in
// every class table at the medium tier. The class self-heals, each without Instead: KC.219 the druid's Regrowth and
// Healing Touch at the low tier in Balance, Cat and Bear; KC.228 the paladin's Flash of Light (on The Art of War and
// plain) and Holy Light at the low tier in Retribution, Protection and the offheal table; KC11b-1 (KC.31) the
// warlock's Drain Life at the medium tier in Affliction and the low tier in Demonology and Destruction; the shaman's
// (TestShamanSelfHeal) and the warrior's (TestWarriorSurvival). No other Heal row has scope Self
void TestSelfHealRows()
{
    std::vector<spec::TableView> const tables = RealTables();
    std::vector<std::string> wrong;
    for (spec::TableView const& table : tables)
    {
        std::string const name(table.name);
        bool const druidHeals = name == "balance" || name == "cat" || name == "bear";
        bool const paladinHeals = table.rows == paladin::RetributionTable.View().rows ||
                                  table.rows == paladin::ProtectionTable.View().rows ||
                                  table.rows == paladin::OffhealTable.View().rows;
        bool const warlockHeals = name == "affli" || name == "demo" || name == "destro";
        size_t raceHeals = 0;
        size_t classHeals = 0;
        for (size_t i = 0; i < table.count; ++i)
        {
            spec::Row const& row = table.rows[i];
            if (row.kind != spec::Kind::Heal || row.scope != spec::HealScope::Self)
                continue;
            std::string const action(row.action);
            // the warrior's Low self-heal (KC.242), held by TestWarriorSurvival
            if (action == "enraged regeneration" && row.health == spec::HealthTier::Low && row.instead.empty())
                continue;
            // the shaman's Low self-heals, counted by TestShamanSelfHeal
            if ((name == "ele" || name == "enh") && row.health == spec::HealthTier::Low && row.instead.empty() &&
                (action == "riptide" || action == "lesser healing wave" || action == "healing wave"))
                continue;
            bool const race = action == "gift of the naaru" || action == "lifeblood";
            bool const druid = druidHeals && (action == "regrowth" || action == "healing touch");
            bool const paladin = paladinHeals && (action == "holy light" || action == "flash of light");
            bool const warlock = warlockHeals && action == "drain life";
            spec::HealthTier const tier =
                race || (warlock && name == "affli") ? spec::HealthTier::Medium : spec::HealthTier::Low;
            if ((!race && !druid && !paladin && !warlock) || !row.instead.empty() || row.health != tier)
                wrong.push_back(name + ":" + action);
            ++(race ? raceHeals : classHeals);
        }
        size_t const expected = druidHeals ? 2u : paladinHeals ? 3u : warlockHeals ? 1u : 0u;
        if (raceHeals != 2 || classHeals != expected)
            wrong.push_back(name + ": " + std::to_string(raceHeals) + " race and " + std::to_string(classHeals) +
                            " class self-heals");
    }
    Check(!tables.empty() && wrong.empty(),
          "every class table holds the two race heals of scope Self at the medium tier, the druid's Balance, Cat and "
          "Bear their two self-heals, the paladin's Retribution, Protection and offheal tables their three and each "
          "warlock table its Drain Life at their tiers, without Instead" +
              (wrong.empty() ? std::string() : " (not: " + wrong.front() + ")"));
    spec::Row const self = spec::Heal("lifeblood", spec::HealthTier::Medium, spec::HealScope::Self);
    Check(spec::CheckRow(self) == spec::Fault::None && spec::GateOf(self) == spec::Gate::HealYield,
          "a Heal row of scope Self passes the row checks and keeps the yield gate of every Heal row");
}

// KC.242, KC.243: the warrior's survival. Every table presses Berserker Rage for Enraged Regeneration (Survive, Low,
// only with the spell known), heals with it at the low tier and shouts against a pack of two or at critical health,
// alone only; Retaliation is pressed from medium health, Last Stand waits for Shield Wall above 15 % health, and Fury's
// Berserker Rage frees it at every level
std::vector<std::string> WarriorSurvivalFaults(spec::TableView const& table)
{
    std::string const name(table.name);
    auto const has = [](spec::Row const& row, spec::Atom atom, std::string_view text, uint32_t number)
    {
        for (size_t t = 0; t < row.whenCount; ++t)
            if (row.when[t].atom == atom && row.when[t].name == text && row.when[t].number == number)
                return true;
        return false;
    };
    std::vector<std::string> wrong;
    size_t enrage = table.count;
    size_t heal = table.count;
    size_t shoutPack = table.count;
    size_t shoutCritical = table.count;
    size_t stand = 0;
    for (size_t i = 0; i < table.count; ++i)
    {
        spec::Row const& row = table.rows[i];
        std::string const action(row.action);
        bool const defensive = row.kind == spec::Kind::Defensive;
        if (action == "enraged regeneration")
        {
            if (row.kind != spec::Kind::Heal || row.health != spec::HealthTier::Low)
                wrong.push_back(name + ": enraged regeneration is no Low self-heal");
            heal = i;
        }
        else if (action == "berserker rage" && defensive)
        {
            if (row.health != spec::HealthTier::Low || !has(row, spec::Atom::Trigger, "enrage wanted", 0) ||
                row.needCount != 1 || row.needs[0].need != spec::Need::Knows ||
                row.needs[0].spell != "enraged regeneration")
                wrong.push_back(name + ": the Enrage row");
            enrage = i;
        }
        else if (action == "berserker rage" && row.needCount)
            wrong.push_back(name + ": the Free Berserker Rage asks a spell");
        else if (action == "retaliation" && row.health != spec::HealthTier::Medium)
            wrong.push_back(name + ": retaliation's tier");
        else if (action == "intimidating shout")
        {
            if (!has(row, spec::Atom::Solo, "", 0) || row.needCount)
                wrong.push_back(name + ": a shout row not alone only, or gated on a spell");
            if (row.health == spec::HealthTier::Low && has(row, spec::Atom::Attackers, "", 2) &&
                has(row, spec::Atom::Lacks, "retaliation", 0))
                shoutPack = i;
            else if (row.health == spec::HealthTier::Critical)
                shoutCritical = i;
            else
                wrong.push_back(name + ": a shout row of another shape");
        }
        else if (action == "last stand")
        {
            bool const alone = has(row, spec::Atom::Lacks, "shield wall", 0);
            bool const beside =
                has(row, spec::Atom::Has, "shield wall", 1) && has(row, spec::Atom::HealthBelow, "", 15);
            if (alone == beside)
                wrong.push_back(name + ": last stand beside shield wall");
            ++stand;
        }
    }
    if (enrage >= heal || heal >= table.count)
        wrong.push_back(name + ": the Enrage row's place before the self-heal");
    if (shoutPack >= table.count || shoutCritical >= table.count)
        wrong.push_back(name + ": the two shout rows");
    if (stand != (name == "prot" ? 2u : 0u))
        wrong.push_back(name + ": last stand's rows");
    return wrong;
}

void TestWarriorSurvival()
{
    std::vector<std::string> wrong;
    for (spec::TableView const& table :
         {warrior::ArmsTable.View(), warrior::FuryTable.View(), warrior::ProtectionTable.View()})
    {
        for (std::string const& fault : WarriorSurvivalFaults(table))
            wrong.push_back(fault);
        // the mutant: the Enrage row behind the self-heal it arms
        std::vector<spec::Row> rows(table.rows, table.rows + table.count);
        size_t enrage = rows.size();
        size_t heal = rows.size();
        for (size_t i = 0; i < rows.size(); ++i)
        {
            if (rows[i].kind == spec::Kind::Defensive && rows[i].action == "berserker rage")
                enrage = i;
            if (rows[i].action == "enraged regeneration")
                heal = i;
        }
        if (enrage >= rows.size() || heal >= rows.size())
            continue;
        std::swap(rows[enrage], rows[heal]);
        spec::TableView mutant = table;
        mutant.rows = rows.data();
        Check(!WarriorSurvivalFaults(mutant).empty(),
              "warrior survival: the Enrage row's mutant is caught in " + std::string(table.name));
    }
    Check(wrong.empty(), "warrior survival: Enrage, self-heal, shout, Retaliation and Last Stand rows" +
                             (wrong.empty() ? std::string() : " (not: " + wrong.front() + ")"));
}

// KC.239: the warrior's interrupts. Arms bashes with a shield on, else swaps into Berserker Stance for Pummel, at its
// target first, then at another caster; Fury has Shield Bash before Whirlwind beside its Pummel rows. A Form row of the
// table takes the stance back below them
std::vector<std::string> WarriorInterruptFaults(spec::TableView const& table)
{
    bool const arms = table.name == "arms";
    std::vector<std::string_view> const wanted =
        arms ? std::vector<std::string_view>{"shield bash", "pummel swap", "pummel swap on enemy healer"}
             : std::vector<std::string_view>{"shield bash", "pummel", "pummel on enemy healer"};
    std::string const name(table.name);
    std::vector<std::string> wrong;
    std::vector<std::string_view> found;
    size_t last = 0;
    size_t form = table.count;
    for (size_t i = 0; i < table.count; ++i)
    {
        spec::Row const& row = table.rows[i];
        if (row.kind == spec::Kind::Form && row.action == "battle stance")
            form = i;
        if (row.kind != spec::Kind::Interrupt)
            continue;
        found.push_back(row.action);
        last = i;
        spec::Who const who = row.action.ends_with(" on enemy healer") ? spec::Who::EnemyHealer : spec::Who::Target;
        if (row.who != who || !row.instead.empty())
            wrong.push_back(name + ": whose cast " + std::string(row.action) + " stops");
        if (row.action != "shield bash")
        {
            if (row.needCount)
                wrong.push_back(name + ": " + std::string(row.action) + " asks more than its action");
            continue;
        }
        bool const shield =
            row.needCount && row.needs[0].need == spec::Need::Wields && row.needs[0].gear == spec::Gear::Shield;
        bool const stance =
            arms ? row.needCount == 1
                 : row.needCount == 2 && row.needs[1].need == spec::Need::NotKnows && row.needs[1].spell == "whirlwind";
        if (!shield || !stance)
            wrong.push_back(name + ": shield bash without its shield or outside its stance");
    }
    if (found != wanted)
        wrong.push_back(name + ": the interrupt rows and their order");
    if (form >= table.count || form < last)
        wrong.push_back(name + ": no Form row below the interrupts takes the stance back");
    return wrong;
}

void TestWarriorInterrupts()
{
    std::vector<std::string> wrong;
    for (spec::TableView const& table : {warrior::ArmsTable.View(), warrior::FuryTable.View()})
    {
        for (std::string const& fault : WarriorInterruptFaults(table))
            wrong.push_back(fault);
        // the mutants: the swap or Pummel before Shield Bash, and a bash that asks for no shield
        std::vector<spec::Row> rows(table.rows, table.rows + table.count);
        size_t bash = 0;
        while (bash < rows.size() && (rows[bash].kind != spec::Kind::Interrupt || rows[bash].action != "shield bash"))
            ++bash;
        if (bash + 1 >= rows.size())
            continue;
        spec::TableView mutant = table;
        mutant.rows = rows.data();
        std::swap(rows[bash], rows[bash + 1]);
        bool const order = !WarriorInterruptFaults(mutant).empty();
        std::swap(rows[bash], rows[bash + 1]);
        rows[bash].needCount = 0;
        Check(order && !WarriorInterruptFaults(mutant).empty(),
              "warrior interrupts: both mutants are caught in " + std::string(table.name));
    }
    Check(wrong.empty(), "warrior interrupts: Shield Bash with a shield, then Pummel, by the swap for Arms" +
                             (wrong.empty() ? std::string() : " (not: " + wrong.front() + ")"));
}

// KC.228: the paladin's survival. Retribution, Holy and offheal take Divine Shield first at critical health, Divine
// Protection only while the shield is unknown, then Lay on Hands; Protection takes Divine Protection at low health,
// Lay on Hands at critical and the shield only solo, its self-heals only solo. The heals under the shield are Spender
// rows at the head of the Rotation band (has the shield, health below 80); no row keeps the old trigger
void TestPaladinSurvival()
{
    auto const has = [](spec::Row const& row, spec::Atom atom, std::string_view name, uint32_t number)
    {
        for (size_t t = 0; t < row.whenCount; ++t)
            if (row.when[t].atom == atom && row.when[t].name == name && row.when[t].number == number)
                return true;
        return false;
    };
    auto const index = [](spec::TableView const& table, spec::Kind kind, std::string_view action) -> size_t
    {
        for (size_t i = 0; i < table.count; ++i)
            if (table.rows[i].kind == kind && table.rows[i].action == action)
                return i;
        return table.count;
    };
    std::vector<std::string> wrong;
    for (spec::TableView const& table : {paladin::RetributionTable.View(), paladin::HolyTable.View(),
                                         paladin::OffhealTable.View(), paladin::ProtectionTable.View()})
    {
        std::string const name(table.name);
        bool const prot = name == "prot";
        size_t const shield = index(table, spec::Kind::Defensive, "divine shield");
        size_t const protection = index(table, spec::Kind::Defensive, "divine protection");
        size_t const hands = index(table, spec::Kind::Defensive, "lay on hands");
        if (shield == table.count || protection == table.count || hands == table.count)
        {
            wrong.push_back(name + ": a survive row missing");
            continue;
        }
        spec::Row const& dp = table.rows[protection];
        spec::Row const& ds = table.rows[shield];
        if (prot)
        {
            if (dp.health != spec::HealthTier::Low || !(protection < hands && hands < shield) ||
                !has(ds, spec::Atom::Solo, {}, 0))
                wrong.push_back(name + ": Divine Protection low, Lay on Hands, the shield solo");
        }
        else if (!(shield < protection && protection < hands) || dp.needCount != 1 ||
                 dp.needs[0].need != spec::Need::NotKnows || dp.needs[0].spell != "divine shield")
            wrong.push_back(name + ": the shield, Divine Protection while it is unknown, Lay on Hands");
        // the two bubble heals right above the Rotation band's first row, the relieve stun (SnareRows)
        size_t const holyLight = index(table, spec::Kind::Spender, "holy light");
        bool bubbleOk = holyLight + 2 < table.count && table.rows[holyLight + 1].kind == spec::Kind::Spender &&
                        table.rows[holyLight + 1].action == "flash of light" &&
                        table.rows[holyLight + 2].kind == spec::Kind::Control &&
                        table.rows[holyLight + 2].controlUse == spec::ControlUse::Relieve;
        for (size_t b = 0; bubbleOk && b < 2; ++b)
            bubbleOk = has(table.rows[holyLight + b], spec::Atom::Has, "divine shield", 1) &&
                       has(table.rows[holyLight + b], spec::Atom::HealthBelow, {}, 80);
        if (!bubbleOk)
            wrong.push_back(name + ": the bubble heals");
        for (size_t i = 0; i < table.count; ++i)
        {
            spec::Row const& row = table.rows[i];
            if (row.instead == "divine shield low health" ||
                (row.kind == spec::Kind::Defensive && (row.action == "holy light" || row.action == "flash of light")))
                wrong.push_back(name + ": an old heal row " + std::string(row.action));
            if (prot && row.kind == spec::Kind::Heal && row.scope == spec::HealScope::Self &&
                (row.action == "holy light" || row.action == "flash of light") && !has(row, spec::Atom::Solo, {}, 0))
                wrong.push_back(name + ": a self-heal not solo");
        }
    }
    Check(wrong.empty(),
          "the paladin's survive rows in the KC.228 order, its bubble heals at the Rotation band's head "
          "and Protection's shield and self-heals only solo" +
              (wrong.empty() ? std::string() : " (not: " + wrong.front() + ")"));
}

// KC.229: the paladin's hold. Every paladin table holds with Repentance, then Turn Evil, both hold (Cc) rows at the
// hold's target, Repentance right above Turn Evil (a paladin without the talent plays the next row)
void TestPaladinHold()
{
    std::vector<std::string> wrong;
    for (spec::TableView const& table : {paladin::RetributionTable.View(), paladin::HolyTable.View(),
                                         paladin::OffhealTable.View(), paladin::ProtectionTable.View()})
    {
        size_t repentance = table.count;
        size_t turnEvil = table.count;
        for (size_t i = 0; i < table.count; ++i)
        {
            spec::Row const& row = table.rows[i];
            if (row.kind != spec::Kind::Control || row.controlUse != spec::ControlUse::Cc || !row.instead.empty())
                continue;
            if (row.action == "repentance")
                repentance = i;
            else if (row.action == "turn undead")
                turnEvil = i;
        }
        if (repentance == table.count || turnEvil != repentance + 1)
            wrong.push_back(std::string(table.name) + ": Repentance right above Turn Evil");
    }
    Check(wrong.empty(), "the paladin's hold rows: Repentance, then Turn Evil, in the four paladin tables" +
                             (wrong.empty() ? std::string() : " (not: " + wrong.front() + ")"));
}

// KC.227: the paladin's idle share. Retribution plays a plain Exorcism right below Divine Storm's spender and its tail
// Consecration, both on the mana line (40 %); Protection plays Exorcism on the line right below its Judgement spenders
// and its single-target Consecration on the same line; the two "healer dps" rows of these spells keep the line too;
// Retribution keeps Exorcism on The Art of War
void TestPaladinIdle()
{
    auto const onLine = [](spec::Row const& row)
    {
        for (size_t t = 0; t < row.whenCount; ++t)
            if (row.when[t].atom == spec::Atom::PowerAtLeast && row.when[t].number == 40)
                return true;
        return false;
    };
    // the action's one Spender row without an option (the "healer dps" rows carry theirs)
    auto const plain = [](spec::TableView const& table, std::string_view action) -> size_t
    {
        for (size_t i = 0; i < table.count; ++i)
            if (table.rows[i].kind == spec::Kind::Spender && table.rows[i].action == action &&
                table.rows[i].option.empty())
                return i;
        return table.count;
    };
    std::vector<std::string> wrong;
    spec::TableView const ret = paladin::RetributionTable.View();
    size_t const retExorcism = plain(ret, "exorcism");
    // KE7a: The Art of War's row stands between them
    if (retExorcism == ret.count || retExorcism != plain(ret, "divine storm") + 2 || !onLine(ret.rows[retExorcism]))
        wrong.push_back("ret: Exorcism on the line below Divine Storm and the proc row");
    size_t const retConsecration = plain(ret, "consecration");
    if (retConsecration == ret.count || retConsecration < retExorcism || !onLine(ret.rows[retConsecration]))
        wrong.push_back("ret: the tail Consecration on the line");
    bool proc = false;
    for (size_t i = 0; i < ret.count; ++i)
        proc = proc || (ret.rows[i].kind == spec::Kind::Proc && ret.rows[i].action == "exorcism" &&
                        ret.rows[i].effect == "the art of war");
    if (!proc)
        wrong.push_back("ret: Exorcism on The Art of War");
    spec::TableView const prot = paladin::ProtectionTable.View();
    size_t const protExorcism = plain(prot, "exorcism");
    if (protExorcism == prot.count || protExorcism != plain(prot, "judgement of light") + 1 ||
        !onLine(prot.rows[protExorcism]))
        wrong.push_back("prot: Exorcism on the line right below the Judgements");
    size_t const protConsecration = plain(prot, "consecration");
    if (protConsecration == prot.count || !onLine(prot.rows[protConsecration]))
        wrong.push_back("prot: Consecration on the line");
    for (spec::Row const& row : {paladin::HealerDpsConsecration, paladin::HealerDpsExorcism})
        if (!onLine(row))
            wrong.push_back("healer dps " + std::string(row.action) + " on the line");
    std::string const what = "the paladin's Exorcism from 20 and single-target Consecration on the 40 % mana line";
    Check(wrong.empty(), what + (wrong.empty() ? std::string() : " (not: " + wrong.front() + ")"));
}

// KC.230, KC.231: Retribution and Protection switch to Seal of Wisdom below 30 % mana; Devotion Aura stands in under
// "bcast" until Concentration Aura is known; no combat row for Crusader Aura
void TestPaladinSealAndAura()
{
    std::vector<std::string> wrong;
    for (spec::TableView const& table : {paladin::RetributionTable.View(), paladin::OffhealTable.View(),
                                         paladin::ProtectionTable.View(), paladin::HolyTable.View()})
    {
        std::string const name(table.name);
        size_t concentration = table.count, devotion = table.count;
        bool lowLine = false;
        for (size_t i = 0; i < table.count; ++i)
        {
            spec::Row const& row = table.rows[i];
            if (row.action == "seal of wisdom" && row.whenCount == 1 && row.when[0].atom == spec::Atom::PowerBelow &&
                row.when[0].number == 30)
                lowLine = true;
            if (row.action == "concentration aura")
                concentration = i;
            if (row.action == "devotion aura" && row.option == "bcast" && row.needCount == 1 &&
                row.needs[0].need == spec::Need::NotKnows && row.needs[0].spell == "concentration aura")
                devotion = i;
            if (row.action == "crusader aura")
                wrong.push_back(name + ": no Crusader Aura row");
        }
        if (table.rows != paladin::HolyTable.View().rows && !lowLine)
            wrong.push_back(name + ": Seal of Wisdom below 30 % mana");
        if (concentration == table.count || devotion == table.count || devotion < concentration)
            wrong.push_back(name + ": Devotion Aura after Concentration Aura, until that is known");
    }
    Check(wrong.empty(),
          "the paladin's seal mana line and auras" + (wrong.empty() ? std::string() : " (not: " + wrong.front() + ")"));
}

// KC.232: Protection's Avenger's Shield is a plain spender after Hammer of the Righteous (a single target), its Aoe
// rows stay above for packs; Divine Plea stays a High-mana Recover row in Retribution and Protection
void TestPaladinShieldSingle()
{
    std::vector<std::string> wrong;
    spec::TableView const prot = paladin::ProtectionTable.View();
    size_t hammer = prot.count, single = prot.count, aoe = prot.count;
    for (size_t i = 0; i < prot.count; ++i)
    {
        spec::Row const& row = prot.rows[i];
        if (row.kind == spec::Kind::Spender && row.action == "hammer of the righteous" && row.option.empty())
            hammer = i;
        if (row.kind == spec::Kind::Spender && row.action == "avenger's shield" && row.option.empty())
            single = i;
        if (row.kind == spec::Kind::Aoe && row.action == "avenger's shield")
            aoe = std::min(aoe, i);
    }
    if (single == prot.count || hammer == prot.count || single < hammer)
        wrong.push_back("prot: a plain Avenger's Shield after Hammer of the Righteous");
    if (aoe == prot.count || single < aoe)
        wrong.push_back("prot: the pack rows of Avenger's Shield stay above");
    for (spec::TableView const& table : {prot, paladin::RetributionTable.View()})
    {
        bool plea = false;
        for (size_t i = 0; i < table.count; ++i)
            plea = plea || (table.rows[i].kind == spec::Kind::Recover && table.rows[i].action == "divine plea");
        if (!plea)
            wrong.push_back(std::string(table.name) + ": Divine Plea row");
    }
    Check(wrong.empty(), "Protection's single-target Avenger's Shield below the pack rows, Plea kept" +
                             (wrong.empty() ? std::string() : " (not: " + wrong.front() + ")"));
}

// KC.234: Holy's own rows. Divine Favor is a Heal row at critical health between Holy Shock and Holy Light (no Recover
// row), Divine Plea waits for the medium mana line, the two melee "healer dps" rows are Retribution's only, and the
// plain Judgement of Light keeps the damage mana line (40 %): below it the mana is the next heal's
void TestPaladinHolyRows()
{
    spec::TableView const holy = paladin::HolyTable.View();
    size_t shock = holy.count, favor = holy.count, light = holy.count;
    std::vector<std::string> wrong;
    bool plea = false, judgement = false, line = false;
    for (size_t i = 0; i < holy.count; ++i)
    {
        spec::Row const& row = holy.rows[i];
        bool const critical = row.kind == spec::Kind::Heal && row.health == spec::HealthTier::Critical;
        if (critical && row.action == "holy shock on party")
            shock = i;
        if (critical && row.action == "divine favor")
            favor = i;
        if (critical && row.action == "holy light on party")
            light = i;
        if (row.action == "divine favor" && !critical)
            wrong.push_back("Divine Favor only as a critical Heal row");
        if (row.action == "divine plea")
        {
            if (row.kind != spec::Kind::Recover || row.mana != spec::ManaTier::Medium)
                wrong.push_back("Divine Plea below the medium mana line");
            plea = true;
        }
        if (!row.option.empty() && (row.action == "shield of righteousness" || row.action == "consecration"))
            wrong.push_back("no melee healer dps row (" + std::string(row.action) + ")");
        judgement = judgement || (row.action == "judgement of light" && row.option == "healer dps");
        line = line || (row.action == "judgement of light" && row.option.empty() && row.whenCount == 1 &&
                        row.when[0].atom == spec::Atom::PowerAtLeast && row.when[0].number == 40);
    }
    if (favor == holy.count || shock > favor || favor > light)
        wrong.push_back("Divine Favor between Holy Shock and Holy Light at critical health");
    if (!plea || !judgement)
        wrong.push_back("Divine Plea and the healer dps Judgement stay");
    if (!line)
        wrong.push_back("the plain Judgement of Light on the 40 % mana line");
    Check(wrong.empty(), "Holy's own rows" + (wrong.empty() ? std::string() : " (not: " + wrong.front() + ")"));
}

// KC.235, KC.236: Hand of Sacrifice is a Low Heal row on the heal pick (scope One, a tank among its patients) right
// below Hand of Protection (scope Protect) and Lay on Hands in the four paladin tables; Holy Wrath is an Aoe row at two
// around the bot right below Consecration's in Retribution and Protection, in no other table
void TestPaladinHands()
{
    std::vector<std::string> wrong;
    for (spec::TableView const& table : {paladin::RetributionTable.View(), paladin::HolyTable.View(),
                                         paladin::OffhealTable.View(), paladin::ProtectionTable.View()})
    {
        std::string const name(table.name);
        size_t sacrifice = table.count;
        size_t wrath = table.count;
        for (size_t i = 0; i < table.count; ++i)
        {
            if (table.rows[i].action == "hand of sacrifice on party")
                sacrifice = i;
            if (table.rows[i].action == "holy wrath")
                wrath = i;
        }
        bool ok = sacrifice < table.count && sacrifice >= 2;
        if (ok)
        {
            spec::Row const& row = table.rows[sacrifice];
            spec::Row const& lay = table.rows[sacrifice - 1];
            spec::Row const& protection = table.rows[sacrifice - 2];
            ok = row.kind == spec::Kind::Heal && row.health == spec::HealthTier::Low &&
                 row.scope == spec::HealScope::One && row.instead.empty() && lay.action == "lay on hands on party" &&
                 lay.health == spec::HealthTier::Critical && lay.scope == spec::HealScope::One &&
                 protection.action == "hand of protection on party" && protection.scope == spec::HealScope::Protect;
        }
        if (!ok)
            wrong.push_back(name + ": Hand of Protection, Lay on Hands, Hand of Sacrifice at low health");
        if (name != "ret" && name != "prot")
        {
            if (wrath != table.count)
                wrong.push_back(name + ": no Holy Wrath row");
            continue;
        }
        ok = wrath < table.count && wrath >= 1;
        if (ok)
        {
            spec::Row const& row = table.rows[wrath];
            spec::Row const& above = table.rows[wrath - 1];
            ok = row.kind == spec::Kind::Aoe && row.centre == spec::Centre::Self && row.count == 2 &&
                 above.kind == spec::Kind::Aoe && above.action == "consecration";
        }
        if (!ok)
            wrong.push_back(name + ": Holy Wrath at two right below the Consecration area row");
    }
    Check(wrong.empty(), "the paladin's hands on the party and Holy Wrath's area row" +
                             (wrong.empty() ? std::string() : " (not: " + wrong.front() + ")"));
}

// KC.218: the bear's rage. Mangle (Bear) is a spender above the area rows; Maul is two rows (at its cost until Mangle
// (Bear) is known, then from 45 rage); Enrage only below 20 rage; no Instead on any of them
void TestBearRage()
{
    spec::TableView const table = druid::BearTable.View();
    size_t mangle = table.count;
    size_t swipe = table.count;
    size_t unknownMangleMaul = 0;
    size_t gatedMaul = 0;
    size_t enrageGated = 0;
    size_t instead = 0;
    for (size_t i = 0; i < table.count; ++i)
    {
        spec::Row const& row = table.rows[i];
        std::string const action(row.action);
        if (action == "mangle (bear)" || action == "maul" || action == "enrage")
            instead += row.instead.empty() ? 0 : 1;
        if (action == "mangle (bear)" && row.kind == spec::Kind::Spender)
            mangle = std::min(mangle, i);
        else if (action == "swipe (bear)")
            swipe = std::min(swipe, i);
        else if (action == "maul" && row.needCount == 1 && row.needs[0].need == spec::Need::NotKnows &&
                 row.needs[0].spell == "mangle (bear)" && row.whenCount == 0)
            ++unknownMangleMaul;
        else if (action == "maul" && row.needCount == 0 && row.whenCount == 1 &&
                 row.when[0].atom == spec::Atom::PowerAtLeast && row.when[0].number == 45)
            ++gatedMaul;
        else if (action == "enrage" && row.whenCount == 1 && row.when[0].atom == spec::Atom::PowerBelow &&
                 row.when[0].number == 20)
            ++enrageGated;
    }
    Check(mangle < swipe && swipe < table.count, "the bear's Mangle is a spender above its Swipe row");
    Check(unknownMangleMaul == 1 && gatedMaul == 1,
          "the bear's Maul: one row while Mangle (Bear) is unknown, one from 45 rage");
    Check(enrageGated == 1 && instead == 0,
          "the bear's Enrage only below 20 rage; Mangle, Maul, Enrage without Instead");
}

// KE5a (KE.13): one row for the three druid tables, no tier and no option: the receiver rule says when
bool OneInnervateRow(spec::TableView const& table)
{
    size_t rows = 0;
    size_t right = 0;
    for (size_t i = 0; i < table.count; ++i)
    {
        spec::Row const& row = table.rows[i];
        if (std::string_view(row.action).substr(0, 9) != "innervate")
            continue;
        ++rows;
        right += row.kind == spec::Kind::Cooldown && row.use == spec::CooldownUse::Recover && row.option.empty() &&
                         row.whenCount == 1 && row.when[0].atom == spec::Atom::Trigger &&
                         row.when[0].name == "innervate due"
                     ? 1
                     : 0;
    }
    return rows == 1 && right == 1;
}

// KC.225: Balance's Eclipse cycle. The two Proc rows read their Eclipse and carry the turn terms that record it;
// between Eclipses Wrath on its turn, then Starfire, then Wrath as the fallback; the one Innervate row
void TestBalanceEclipse()
{
    spec::TableView const table = druid::BalanceTable.View();
    auto const turn = [](spec::Row const& row, std::string_view name)
    { return row.whenCount == 1 && row.when[0].atom == spec::Atom::Trigger && row.when[0].name == name; };
    size_t solarProc = 0;
    size_t lunarProc = 0;
    size_t wrathTurn = table.count;
    size_t starfire = table.count;
    size_t wrath = table.count;
    for (size_t i = 0; i < table.count; ++i)
    {
        spec::Row const& row = table.rows[i];
        std::string const action(row.action);
        if (row.kind == spec::Kind::Proc && action == "wrath" && turn(row, "wrath eclipse turn"))
            ++solarProc;
        else if (row.kind == spec::Kind::Proc && action == "starfire" && turn(row, "starfire eclipse turn"))
            ++lunarProc;
        else if (row.kind == spec::Kind::Spender && action == "wrath" && turn(row, "wrath eclipse turn"))
            wrathTurn = std::min(wrathTurn, i);
        else if (row.kind == spec::Kind::Spender && action == "starfire" && row.whenCount == 0)
            starfire = std::min(starfire, i);
        else if (row.kind == spec::Kind::Spender && action == "wrath" && row.whenCount == 0 && i > starfire)
            wrath = std::min(wrath, i);
    }
    Check(solarProc == 1 && lunarProc == 1, "Balance's Eclipse Proc rows carry the turn terms that record the Eclipse");
    Check(wrathTurn < starfire && starfire < wrath && wrath < table.count,
          "Balance between Eclipses: Wrath on its turn, then Starfire, then Wrath as the fallback");
    Check(OneInnervateRow(table), "Balance's one Innervate row, due by the receiver rule");
    Check(OneInnervateRow(druid::CatTable.View()), "the cat's one Innervate row, due by the receiver rule");
}

// KC.220, KC.221: Restoration. One tree form row while grouped (the only Instead); Wild Growth one group row; Swiftmend
// at Critical and Low only; medium Rejuvenation, Nourish, Regrowth; almost full Rejuvenation (and the instant Healing
// Touch); the one Innervate row; Lifebloom a Renewal row on the tank at three stacks; the blankets Renewal rows on the
// party while grouped
void TestRestoLadder()
{
    using spec::HealScope;
    spec::TableView const table = druid::RestoTable.View();
    auto const grouped = [](spec::Row const& row)
    {
        for (uint8_t t = 0; t < row.whenCount; ++t)
            if (row.when[t].atom == spec::Atom::Grouped)
                return true;
        return false;
    };
    size_t tree = 0;
    size_t treeGrouped = 0;
    size_t instead = 0;
    size_t wildGroup = 0;
    size_t wildOther = 0;
    size_t swiftWrong = 0;
    size_t swift = 0;
    size_t lifebloom = 0;
    size_t blankets = 0;
    std::vector<std::string> medium;
    std::vector<std::string> almostFull;
    for (size_t i = 0; i < table.count; ++i)
    {
        spec::Row const& row = table.rows[i];
        std::string const action(row.action);
        if (!row.instead.empty() && !spec::IsHoldFirst(row) && action != "reach hold target")
            ++instead;
        if (row.kind == spec::Kind::Form && action == "tree form")
        {
            ++tree;
            treeGrouped += grouped(row) ? 1 : 0;
        }
        if (action == "wild growth on party")
            ++(row.kind == spec::Kind::Heal && row.scope == HealScope::Group ? wildGroup : wildOther);
        if (action == "swiftmend on party")
        {
            ++swift;
            swiftWrong += row.health == spec::HealthTier::Critical || row.health == spec::HealthTier::Low ? 0 : 1;
        }
        if (row.kind == spec::Kind::Heal && row.scope == HealScope::One && row.health == spec::HealthTier::Medium)
            medium.push_back(action);
        if (row.kind == spec::Kind::Heal && row.scope == HealScope::One && row.health == spec::HealthTier::AlmostFull &&
            row.whenCount == 0)
            almostFull.push_back(action);
        if (action == "lifebloom on main tank" && row.kind == spec::Kind::Renewal &&
            row.subject == spec::Subject::Tank && row.stacks == 3 && row.whenCount == 0)
            ++lifebloom;
        if ((action == "wild growth blanket" || action == "rejuvenation blanket") && row.kind == spec::Kind::Renewal &&
            row.subject == spec::Subject::Party && row.instead.empty() && grouped(row) && row.option == "blanketing")
            ++blankets;
    }
    Check(tree == 1 && treeGrouped == 1 && instead == 1,
          "Restoration: one tree form row while grouped, the only Instead");
    Check(wildGroup == 1 && wildOther == 0,
          "Restoration: Wild Growth one group-scope row, out of the single-target ladders");
    Check(swift == 2 && swiftWrong == 0, "Restoration: Swiftmend at Critical and Low only");
    Check(medium == std::vector<std::string>{"rejuvenation on party", "nourish on party", "regrowth on party"} &&
              almostFull == std::vector<std::string>{"rejuvenation on party"},
          "Restoration: medium Rejuvenation, Nourish, Regrowth; almost full Rejuvenation");
    Check(OneInnervateRow(table) && lifebloom == 1 && blankets == 2,
          "Restoration: one Innervate row, Lifebloom rolling on the tank, the blankets as party Renewal rows");
}

// CF.191, CF.192: every class table's freeing tools are Free rows with their masks and without Instead; the racials,
// Will of the Forsaken among them, in every table; the class tools in theirs
void TestFreeRows()
{
    using spec::Mechanic;
    std::map<std::string, uint64_t> const masks = {
        {"escape artist", spec::MechanicMask(Mechanic::Root, Mechanic::Snare)},
        {"every man for himself", spec::LOSS_OF_CONTROL_AND_MOVEMENT},
        {"pvp trinket", spec::LOSS_OF_CONTROL_AND_MOVEMENT},
        {"will of the forsaken", spec::MechanicMask(Mechanic::Fear, Mechanic::Sleep, Mechanic::Charm)},
        {"berserker rage", spec::MechanicMask(Mechanic::Fear, Mechanic::Sapped, Mechanic::Knockout)},
        {"heroic fury", spec::MechanicMask(Mechanic::Root)},
        {"blink back", spec::MechanicMask(Mechanic::Stun, Mechanic::Root)},
        {"hand of freedom", spec::MechanicMask(Mechanic::Root, Mechanic::Snare)},
        {"master's call", spec::MechanicMask(Mechanic::Root, Mechanic::Snare)},
        {"lichborne", spec::MechanicMask(Mechanic::Charm, Mechanic::Fear, Mechanic::Sleep)},
        {"reshift cat form", spec::MechanicMask(Mechanic::Root, Mechanic::Snare)},
        {"reshift bear form", spec::MechanicMask(Mechanic::Root, Mechanic::Snare)},
        {"reshift dire bear form", spec::MechanicMask(Mechanic::Root, Mechanic::Snare)},
        {"reshift moonkin form", spec::MechanicMask(Mechanic::Root, Mechanic::Snare)},
        {"reshift tree form", spec::MechanicMask(Mechanic::Root, Mechanic::Snare)}};
    std::vector<spec::TableView> const tables = RealTables();
    std::vector<std::string> wrong;
    std::map<std::string, size_t> tablesWith;
    for (spec::TableView const& table : tables)
    {
        std::set<std::string> seen;
        for (size_t i = 0; i < table.count; ++i)
        {
            spec::Row const& row = table.rows[i];
            if (row.kind != spec::Kind::MoveTool || row.purpose != spec::Purpose::Free)
                continue;
            std::string const action(row.action);
            auto const known = masks.find(action);
            if (known == masks.end() || known->second != row.frees || !row.instead.empty() ||
                !seen.insert(action).second)
                wrong.push_back(std::string(table.name) + ":" + action);
        }
        for (std::string const& action : seen)
            ++tablesWith[action];
    }
    Check(!tables.empty() && wrong.empty(), "every Free row is a known tool with its mask, once, without Instead" +
                                                (wrong.empty() ? std::string() : " (not: " + wrong.front() + ")"));
    size_t const all = tables.size();
    Check(tablesWith["escape artist"] == all && tablesWith["every man for himself"] == all &&
              tablesWith["will of the forsaken"] == all,
          "every class table holds the three freeing racials");
    Check(tablesWith["berserker rage"] == 3 && tablesWith["heroic fury"] == 1 && tablesWith["blink back"] == 4 &&
              tablesWith["hand of freedom"] == 4 && tablesWith["lichborne"] == 3,
          "the class tools: berserker rage in the three warrior tables, heroic fury in fury, blink in the four mage "
          "tables, hand of freedom in the four paladin tables, lichborne in the three death knight tables");
    Check(tablesWith["reshift cat form"] == 1 && tablesWith["reshift bear form"] == 1 &&
              tablesWith["reshift dire bear form"] == 1 && tablesWith["reshift moonkin form"] == 1 &&
              tablesWith["reshift tree form"] == 1,
          "the druid's reshift rows: cat in the cat table, bear and dire bear in the bear table, moonkin in Balance, "
          "tree in Restoration");
}

// KC.222: the druid's form taken again against a root or snare. Cat and bear rows only below 40 energy or rage (the
// bear's Bear Form row while Dire Bear Form is unknown), the moonkin row without a power term, each right after its
// table's Form rows (before a move tool a root wastes); Restoration has none
void TestDruidReshift()
{
    auto const below40 = [](spec::Row const& row)
    { return row.whenCount == 1 && row.when[0].atom == spec::Atom::PowerBelow && row.when[0].number == 40; };
    auto const find = [](spec::TableView const& table, std::string_view action)
    {
        for (size_t i = 0; i < table.count; ++i)
            if (table.rows[i].action == action)
                return i;
        return table.count;
    };
    spec::TableView const cat = druid::CatTable.View();
    spec::TableView const bear = druid::BearTable.View();
    spec::TableView const balance = druid::BalanceTable.View();
    spec::TableView const resto = druid::RestoTable.View();
    size_t const catRow = find(cat, "reshift cat form");
    size_t const direRow = find(bear, "reshift dire bear form");
    size_t const bearRow = find(bear, "reshift bear form");
    size_t const moonkinRow = find(balance, "reshift moonkin form");
    bool const placed = catRow < find(cat, "dash") && catRow > find(cat, "prowl") && direRow < bearRow &&
                        bearRow > find(bear, "bear form") && bearRow < find(bear, "dash") &&
                        moonkinRow == find(balance, "moonkin form") + 1;
    Check(catRow < cat.count && direRow < bear.count && bearRow < bear.count && moonkinRow < balance.count && placed,
          "the reshift rows follow their tables' Form rows, before the move tools");
    spec::Row const& bearReshift = bear.rows[std::min(bearRow, bear.count - 1)];
    Check(below40(cat.rows[std::min(catRow, cat.count - 1)]) && below40(bear.rows[std::min(direRow, bear.count - 1)]) &&
              below40(bearReshift) && bearReshift.needCount == 1 && bearReshift.needs[0].need == spec::Need::NotKnows &&
              bearReshift.needs[0].spell == "dire bear form",
          "cat and bear reshift rows only below 40 energy or rage; Bear Form's while Dire Bear Form is unknown");
    Check(balance.rows[std::min(moonkinRow, balance.count - 1)].whenCount == 0,
          "the moonkin's reshift row has no power term");
    // pvp-2 VZ7: heals work rooted, so Restoration takes its form again only to walk away
    size_t const treeRow = find(resto, "reshift tree form");
    Check(treeRow < resto.count && resto.rows[std::min(treeRow, resto.count - 1)].awayOnly && !cat.rows[0].awayOnly &&
              !balance.rows[std::min(moonkinRow, balance.count - 1)].awayOnly,
          "Restoration's reshift row frees only to walk away");
}
// CF17e (CF.216, CF.218, CF.221): over the 34 class tables, no Cooldown row of use Damage carries Instead (the rule
// owns every one; the rows of other uses may), and every table holds the racial damage rows once, in the Rotation band;
// the death knight tables add the runic power Arcane Torrent, no other table has a row of it
void TestCooldownRows()
{
    std::vector<spec::TableView> const tables = RealTables();
    std::vector<std::string> insteadRows;
    std::vector<std::string> racialFaults;
    for (size_t t = 0; t < tables.size(); ++t)
    {
        spec::TableView const& table = tables[t];
        size_t bloodFury = 0;
        size_t berserking = 0;
        size_t torrent = 0;
        bool rotation = true;
        for (size_t i = 0; i < table.count; ++i)
        {
            spec::Row const& row = table.rows[i];
            if (row.kind != spec::Kind::Cooldown || row.use != spec::CooldownUse::Damage)
                continue;
            std::string const action(row.action);
            if (!row.instead.empty())
                insteadRows.push_back(std::string(table.name) + ":" + action);
            if (action == "blood fury" || action == "berserking" || action == "arcane torrent")
                rotation = rotation && spec::BandOf(row.kind) == spec::Band::Rotation;
            bloodFury += action == "blood fury";
            berserking += action == "berserking";
            torrent += action == "arcane torrent";
        }
        size_t const knight = t < 3;  // RealTables lists the three death knight tables first (two tables share a name)
        if (bloodFury != 1 || berserking != 1 || !rotation || torrent != knight)
            racialFaults.push_back(std::string(table.name));
    }
    Check(!tables.empty() && insteadRows.empty(),
          "no Cooldown row of use Damage carries Instead in any class table" +
              (insteadRows.empty() ? std::string() : " (not: " + insteadRows.front() + ")"));
    Check(!tables.empty() && racialFaults.empty(),
          "every class table holds Blood Fury and Berserking once as Damage rows in the Rotation band, the death "
          "knight tables the runic Arcane Torrent too" +
              (racialFaults.empty() ? std::string() : " (not: " + racialFaults.front() + ")"));
}

// CF16b1 (CF.253): the six threat sheds are Shed rows and the two redirects Redirect rows in the class tables, none
// left a Defensive or a Cooldown, none on an Instead trigger; only Feign Death has Defensive rows beside its Shed row,
// one per hunter table (KC.77); Intimidation stays a Cooldown of use Threat (CF19b's); the kind words
void TestShedRedirectRows()
{
    std::vector<spec::TableView> const tables = RealTables();
    std::map<std::string, size_t> shed;
    std::map<std::string, size_t> redirect;
    std::vector<std::string> faults;
    bool intimidation = false;
    for (spec::TableView const& table : tables)
        for (size_t i = 0; i < table.count; ++i)
        {
            spec::Row const& row = table.rows[i];
            std::string const action(row.action);
            bool const isShed = action == "cower" || action == "feign death" || action == "invisibility" ||
                                action == "fade" || action == "vanish" || action == "soulshatter";
            bool const isRedirect =
                action == "misdirection on main tank" || action == "tricks of the trade on main tank";
            // Feign Death's Defensive rows are TestHunterFeign's; Vanish has one for a second opening on a player, and
            // its flight row is TestSavers'
            if (isShed && !((action == "feign death" || action == "vanish") && row.kind == spec::Kind::Defensive) &&
                !(action == "vanish" && row.kind == spec::Kind::MoveTool))
            {
                ++shed[action];
                if (row.kind != spec::Kind::Shed || !row.instead.empty() ||
                    spec::BandOf(row.kind) != spec::Band::Survive)
                    faults.push_back(std::string(table.name) + ":" + action);
            }
            if (isRedirect)
            {
                ++redirect[action];
                if (row.kind != spec::Kind::Redirect || !row.instead.empty() ||
                    spec::BandOf(row.kind) != spec::Band::Rotation)
                    faults.push_back(std::string(table.name) + ":" + action);
            }
            if (action == "intimidation")
                intimidation = row.kind == spec::Kind::Cooldown && row.use == spec::CooldownUse::Threat;
        }
    Check(shed.size() == 6 && shed["feign death"] == 3 && redirect.size() == 2 && faults.empty(),
          "the six sheds are Shed rows and the two redirects Redirect rows in every table, no Instead" +
              (faults.empty() ? std::string() : " (not: " + faults.front() + ")"));
    Check(intimidation, "Intimidation is still a Cooldown row of use Threat (CF19b's)");
    Check(spec::KIND_WORDS.size() == 20 && spec::KindWord(spec::Kind::Shed) == "shed" &&
              spec::KindWord(spec::Kind::Redirect) == "redirect" && spec::KindWord(spec::Kind::Taunt) == "taunt",
          "the kind words: twenty, shed and redirect last");
}

}  // namespace

// CF.250: the threat hold's class of an action over the real tables, the function the multiplier calls
void TestThreatHold()
{
    ThreatRules::ActionHold const lifebloom = ThreatRules::Classify(druid::RestoTable.View(), "lifebloom on main tank");
    Check(!lifebloom.byTarget && !lifebloom.byAnyEnemy, "a Renewal row on the tank (resto's Lifebloom) is free");
    ThreatRules::ActionHold const shred = ThreatRules::Classify(druid::CatTable.View(), "shred");
    Check(shred.byTarget && !shred.byAnyEnemy, "a Proc row on the target (cat's shred) is held by its target");
    ThreatRules::ActionHold const spree = ThreatRules::Classify(rogue::CombatTable.View(), "killing spree");
    Check(spree.byTarget && !spree.byAnyEnemy, "a damage cooldown (killing spree) is held by its target");
    ThreatRules::ActionHold const strike = ThreatRules::Classify(mage::FireTable.View(), "flamestrike");
    Check(strike.byTarget && strike.byAnyEnemy, "an Aoe row and a Proc row on one action: held by both");
    ThreatRules::ActionHold const none = ThreatRules::Classify(druid::CatTable.View(), "no such action");
    Check(!none.byTarget && !none.byAnyEnemy, "an action no row names is free");
}

// KC5a-8 (KC.23): a Relieve row resolves to the relieve trigger and a Cc row to `cc target`; an Instead row keeps its
// registered trigger; over the class tables the six relieve rows are Control rows of use Relieve without Instead, no
// row keeps an absorbed relieve trigger, and every relieve row is one of the seven tools (the long heals yield to them)
void TestRelieveUse()
{
    using RelieveRowRules::ControlRule;
    using RelieveRowRules::RuleOf;
    spec::Row const hamstring = spec::Control("hamstring", spec::ControlUse::Relieve);
    Check(RuleOf(hamstring) == ControlRule::RelieveTarget && RelieveRowRules::IsRelieveRow(hamstring),
          "relieve: a Relieve row resolves to the relieve trigger");
    Check(RuleOf(spec::Control("polymorph")) == ControlRule::CcTarget &&
              !RelieveRowRules::IsRelieveRow(spec::Control("polymorph")),
          "relieve: a Cc row resolves to cc target");
    Check(RuleOf(spec::Control("hamstring").Instead("fleeing in reach")) == ControlRule::None &&
              RuleOf(spec::Control("hamstring", spec::ControlUse::Relieve).Instead("fleeing in reach")) ==
                  ControlRule::None &&
              RuleOf(spec::Spender("hamstring")) == ControlRule::None,
          "relieve: an Instead row and a row of another kind keep their own trigger");

    std::set<std::string> const absorbed = {"hamstring", "concussion blow", "shockwave on snare target",
                                            "concussive shot on snare target", "hammer of justice on snare target"};
    std::set<std::string> const tools = {"hamstring",
                                         "concussion blow",
                                         "shockwave on snare target",
                                         "concussive shot",
                                         "chains of ice",
                                         "hammer of justice on snare target",
                                         "kidney shot on snare target"};
    std::vector<std::string> bad;
    std::map<spec::Row const*, std::set<std::string>> relieveIn;  // by table: two tables may share a name
    for (spec::TableView const& table : RealTables())
        for (size_t i = 0; i < table.count; ++i)
        {
            spec::Row const& row = table.rows[i];
            if (!row.instead.empty() && absorbed.count(std::string(row.instead)))
                bad.push_back(std::string(table.name) + ":" + std::string(row.action) + " keeps " +
                              std::string(row.instead));
            if (RelieveRowRules::IsRelieveRow(row))
            {
                relieveIn[table.rows].insert(std::string(row.action));
                if (!tools.count(std::string(row.action)))
                    bad.push_back(std::string(table.name) + ":" + std::string(row.action) + " is no relieve tool");
            }
        }
    for (std::string const& line : bad)
        std::printf("  %s\n", line.c_str());
    Check(bad.empty(), "relieve: no row keeps an absorbed relieve trigger, every relieve row is a relieve tool");
    auto const has = [&](spec::TableView const& table, std::string const& action)
    { return relieveIn[table.rows].count(action) > 0; };
    Check(has(warrior::ArmsTable.View(), "hamstring") && !has(warrior::ArmsTable.View(), "shockwave on snare target") &&
              has(warrior::FuryTable.View(), "hamstring") && has(warrior::ProtectionTable.View(), "concussion blow") &&
              has(warrior::ProtectionTable.View(), "shockwave on snare target"),
          "relieve: arms hamstring (no shockwave, Protection's talent), fury hamstring, prot concussion blow and "
          "shockwave");
    Check(has(paladin::RetributionTable.View(), "hammer of justice on snare target") &&
              has(paladin::ProtectionTable.View(), "hammer of justice on snare target") &&
              has(paladin::HolyTable.View(), "hammer of justice on snare target"),
          "relieve: the paladin tables' hammer of justice");
    Check(has(hunter::BeastMasteryTable.View(), "concussive shot") &&
              has(hunter::MarksmanshipTable.View(), "concussive shot") &&
              has(hunter::SurvivalTable.View(), "concussive shot"),
          "relieve: the hunter tables' concussive shot");
    Check(has(rogue::AssassinationTable.View(), "kidney shot on snare target") &&
              has(rogue::CombatTable.View(), "kidney shot on snare target") &&
              has(rogue::SubtletyTable.View(), "kidney shot on snare target"),
          "relieve: the rogue tables' kidney shot");
    Check(has(deathknight::FrostTable.View(), "chains of ice") &&
              has(deathknight::UnholyTable.View(), "chains of ice") &&
              !has(deathknight::BloodTable.View(), "chains of ice"),
          "relieve: Frost's and Unholy's chains of ice, not the Blood tank's");

    RelieveRowRules::mutant = RelieveRowRules::Mutant::RelieveAsCc;
    bool const caught = RuleOf(hamstring) == ControlRule::CcTarget;
    RelieveRowRules::mutant = RelieveRowRules::Mutant::None;
    Check(caught, "mutant RelieveAsCc (hamstring waits for a crowd-control pick) is caught");
    Check(RuleOf(hamstring) == ControlRule::RelieveTarget, "with the mutant off the relieve use holds again");
}

// KC16e-2 (KC.206, KC.207): the Subtlety table. The dance's stealth abilities are Rotation rows stated on its aura,
// above the dance at 80 energy and the builders; Shadowstep closes before Sprint; Hemorrhage builds, Sinister Strike
// only while Hemorrhage is unknown. Mutants (the dance rows without the Has term, Sprint above Shadowstep) are caught
void TestRogueSubtlety()
{
    spec::TableView const table = rogue::SubtletyTable.View();
    // a row of the action and kind on its kind's rule (an Instead row, as the flag carrier's Sprint, is another row)
    auto const index = [](spec::TableView const& view, std::string_view action, spec::Kind kind)
    {
        for (size_t i = 0; i < view.count; ++i)
            if (view.rows[i].action == action && view.rows[i].kind == kind && view.rows[i].instead.empty())
                return static_cast<int>(i);
        return -1;
    };
    auto const hasTerm = [](spec::Row const& row, spec::Atom atom, std::string_view name, uint32_t number)
    {
        for (uint8_t i = 0; i < row.whenCount; ++i)
            if (row.when[i].atom == atom && row.when[i].name == name && (number == 0 || row.when[i].number == number))
                return true;
        return false;
    };
    auto const danceRowsHold = [&](spec::TableView const& view)
    {
        int const premeditation = index(view, "premeditation", spec::Kind::Builder);
        int const ambush = index(view, "ambush", spec::Kind::Builder);
        int const dance = index(view, "shadow dance", spec::Kind::Cooldown);
        int const hemorrhage = index(view, "hemorrhage", spec::Kind::Builder);
        return premeditation >= 0 && ambush > premeditation && dance > ambush && hemorrhage > dance &&
               hasTerm(view.rows[premeditation], spec::Atom::Has, "shadow dance", 0) &&
               hasTerm(view.rows[ambush], spec::Atom::Has, "shadow dance", 0) &&
               hasTerm(view.rows[dance], spec::Atom::PowerAtLeast, {}, 80) &&
               hasTerm(view.rows[dance], spec::Atom::Trigger, "behind target", 0);
    };
    auto const stepBeforeSprint = [&](spec::TableView const& view)
    {
        int const step = index(view, "shadowstep", spec::Kind::MoveTool);
        int const sprint = index(view, "sprint", spec::Kind::MoveTool);
        return step >= 0 && sprint > step && view.rows[step].purpose == spec::Purpose::Close;
    };
    Check(std::string_view(table.name) == "subtlety" && table.role == spec::Role::Melee, "subtlety: name and role");
    Check(danceRowsHold(table),
          "subtlety: Premeditation and Ambush under the dance's aura, then the dance at 80 from behind");
    Check(stepBeforeSprint(table), "subtlety: Shadowstep is the Close tool above Sprint");
    int const sinister = index(table, "sinister strike", spec::Kind::Builder);
    Check(sinister > index(table, "hemorrhage", spec::Kind::Builder) && table.rows[sinister].needCount == 1 &&
              table.rows[sinister].needs[0].need == spec::Need::NotKnows &&
              table.rows[sinister].needs[0].spell == "hemorrhage",
          "subtlety: Sinister Strike below Hemorrhage, only while Hemorrhage is unknown");
    Check(index(table, "preparation", spec::Kind::Cooldown) >= 0 &&
              table.rows[index(table, "preparation", spec::Kind::Cooldown)].use == spec::CooldownUse::Reset,
          "subtlety: Preparation is a Reset cooldown");

    static constexpr auto noHas =
        spec::Rows(spec::Builder("premeditation"), spec::Builder("ambush"),
                   spec::Cooldown("shadow dance", spec::CooldownUse::Damage).When(spec::PowerAtLeast(80)),
                   spec::Builder("hemorrhage"));
    Check(!danceRowsHold(spec::TableView{"mutant", spec::Role::Melee, 0, noHas.rows.data(), noHas.rows.size()}),
          "mutant: dance rows without the aura term are caught");
    static constexpr auto noBehind =
        spec::Rows(spec::Builder("premeditation").When(spec::Has("shadow dance")),
                   spec::Builder("ambush").When(spec::Has("shadow dance")),
                   spec::Cooldown("shadow dance", spec::CooldownUse::Damage).When(spec::PowerAtLeast(80)),
                   spec::Builder("hemorrhage"));
    Check(!danceRowsHold(spec::TableView{"mutant", spec::Role::Melee, 0, noBehind.rows.data(), noBehind.rows.size()}),
          "mutant: a dance without the position term is caught");
    static constexpr auto sprintFirst =
        spec::Rows(rogue::SprintRow, spec::MoveTool("shadowstep", spec::Purpose::Close));
    Check(!stepBeforeSprint(
              spec::TableView{"mutant", spec::Role::Melee, 0, sprintFirst.rows.data(), sprintFirst.rows.size()}),
          "mutant: Sprint above Shadowstep is caught");
}

// KC16e-4: the utility rows. Tricks of the Trade on a damage dealer stands in every rogue table below the tank's
// Redirect row, a grouped Damage cooldown; Dismantle is a Medium Defensive row. Mutants (the dps row above the tank's,
// no grouped term) are caught
void TestRogueUtility()
{
    auto const index = [](spec::TableView const& view, std::string_view action, spec::Kind kind)
    {
        for (size_t i = 0; i < view.count; ++i)
            if (view.rows[i].action == action && view.rows[i].kind == kind)
                return static_cast<int>(i);
        return -1;
    };
    auto const tricksOk = [&](spec::TableView const& view)
    {
        int const tank = index(view, "tricks of the trade on main tank", spec::Kind::Redirect);
        int const dps = index(view, "tricks of the trade on dps", spec::Kind::Cooldown);
        if (tank < 0 || dps <= tank)
            return false;
        spec::Row const& row = view.rows[dps];
        return row.use == spec::CooldownUse::Damage && row.whenCount == 1 && row.when[0].atom == spec::Atom::Grouped;
    };
    auto const dismantleOk = [&](spec::TableView const& view)
    {
        int const at = index(view, "dismantle", spec::Kind::Defensive);
        return at >= 0 && view.rows[at].health == spec::HealthTier::Medium;
    };
    spec::TableView const views[] = {rogue::AssassinationTable.View(), rogue::CombatTable.View(),
                                     rogue::SubtletyTable.View()};
    for (spec::TableView const& view : views)
    {
        Check(tricksOk(view), std::string(view.name) + ": Tricks on a damage dealer below the tank's, grouped");
        Check(dismantleOk(view), std::string(view.name) + ": Dismantle is a Medium Defensive row");
        // pvp-2 VZ10: at critical health everywhere, in arenas at low health already
        auto const cloak = [&view](spec::HealthTier tier, bool small)
        {
            return std::count_if(view.rows, view.rows + view.count,
                                 [&](spec::Row const& row)
                                 {
                                     return row.action == "cloak of shadows" && row.kind == spec::Kind::Defensive &&
                                            row.health == tier && spec::IsSmallDefence(row) == small;
                                 }) == 1;
        };
        Check(cloak(spec::HealthTier::Critical, false) && cloak(spec::HealthTier::Low, true),
              std::string(view.name) + ": Cloak of Shadows critical, and low as a small defence");
    }
    static constexpr auto dpsFirst =
        spec::Rows(spec::Cooldown("tricks of the trade on dps", spec::CooldownUse::Damage).When(spec::Grouped()),
                   spec::Redirect("tricks of the trade on main tank"));
    Check(!tricksOk(spec::TableView{"mutant", spec::Role::Melee, 0, dpsFirst.rows.data(), dpsFirst.rows.size()}),
          "mutant: the dps Tricks above the tank's is caught");
    static constexpr auto ungrouped =
        spec::Rows(spec::Redirect("tricks of the trade on main tank"),
                   spec::Cooldown("tricks of the trade on dps", spec::CooldownUse::Damage));
    Check(!tricksOk(spec::TableView{"mutant", spec::Role::Melee, 0, ungrouped.rows.data(), ungrouped.rows.size()}),
          "mutant: the dps Tricks without the grouped term is caught");
}

// Survival VR11: what answers danger stands in the tables of every class: a Defensive row on the bot itself, and for a
// class that can save a member that row too. A tool of one tree is asked in that tree's table only
void TestSurvivalTools()
{
    struct Tool
    {
        spec::TableView view;
        std::string_view action;
        spec::Kind kind;
    };
    auto const has = [](spec::TableView const& view, std::string_view action, spec::Kind kind)
    {
        return std::any_of(view.rows, view.rows + view.count,
                           [&](spec::Row const& row) { return row.action == action && row.kind == kind; });
    };
    constexpr spec::Kind self = spec::Kind::Defensive;
    constexpr spec::Kind mate = spec::Kind::Heal;
    std::vector<Tool> tools;
    auto const all = [&tools](std::initializer_list<spec::TableView> views,
                              std::initializer_list<std::pair<std::string_view, spec::Kind>> actions)
    {
        for (spec::TableView const& view : views)
            for (auto const& [action, kind] : actions)
                tools.push_back({view, action, kind});
    };
    all({deathknight::BloodTable.View(), deathknight::FrostTable.View(), deathknight::UnholyTable.View()},
        {{"icebound fortitude", self}, {"death pact", self}, {"anti-magic shell", self}});
    all({deathknight::BloodTable.View()}, {{"vampiric blood", self}, {"rune tap", self}});
    all({deathknight::UnholyTable.View()}, {{"anti-magic zone", self}});
    all({druid::BalanceTable.View(), druid::BearTable.View(), druid::CatTable.View(), druid::RestoTable.View()},
        {{"barkskin", self}});
    all({hunter::BeastMasteryTable.View(), hunter::MarksmanshipTable.View(), hunter::SurvivalTable.View()},
        {{"deterrence", self}, {"feign death", self}});
    all({mage::ArcaneTable.View(), mage::FireTable.View(), mage::FrostTable.View()},
        {{"ice block", self}, {"mana shield", self}});
    all({paladin::HolyTable.View(), paladin::ProtectionTable.View(), paladin::RetributionTable.View()},
        {{"divine shield", self},
         {"divine protection", self},
         {"hand of protection on party", mate},
         {"hand of sacrifice on party", mate}});
    all({priest::DiscTable.View(), priest::HolyHealTable.View(), priest::ShadowTable.View()},
        {{"desperate prayer", self}, {"psychic scream", self}});
    all({priest::DiscTable.View()}, {{"pain suppression", self}, {"pain suppression on party", mate}});
    all({priest::HolyHealTable.View()}, {{"guardian spirit on party", mate}});
    all({priest::ShadowTable.View()}, {{"dispersion", self}});
    all({rogue::AssassinationTable.View(), rogue::CombatTable.View(), rogue::SubtletyTable.View()},
        {{"evasion", self}, {"cloak of shadows", self}, {"vanish", self}});
    all({shaman::ElementalTable.View(), shaman::EnhancementTable.View(), shaman::RestoTable.View()},
        {{"stoneclaw totem", self}});
    all({shaman::EnhancementTable.View()}, {{"shamanistic rage", self}});
    all({warlock::AfflictionTable.View(), warlock::DemonologyTable.View(), warlock::DestructionTable.View()},
        {{"death coil", self}, {"sacrifice", self}, {"howl of terror", self}});
    all({warrior::ArmsTable.View(), warrior::FuryTable.View()}, {{"retaliation", self}});
    all({warrior::ProtectionTable.View()}, {{"shield wall", self}, {"last stand", self}});
    for (Tool const& tool : tools)
        Check(has(tool.view, tool.action, tool.kind),
              std::string(tool.view.name) + ": " + std::string(tool.action) + " answers danger");
}

// KC16e-3 (KC.209): the Sap opener heads every rogue table's openers (the stealth set's interrupting Cheap Shot, a
// reaction to a cast, stays above it); its pick is a creature the bot may attack out of combat, of a sappable type, not
// held, not the target, within the assistance radius of the target; the row is due only while the target does not fight
// the bot. Mutants (the pick without the combat or the radius term, the Sap below Garrote) are caught
bool HoldsFirst(spec::TableView const& table, std::vector<std::string_view> const& tools);

void TestRogueSap()
{
    using rogue::SapRules::Joins;
    using rogue::SapRules::Near;
    // the Sap row is the first Opener row that answers no cast (the kick triggers' Cheap Shot rows)
    auto const sapFirst = [](spec::TableView const& view)
    {
        for (size_t i = 0; i < view.count; ++i)
        {
            spec::Row const& row = view.rows[i];
            if (row.kind != spec::Kind::Opener || !row.instead.empty())
                continue;
            bool kick = false;
            for (uint8_t t = 0; t < row.whenCount; ++t)
                kick = kick || (row.when[t].atom == spec::Atom::Trigger &&
                                (row.when[t].name == "kick" || row.when[t].name == "kick on enemy healer" ||
                                 row.when[t].name == "opening stun"));
            if (!kick)
                return row.action == "sap" && row.whenCount == 0;
        }
        return false;
    };
    Check(sapFirst(rogue::AssassinationTable.View()) && sapFirst(rogue::CombatTable.View()) &&
              sapFirst(rogue::SubtletyTable.View()),
          "sap: the first opener of the assassin, combat and subtlety tables");
    Check(HoldsFirst(rogue::AssassinationTable.View(), {"sap"}) && HoldsFirst(rogue::CombatTable.View(), {"sap"}) &&
              HoldsFirst(rogue::SubtletyTable.View(), {"sap"}),
          "sap: the promised one is sapped above every strike");
    // class matchups VM11: on a player the stun takes the points before Slice and Dice, and a cat stuns before it bites
    auto const before =
        [](spec::TableView const& view, std::string_view first, std::string_view trigger, std::string_view second)
    {
        for (size_t i = 0; i < view.count; ++i)
        {
            spec::Row const& row = view.rows[i];
            if (row.action == second)
                return false;
            if (row.action == first && row.whenCount == 1 && row.when[0].name == trigger)
                return true;
        }
        return false;
    };
    for (spec::TableView const& view :
         {rogue::AssassinationTable.View(), rogue::CombatTable.View(), rogue::SubtletyTable.View()})
        Check(before(view, "kidney shot", "finishing stun", "slice and dice"),
              std::string("player points: the stun before Slice and Dice, ") + std::string(view.name));
    Check(before(druid::CatTable.View(), "pounce", "opening stun", "ravage"), "a cat's stunning opener comes first");
    static constexpr auto sapBelow =
        spec::Rows(spec::Opener("garrote").When(spec::PowerAtLeast(60)), spec::Opener("sap"), spec::Opener("ambush"));
    Check(!sapFirst(spec::TableView{"mutant", spec::Role::Melee, 0, sapBelow.rows.data(), sapBelow.rows.size()}),
          "mutant: the Sap below Garrote is caught");

    float const radius = 10.0f;
    Near add;
    add.creature = add.alive = add.enemy = add.sappable = true;
    add.toTarget = 6.0f;
    Check(Joins(add, radius), "sap: an enemy sappable creature 6 yd from the target, out of combat, joins");
    auto const without = [&](auto change)
    {
        Near unit = add;
        change(unit);
        return !Joins(unit, radius);
    };
    Check(without([](Near& u) { u.creature = false; }) && without([](Near& u) { u.alive = false; }) &&
              without([](Near& u) { u.enemy = false; }) && without([](Near& u) { u.fighting = true; }) &&
              without([](Near& u) { u.held = true; }) && without([](Near& u) { u.sappable = false; }) &&
              without([](Near& u) { u.isTarget = true; }) && without([](Near& u) { u.toTarget = 10.5f; }),
          "sap: a player, the dead, a friend of the bot, a fighter, one held, an unsappable type, the target, one "
          "beyond the "
          "radius are no pick");
    Near edge = add;
    edge.toTarget = 10.0f;
    Check(Joins(edge, radius), "sap: the radius's edge joins");
    Check(rogue::SapRules::Due(false) && !rogue::SapRules::Due(true),
          "sap: due before the pull, not once the target fights the bot");

    Near fighter = add;
    fighter.fighting = true;
    Near distant = add;
    distant.toTarget = 25.0f;
    rogue::SapRules::mutant = rogue::SapRules::Mutant::NoCombatTerm;
    bool const combatCaught = Joins(fighter, radius);
    rogue::SapRules::mutant = rogue::SapRules::Mutant::NoRadiusTerm;
    bool const radiusCaught = Joins(distant, radius);
    rogue::SapRules::mutant = rogue::SapRules::Mutant::None;
    Check(combatCaught && radiusCaught, "mutants NoCombatTerm and NoRadiusTerm pick what the rules refuse");
    Check(!Joins(fighter, radius) && !Joins(distant, radius),
          "with the mutants off the fighter and the distant one stay out");
}

// KC12b-1 (KC.43, KC.45): the atoms TargetUnheld (the current target neither frozen nor rooted, the flee trigger's
// reading) and Unattacked (the bot's attacker count is 0); their reading through the pure functions the row trigger
// asks; the mage's chain after Frost Nova in the real tables
bool HasTerm(spec::Row const& row, spec::Atom atom)
{
    for (uint8_t t = 0; t < row.whenCount; ++t)
        if (row.when[t].atom == atom)
            return true;
    return false;
}

void TestHeldAndUnattacked()
{
    spec::Term const unheld = spec::TargetUnheld();
    spec::Term const unattacked = spec::Unattacked();
    Check(unheld.atom == spec::Atom::TargetUnheld && unheld.name.empty() && !spec::TermNeedsName(unheld.atom),
          "TargetUnheld is a nameless term");
    Check(unattacked.atom == spec::Atom::Unattacked && unattacked.name.empty() && !spec::TermNeedsName(unattacked.atom),
          "Unattacked is a nameless term");

    spec::Row const three = spec::MoveTool("blink back", spec::Purpose::Escape)
                                .When(spec::Trigger("no firestarter strategy"), unheld, spec::Attackers(1));
    Check(three.whenCount == 3 && spec::CheckRow(three) == spec::Fault::None,
          "a row of three terms with TargetUnheld passes the row check");
    spec::Row const five = three.When(unattacked, spec::Solo());
    Check(spec::CheckRow(five) == spec::Fault::TooManyTerms, "a fifth term is TooManyTerms");
    Check(spec::CheckRow(spec::Recover("evocation", spec::ManaTier::Low).When(unattacked)) == spec::Fault::None,
          "a Recover row with Unattacked passes the row check");

    Check(spec::UnheldTermHolds(true, false, false), "TargetUnheld holds on a free target");
    Check(!spec::UnheldTermHolds(true, true, false) && !spec::UnheldTermHolds(true, false, true) &&
              !spec::UnheldTermHolds(true, true, true),
          "TargetUnheld fails on a frozen or a rooted target");
    Check(!spec::UnheldTermHolds(false, false, false), "TargetUnheld fails without a target");
    Check(spec::AttackerTermHolds(unattacked, 0) && !spec::AttackerTermHolds(unattacked, 1) &&
              !spec::AttackerTermHolds(unattacked, 3),
          "Unattacked holds on 0 attackers only");
    Check(!spec::AttackerTermHolds(spec::Attackers(1), 0) && spec::AttackerTermHolds(spec::Attackers(1), 1) &&
              spec::AttackerTermHolds(spec::Attackers(2), 3) && !spec::AttackerTermHolds(spec::Attackers(2), 1),
          "Attackers(n) still holds at n attackers or more");

    // The chain (KC.43): Nova, then (Fire and Frostfire) Dragon's Breath and Blast Wave, Cone of Cold and Blink as
    // escape rows that read TargetUnheld; Frost keeps Blink's term and no escape Cone
    auto const escape = [](spec::TableView const& table, std::string const& action)
    {
        for (size_t i = 0; i < table.count; ++i)
            if (table.rows[i].kind == spec::Kind::MoveTool && table.rows[i].purpose == spec::Purpose::Escape &&
                table.rows[i].instead.empty() && table.rows[i].action == action)
                return static_cast<int>(i);
        return -1;
    };
    auto const unheldAt = [](spec::TableView const& table, int i)
    { return i >= 0 && HasTerm(table.rows[i], spec::Atom::TargetUnheld); };
    for (spec::TableView const& table : {mage::ArcaneTable.View(), mage::FireTable.View(), mage::FrostfireTable.View()})
    {
        int const nova = escape(table, "frost nova");
        int const cone = escape(table, "cone of cold");
        int const blink = escape(table, "blink back");
        bool const fire = table.name != "arcane";
        int const breath = escape(table, "dragon's breath");
        int const wave = escape(table, "blast wave");
        bool const order = nova >= 0 && nova < cone && cone < blink && (!fire || (nova < breath && wave < cone));
        bool const terms = nova >= 0 && !HasTerm(table.rows[nova], spec::Atom::TargetUnheld) && unheldAt(table, cone) &&
                           unheldAt(table, blink) && (!fire || (unheldAt(table, breath) && unheldAt(table, wave)));
        Check(order && terms, std::string(table.name) + ": Nova, then the escape rows at a free target, Cone first");
    }
    spec::TableView const frost = mage::FrostTable.View();
    Check(escape(frost, "cone of cold") < 0 && unheldAt(frost, escape(frost, "blink back")),
          "frost: Blink reads TargetUnheld, Cone of Cold stays an area row");
}

// KC12c-3 (KC.48): the Arcane Blast phase in the real Arcane table. A model walks its Arcane Missiles and Arcane Blast
// rows in order as SpecRowTrigger reads them: a Proc row only on its proc, the NotKnows requirement, Has with a stack
// count (that many stacks or more, PlayerbotAI::GetAura's checkStack) and PowerBelow on the mana percent; a term the
// model does not know fails the row, so a new term shows here. Above the 40 % line Blast at any stack count, below it
// four stacks go to Missiles and fewer to Blast
struct BlastState
{
    uint32_t mana = 100;
    uint32_t stacks = 0;
    bool barrage = false;
    bool blastKnown = true;
};

std::string_view FirstBlastPhaseSpell(spec::TableView const& table, BlastState const& state)
{
    for (size_t i = 0; i < table.count; ++i)
    {
        spec::Row const& row = table.rows[i];
        bool const spell = row.action == "arcane missiles" || row.action == "arcane blast";
        if (!spell || (row.kind != spec::Kind::Spender && row.kind != spec::Kind::Proc))
            continue;
        bool holds = (row.action != "arcane blast" || state.blastKnown) &&
                     (row.kind != spec::Kind::Proc || (row.effect == "missile barrage" && state.barrage));
        for (uint8_t n = 0; n < row.needCount; ++n)
            holds = holds && row.needs[n].need == spec::Need::NotKnows && row.needs[n].spell == "arcane blast" &&
                    !state.blastKnown;
        for (uint8_t t = 0; t < row.whenCount; ++t)
        {
            spec::Term const& term = row.when[t];
            if (term.atom == spec::Atom::Has && term.name == "arcane blast")
                holds = holds && state.stacks >= std::max<uint32_t>(term.number, 1);
            else if (term.atom == spec::Atom::PowerBelow)
                holds = holds && state.mana < term.number;
            else
                holds = false;
        }
        if (holds)
            return row.action;
    }
    return {};
}

// Class matchups VM10: against a player the short spells stand before the long filler, and no other row of the kind
// asks for a player, so that a creature gets the old order
void TestShortSpellsAtPlayers()
{
    auto const place = [](spec::TableView const& table, std::string_view action, bool player)
    {
        for (size_t i = 0; i < table.count; ++i)
        {
            spec::Row const& row = table.rows[i];
            bool const attack = row.kind == spec::Kind::Spender || row.kind == spec::Kind::Proc;
            if (attack && row.action == action && HasTerm(row, spec::Atom::TargetIsPlayer) == player)
                return static_cast<int>(i);
        }
        return -1;
    };
    spec::TableView const arcane = mage::ArcaneTable.View();
    int const barrage = place(arcane, "arcane barrage", true);
    int const missiles = place(arcane, "arcane missiles", true);
    int const blast = place(arcane, "arcane blast", false);
    Check(barrage >= 0 && barrage < missiles && missiles < blast && blast < place(arcane, "arcane barrage", false),
          "arcane: Barrage and Missiles before Blast at a player, Blast before Barrage at a creature");
    spec::TableView const fire = mage::FireTable.View();
    int const scorch = place(fire, "scorch", true);
    Check(scorch >= 0 && scorch < place(fire, "fireball", false), "fire: Scorch before Fireball at a player");
}

void TestArcaneBlastPhase()
{
    spec::TableView const arcane = mage::ArcaneTable.View();
    auto const first = [&](uint32_t mana, uint32_t stacks, bool barrage = false, bool known = true)
    { return std::string(FirstBlastPhaseSpell(arcane, BlastState{mana, stacks, barrage, known})); };
    Check(first(100, 0) == "arcane blast" && first(100, 4) == "arcane blast" && first(50, 4) == "arcane blast",
          "arcane: above the 40 % line Blast at any stack count");
    Check(first(40, 4) == "arcane blast", "arcane: at 40 % mana four stacks still take Blast (the line is below 40)");
    Check(first(39, 4) == "arcane missiles" && first(10, 4) == "arcane missiles",
          "arcane: below the 40 % line four stacks are released by Missiles");
    Check(first(30, 0) == "arcane blast" && first(30, 3) == "arcane blast",
          "arcane: below the line fewer than four stacks take Blast");
    Check(first(100, 4, true) == "arcane missiles" && first(100, 3, true) == "arcane blast",
          "arcane: Missile Barrage releases four stacks above the line and waits for them below four");
    Check(first(30, 0, true, false) == "arcane missiles" && first(30, 0, false, false).empty(),
          "arcane: without Blast learned only the proc casts Missiles (KC.47)");

    // The release row stands between the proc rows and Blast's
    int barrage = -1;
    int release = -1;
    int blast = -1;
    for (size_t i = 0; i < arcane.count; ++i)
    {
        spec::Row const& row = arcane.rows[i];
        if (row.action == "arcane missiles" && row.kind == spec::Kind::Proc)
            barrage = static_cast<int>(i);
        else if (row.action == "arcane missiles" && row.kind == spec::Kind::Spender && release < 0)
            release = static_cast<int>(i);
        else if (row.action == "arcane blast" && row.kind == spec::Kind::Spender && blast < 0)
            blast = static_cast<int>(i);
    }
    bool const order = barrage >= 0 && barrage < release && release < blast;
    Check(order && spec::CheckRow(arcane.rows[release]) == spec::Fault::None,
          "arcane: the proc rows, then the Missiles release, then Blast");
}

// KC12d-1 (KC.44): the mage's escape tools answer a creature on the bot. Every escape row of the three mage tables that
// have them (Frost Nova, Cone of Cold, Blink, Dragon's Breath, Blast Wave) reads Attackers(1): the atom fails with no
// attacker on the bot (a creature that fights the tank) and holds with one; the rows stay inside the three-term limit
void TestMageEscapeAttackers()
{
    spec::Term const attackers = spec::Attackers(1);
    Check(!spec::AttackerTermHolds(attackers, 0) && spec::AttackerTermHolds(attackers, 1) &&
              spec::AttackerTermHolds(attackers, 4),
          "escape: Attackers(1) fails with no attacker on the bot and holds with one or more");

    int rows = 0;
    int bare = 0;
    int faulty = 0;
    for (spec::TableView const& table :
         {mage::ArcaneTable.View(), mage::FireTable.View(), mage::FrostTable.View(), mage::FrostfireTable.View()})
    {
        for (size_t i = 0; i < table.count; ++i)
        {
            spec::Row const& row = table.rows[i];
            bool const tool =
                row.kind == spec::Kind::MoveTool && row.purpose == spec::Purpose::Escape && row.instead.empty() &&
                (row.action == "frost nova" || row.action == "cone of cold" || row.action == "blink back" ||
                 row.action == "dragon's breath" || row.action == "blast wave");
            if (!tool)
                continue;
            ++rows;
            bare += HasTerm(row, spec::Atom::Attackers) ? 0 : 1;
            faulty += spec::CheckRow(row) == spec::Fault::None && row.whenCount <= 3 ? 0 : 1;
        }
    }
    // arcane: Nova, Cone, Blink; fire and frostfire: those and the two fire tools; frost: Nova and Blink
    Check(rows == 3 + 5 + 2 + 5, "escape: the mage tables hold 15 escape rows (Nova, Cone, Blink, Breath, Wave)");
    Check(bare == 0, "escape: every mage escape row reads the attackers on the bot");
    Check(faulty == 0, "escape: every mage escape row passes the row check inside three terms");
}

// awareness-5 AX7d2, AX7d3: the hold comes before the fight. In every table of the list below the walk to the
// neighbour, then each of its tools at it, stand above every row that strikes an enemy; the rows ask the promise's own
// triggers and nothing else (an Opener row with a trigger asks no stealth). A taunt or an interrupt answers a fight
// that runs already, so it may stand above (its band does). No other table has such rows, and no tool is a fear.
// Mutants: the rows after the filler, the cast above the walk, the cast without its trigger, a Fear row
struct HoldTools
{
    spec::TableView table;
    std::vector<std::string_view> tools;
};

std::vector<HoldTools> HoldFirstTables()
{
    std::vector<HoldTools> list;
    for (spec::TableView const& table :
         {mage::ArcaneTable.View(), mage::FireTable.View(), mage::FrostTable.View(), mage::FrostfireTable.View()})
        list.push_back({table, {"polymorph"}});
    for (spec::TableView const& table :
         {druid::BalanceTable.View(), druid::BearTable.View(), druid::CatTable.View(), druid::RestoTable.View()})
        list.push_back({table, {"hibernate on cc", "entangling roots on cc"}});
    for (spec::TableView const& table :
         {warlock::AfflictionTable.View(), warlock::DemonologyTable.View(), warlock::DestructionTable.View()})
        list.push_back({table, {"banish on cc"}});
    for (spec::TableView const& table : {priest::DiscTable.View(), priest::HolyDpsTable.View(),
                                         priest::HolyHealTable.View(), priest::ShadowTable.View()})
        list.push_back({table, {"shackle undead"}});
    list.push_back({paladin::RetributionTable.View(), {"repentance"}});
    list.push_back({hunter::SurvivalTable.View(), {"wyvern sting"}});
    list.push_back({shaman::ElementalTable.View(), {"hex"}});
    list.push_back({shaman::EnhancementTable.View(), {"hex"}});
    for (spec::TableView const& table :
         {rogue::AssassinationTable.View(), rogue::CombatTable.View(), rogue::SubtletyTable.View()})
        list.push_back({table, {"sap"}});
    return list;
}

bool HoldsFirst(spec::TableView const& table, std::vector<std::string_view> const& tools)
{
    size_t walk = table.count;
    size_t first = table.count;
    size_t last = 0;
    size_t strike = table.count;
    std::vector<std::string_view> casts;
    for (size_t i = 0; i < table.count; ++i)
    {
        spec::Row const& row = table.rows[i];
        bool const bare = !row.whenCount && !row.needCount && row.option.empty();
        if (row.kind == spec::Kind::Opener && row.action == "reach hold target" && row.instead == "hold out of reach" &&
            bare)
            walk = std::min(walk, i);
        else if (spec::IsHoldFirst(row))
        {
            if (!bare)
                return false;
            casts.push_back(row.action);
            first = std::min(first, i);
            last = std::max(last, i);
        }
        else if (ThreatRules::Holds(row.kind, row.subject, row.use) || row.kind == spec::Kind::Control ||
                 (row.kind == spec::Kind::MoveTool && row.purpose != spec::Purpose::Free))
            strike = std::min(strike, i);
    }
    return casts == tools && walk < first && last < strike;
}

void TestHoldFirst()
{
    std::vector<HoldTools> const list = HoldFirstTables();
    std::string wrong;
    for (HoldTools const& entry : list)
        if (!HoldsFirst(entry.table, entry.tools))
            wrong += " " + std::string(entry.table.name);
    Check(wrong.empty(),
          "hold first: each table walks to the neighbour and casts its tools above every strike:" + wrong);
    int others = 0;
    for (spec::TableView const& table : RealTables())
    {
        bool const listed = std::any_of(list.begin(), list.end(),
                                        [&](HoldTools const& entry) { return entry.table.rows == table.rows; });
        for (size_t i = 0; i < table.count; ++i)
            others += !listed && spec::IsHoldFirst(table.rows[i]) ? 1 : 0;
    }
    Check(others == 0, "hold first: no other table");
    Check(spec::GateOf(spec::HoldFirst("x")) == spec::Gate::None, "hold first: no stealth is asked");

    auto const caught = [](auto const& rows)
    {
        return !HoldsFirst(spec::TableView{"mutant", spec::Role::Ranged, 0, rows.rows.data(), rows.rows.size()},
                           {"polymorph"});
    };
    static constexpr auto fear = spec::Rows(spec::ReachHold(), spec::HoldFirst("banish on cc"),
                                            spec::HoldFirst("fear on cc"), spec::Filler("shoot"));
    Check(!HoldsFirst(spec::TableView{"mutant", spec::Role::Ranged, 0, fear.rows.data(), fear.rows.size()},
                      {"banish on cc"}),
          "mutant: a Fear row among the hold tools is caught");
    static constexpr auto good =
        spec::Rows(spec::ReachHold(), spec::HoldFirst("polymorph"), spec::Control("polymorph"), spec::Filler("shoot"));
    static constexpr auto afterFiller =
        spec::Rows(spec::Control("polymorph"), spec::Filler("shoot"), spec::ReachHold(), spec::HoldFirst("polymorph"));
    static constexpr auto castAbove =
        spec::Rows(spec::HoldFirst("polymorph"), spec::ReachHold(), spec::Filler("shoot"));
    static constexpr auto bareOpener = spec::Rows(spec::ReachHold(), spec::Opener("polymorph"), spec::Filler("shoot"));
    Check(!caught(good), "hold first: the rows in their order pass");
    Check(caught(afterFiller) && caught(castAbove) && caught(bareOpener),
          "mutants: the rows after the filler, the cast above the walk, a stealth opener are caught");
}

// KC12f-fix (KC.54, KC.55): the survival rows in the real mage tables. A model reads a row as SpecRowTrigger does: its
// kind's rule (a Defensive row at its health tier, a Recover row at its mana tier, a Self Aoe row on its count of
// enemies around the bot), then its terms (PowerAtLeast and PowerBelow on the mana percent, Has and Lacks on the bot's
// auras, Attackers and Unattacked on its attacker count); a term the model does not know fails the row, so a new term
// shows here. Each check runs on the real row and on a mutant that brings the old term back (or drops the new one)
struct MageSurviveState
{
    bool lowHealth = false;
    bool lowMana = false;
    uint32_t mana = 100;
    uint32_t attackers = 0;
    uint32_t around = 0;
    std::set<std::string> auras;
};

bool MageRowDue(spec::Row const& row, MageSurviveState const& state)
{
    bool holds = false;
    if (row.kind == spec::Kind::Defensive)
        holds = row.health == spec::HealthTier::Low && state.lowHealth;
    else if (row.kind == spec::Kind::Recover)
        holds = row.mana == spec::ManaTier::Medium && state.lowMana;
    else if (row.kind == spec::Kind::Aoe)
        holds = row.centre == spec::Centre::Self && state.around >= row.count;
    for (uint8_t t = 0; t < row.whenCount; ++t)
    {
        spec::Term const& term = row.when[t];
        std::string const name(term.name);
        if (term.atom == spec::Atom::PowerAtLeast)
            holds = holds && state.mana >= term.number;
        else if (term.atom == spec::Atom::PowerBelow)
            holds = holds && state.mana < term.number;
        else if (term.atom == spec::Atom::Has)
            holds = holds && state.auras.count(name);
        else if (term.atom == spec::Atom::Lacks)
            holds = holds && !state.auras.count(name);
        else if (term.atom == spec::Atom::Attackers || term.atom == spec::Atom::Unattacked)
            holds = holds && spec::AttackerTermHolds(term, state.attackers);
        else
            holds = false;
    }
    return holds;
}

spec::Row const* MageRow(spec::TableView const& table, std::string_view action, spec::Kind kind)
{
    for (size_t i = 0; i < table.count; ++i)
        if (table.rows[i].action == action && table.rows[i].kind == kind)
            return &table.rows[i];
    return nullptr;
}

spec::Row WithoutTerm(spec::Row row, spec::Atom atom)
{
    spec::Row out = row;
    out.whenCount = 0;
    for (uint8_t t = 0; t < row.whenCount; ++t)
        if (row.when[t].atom != atom)
            out.when[out.whenCount++] = row.when[t];
    return out;
}

void TestMageSurvivalRows()
{
    // Mana Shield: due at low health with 20 % mana and none up, not due with one up
    auto const shieldDue = [](spec::Row const& row)
    {
        MageSurviveState dry;
        dry.lowHealth = true;
        dry.mana = 20;
        dry.attackers = 1;
        MageSurviveState held = dry;
        held.auras.insert("mana shield");
        return MageRowDue(row, dry) && !MageRowDue(row, held);
    };
    // Evocation: due at 10 % mana with one attacker on the bot
    auto const evocationDue = [](spec::Row const& row)
    {
        MageSurviveState dry;
        dry.lowMana = true;
        dry.mana = 10;
        dry.attackers = 1;
        return MageRowDue(row, dry);
    };
    // Arcane Explosion: not due with three enemies around the bot and no attacker on it (a held pack), due with one
    auto const explosionDue = [](spec::Row const& row)
    {
        MageSurviveState held;
        held.around = 3;
        MageSurviveState onMe = held;
        onMe.attackers = 1;
        return !MageRowDue(row, held) && MageRowDue(row, onMe);
    };

    for (spec::TableView const& table :
         {mage::ArcaneTable.View(), mage::FireTable.View(), mage::FrostTable.View(), mage::FrostfireTable.View()})
    {
        std::string const name(table.name);
        spec::Row const* shield = MageRow(table, "mana shield", spec::Kind::Defensive);
        spec::Row const* evocation = MageRow(table, "evocation", spec::Kind::Recover);
        spec::Row const* explosion = MageRow(table, "arcane explosion", spec::Kind::Aoe);
        Check(shield && evocation && explosion, name + ": the table holds Mana Shield, Evocation and Arcane Explosion");
        if (!shield || !evocation || !explosion)
            continue;
        for (spec::Row const* row : {shield, evocation, explosion})
            Check(row->whenCount <= 1 && spec::CheckRow(*row) == spec::Fault::None && row->instead.empty(),
                  name + ": " + std::string(row->action) + " passes the row check with one term at most, no Instead");

        Check(shieldDue(*shield), name + ": Mana Shield due at low health and 20 % mana, not with one up");
        Check(!shieldDue(shield->When(spec::PowerAtLeast(40))),
              name + ": mutant: the 40 % mana term back refuses the dry shield");
        Check(!shieldDue(WithoutTerm(*shield, spec::Atom::Lacks)),
              name + ": mutant: without the Lacks term the shield is pressed over one up");

        Check(evocationDue(*evocation), name + ": Evocation due at 10 % mana with an attacker on the bot");
        Check(!evocationDue(evocation->When(spec::Unattacked())),
              name + ": mutant: Unattacked back refuses Evocation under attack");

        Check(explosionDue(*explosion), name + ": Arcane Explosion answers a pack on the bot, not a held one");
        Check(!explosionDue(WithoutTerm(*explosion, spec::Atom::Attackers)),
              name + ": mutant: without the attacker term a held pack takes Arcane Explosion");
    }
}

// KC13b-1 (KC.56, KC.58): the priest's mana line over the real tables. SpendsOnDamage over (form, mana) pairs; in Holy
// dps and Shadow every damage row (a Spender, an Aoe, a Renewal on the target or an attacker) carries the "damage
// mana" term and no Heal, Defensive, Filler or Recover row does; in the four priest tables the standing shield is a
// Renewal on the bot with an attacker, without Weakened Soul and behind the line, the low-health shield holds the
// Weakened Soul term without the line, and no shield row has an Instead. Each check also runs on a mutant that fails
bool HasNamedTerm(spec::Row const& row, spec::Atom atom, std::string_view name)
{
    for (uint8_t t = 0; t < row.whenCount; ++t)
        if (row.when[t].atom == atom && row.when[t].name == name)
            return true;
    return false;
}

using ManaLineRule = bool (*)(bool, uint32_t, uint32_t);

bool ManaLineRuleHolds(ManaLineRule rule)
{
    return !rule(false, 0, 40) && !rule(false, 39, 40) && rule(false, 40, 40) && rule(false, 100, 40) &&
           rule(true, 0, 40) && rule(true, 39, 40) && !rule(false, 49, 50);
}

bool PriestLineHolds(std::vector<spec::Row> const& rows)
{
    bool damage = false;
    for (spec::Row const& row : rows)
    {
        bool const line = HasNamedTerm(row, spec::Atom::Trigger, "damage mana");
        // the tools against players (class matchups) do no damage
        if (HasTerm(row, spec::Atom::FearableOnMe) || HasTerm(row, spec::Atom::TargetToDrain) ||
            HasTerm(row, spec::Atom::EnemyReady))
            continue;
        bool const damageRow = row.kind == spec::Kind::Spender || row.kind == spec::Kind::Aoe ||
                               (row.kind == spec::Kind::Renewal &&
                                (row.subject == spec::Subject::TargetMine || row.subject == spec::Subject::Target ||
                                 row.subject == spec::Subject::Attacker));
        bool const spareRow = row.kind == spec::Kind::Heal || row.kind == spec::Kind::Defensive ||
                              row.kind == spec::Kind::Filler || row.kind == spec::Kind::Recover;
        if ((damageRow && !line) || (spareRow && line))
            return false;
        damage = damage || damageRow;
    }
    return damage;
}

bool PriestShieldHolds(std::vector<spec::Row> const& rows)
{
    spec::Row const* standing = nullptr;
    spec::Row const* low = nullptr;
    for (spec::Row const& row : rows)
    {
        if (row.action != "power word: shield")
            continue;
        if (!row.instead.empty())
            return false;
        if (row.kind == spec::Kind::Renewal && row.subject == spec::Subject::Self)
            standing = &row;
        if (row.kind == spec::Kind::Defensive && row.health == spec::HealthTier::Low)
            low = &row;
    }
    if (!standing || !low || spec::CheckRow(*standing) != spec::Fault::None)
        return false;
    bool attacked = false;
    for (uint8_t t = 0; t < standing->whenCount; ++t)
        attacked = attacked || (standing->when[t].atom == spec::Atom::Attackers && standing->when[t].number == 1);
    return attacked && HasNamedTerm(*standing, spec::Atom::Lacks, "weakened soul") &&
           HasNamedTerm(*standing, spec::Atom::Trigger, "damage mana") &&
           HasNamedTerm(*low, spec::Atom::Lacks, "weakened soul") &&
           !HasNamedTerm(*low, spec::Atom::Trigger, "damage mana");
}

std::vector<spec::Row> RowsOf(spec::TableView const& table) { return {table.rows, table.rows + table.count}; }

void TestPriestManaLine()
{
    Check(ManaLineRuleHolds(&priest::SpendsOnDamage),
          "priest: damage spends at or above the line or in Shadowform, not below it outside the form");
    Check(!ManaLineRuleHolds([](bool form, uint32_t mana, uint32_t line) { return !form && mana >= line; }),
          "priest: mutant: the form clause flipped fails the line rule");

    for (spec::TableView const& table : {priest::HolyDpsTable.View(), priest::ShadowTable.View()})
    {
        std::string const name(table.name);
        std::vector<spec::Row> const rows = RowsOf(table);
        Check(PriestLineHolds(rows), name + ": every damage row holds the mana line, no spare row does");
        std::vector<spec::Row> mutant = rows;
        bool found = false;
        for (spec::Row& row : mutant)
            if (row.kind == spec::Kind::Spender && row.action == "smite")
            {
                row = WithoutTerm(row, spec::Atom::Trigger);
                found = true;
            }
        Check(found && !PriestLineHolds(mutant), name + ": mutant: Smite without the line fails it");
    }

    for (spec::TableView const& table : {priest::DiscTable.View(), priest::HolyHealTable.View(),
                                         priest::HolyDpsTable.View(), priest::ShadowTable.View()})
    {
        std::string const name(table.name);
        std::vector<spec::Row> const rows = RowsOf(table);
        Check(PriestShieldHolds(rows), name + ": both shield rows wait out Weakened Soul, the standing one the line");
        std::vector<spec::Row> mutant = rows;
        bool found = false;
        for (spec::Row& row : mutant)
            if (row.kind == spec::Kind::Defensive && row.action == "power word: shield")
            {
                row = WithoutTerm(row, spec::Atom::Lacks);
                found = true;
            }
        Check(found && !PriestShieldHolds(mutant),
              name + ": mutant: the low-health shield without Weakened Soul's term fails it");
    }
}

bool HasNumberedTerm(spec::Row const& row, spec::Atom atom, uint32_t number)
{
    for (uint8_t t = 0; t < row.whenCount; ++t)
        if (row.when[t].atom == atom && row.when[t].number == number)
            return true;
    return false;
}

// KC.59: every priest table holds Psychic Scream as a Defensive row at the low line for two attackers; KC.60: Shadow's
// heal rows before the form each wait for Shadowform to be off, the other tables' heals are not gated on the form
bool PriestScreamHolds(std::vector<spec::Row> const& rows)
{
    bool found = false;
    for (spec::Row const& row : rows)
        if (row.kind == spec::Kind::Defensive && row.action == "psychic scream")
        {
            // against one melee player it comes a line earlier (class matchups VM5)
            if (HasTerm(row, spec::Atom::FearableOnMe) && row.health == spec::HealthTier::Medium)
                continue;
            if (row.health != spec::HealthTier::Low || !HasNumberedTerm(row, spec::Atom::Attackers, 2) ||
                spec::CheckRow(row) != spec::Fault::None)
                return false;
            found = true;
        }
    return found;
}

bool ShadowHealsHold(std::vector<spec::Row> const& rows)
{
    int heals = 0;
    for (spec::Row const& row : rows)
        if (row.kind == spec::Kind::Heal && row.action.ends_with(" on party"))
        {
            ++heals;
            if (!HasNamedTerm(row, spec::Atom::Lacks, "shadowform") || spec::CheckRow(row) != spec::Fault::None)
                return false;
        }
    return heals == 4;
}

void TestPriestSurvival()
{
    for (spec::TableView const& table : {priest::DiscTable.View(), priest::HolyHealTable.View(),
                                         priest::HolyDpsTable.View(), priest::ShadowTable.View()})
    {
        std::string const name(table.name);
        std::vector<spec::Row> const rows = RowsOf(table);
        Check(PriestScreamHolds(rows), name + ": Psychic Scream is a low-health row for two attackers");
        std::vector<spec::Row> mutant = rows;
        bool found = false;
        for (spec::Row& row : mutant)
            if (row.kind == spec::Kind::Defensive && row.action == "psychic scream")
            {
                for (uint8_t t = 0; t < row.whenCount; ++t)
                    if (row.when[t].atom == spec::Atom::Attackers)
                        row.when[t].number = 1;
                found = true;
            }
        Check(found && !PriestScreamHolds(mutant), name + ": mutant: Attackers(1) fails the scream rule");
    }

    std::vector<spec::Row> const shadow = RowsOf(priest::ShadowTable.View());
    Check(ShadowHealsHold(shadow), "shadow: its four party heal rows each wait for Shadowform to be off");
    std::vector<spec::Row> mutant = shadow;
    for (spec::Row& row : mutant)
        if (row.kind == spec::Kind::Heal && row.action.ends_with(" on party"))
        {
            row = WithoutTerm(row, spec::Atom::Lacks);
            break;
        }
    Check(!ShadowHealsHold(mutant), "shadow: mutant: a heal row without the Lacks term fails the rule");
}

// KC.61: the Holy damage table holds no Devouring Plague and no Vampiric Touch row (the attacker's one included)
bool HolyDpsHasNoShadowDots(std::vector<spec::Row> const& rows)
{
    for (spec::Row const& row : rows)
        if (row.action.starts_with("devouring plague") || row.action.starts_with("vampiric touch"))
            return false;
    return true;
}

void TestHolyDpsNoPlague()
{
    std::vector<spec::Row> const rows = RowsOf(priest::HolyDpsTable.View());
    Check(HolyDpsHasNoShadowDots(rows), "holy dps: no Devouring Plague and no Vampiric Touch row");
    bool hasPain = false;
    for (spec::Row const& row : rows)
        hasPain = hasPain || row.action == "shadow word: pain";
    Check(hasPain, "holy dps: Shadow Word: Pain stays");
    std::vector<spec::Row> mutant = rows;
    mutant.push_back(spec::Renewal("devouring plague", spec::Subject::TargetMine));
    Check(!HolyDpsHasNoShadowDots(mutant), "holy dps: mutant: the Devouring Plague row back fails the rule");
    mutant = rows;
    mutant.push_back(spec::Renewal("vampiric touch on attacker", spec::Subject::Attacker));
    Check(!HolyDpsHasNoShadowDots(mutant), "holy dps: mutant: the attacker's Vampiric Touch row back fails the rule");
}

// KC13d-1 (KC.64): Inner Fire stands in the Rotation band right after the mana rows of the four priest tables, behind
// the mana line; Dispel Magic on the creature follows the cure rows of the two damage tables
spec::Row const* PriestRowAt(std::vector<spec::Row> const& rows, std::string_view action, size_t& at)
{
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].action == action)
        {
            at = i;
            return &rows[i];
        }
    return nullptr;
}

bool PriestInnerFireHolds(std::vector<spec::Row> const& rows)
{
    size_t at = 0;
    spec::Row const* fire = PriestRowAt(rows, "inner fire", at);
    if (!fire || fire->kind != spec::Kind::Renewal || fire->subject != spec::Subject::Self || !fire->instead.empty() ||
        spec::CheckRow(*fire) != spec::Fault::None || !HasNamedTerm(*fire, spec::Atom::Trigger, "damage mana"))
        return false;
    size_t hymn = 0;
    spec::Row const* mana = PriestRowAt(rows, "hymn of hope", hymn);
    return mana && mana->mana == spec::ManaTier::Medium && hymn < at;
}

bool PriestPurgeHolds(std::vector<spec::Row> const& rows)
{
    size_t at = 0;
    spec::Row const* purge = PriestRowAt(rows, "dispel magic on target", at);
    size_t cure = 0;
    return purge && purge->kind == spec::Kind::Dispel && purge->dispelOn == spec::DispelOn::Enemy &&
           purge->dispelType == spec::DispelType::Magic && PriestRowAt(rows, "cure disease on party", cure) &&
           cure < at;
}

// Every row that cures poison with Abolish Poison has one with Cure Poison for the druid that does not know it yet
bool DruidPoisonHolds(std::vector<spec::Row> const& rows)
{
    size_t abolish = 0;
    size_t cure = 0;
    for (spec::Row const& row : rows)
    {
        abolish += row.action == "abolish poison on party";
        cure += row.action == "cure poison on party" && spec::CheckRow(row) == spec::Fault::None &&
                row.needCount == 1 && row.needs[0].need == spec::Need::NotKnows &&
                row.needs[0].spell == "abolish poison";
    }
    return abolish && cure == abolish;
}

void TestDruidPoison()
{
    for (spec::TableView const& table :
         {druid::BalanceTable.View(), druid::RestoTable.View(), druid::CatTable.View(), druid::BearTable.View()})
    {
        std::vector<spec::Row> rows = RowsOf(table);
        Check(DruidPoisonHolds(rows), std::string(table.name) + ": Cure Poison until Abolish Poison is known");
        std::erase_if(rows, [](spec::Row const& row) { return row.action == "cure poison on party"; });
        Check(!DruidPoisonHolds(rows), std::string(table.name) + ": mutant: no Cure Poison row fails it");
    }
}

void TestPriestOwnRules()
{
    for (spec::TableView const& table : {priest::DiscTable.View(), priest::HolyHealTable.View(),
                                         priest::HolyDpsTable.View(), priest::ShadowTable.View()})
    {
        std::string const name(table.name);
        std::vector<spec::Row> const rows = RowsOf(table);
        Check(PriestInnerFireHolds(rows), name + ": Inner Fire after the mana rows, behind the mana line");
        std::vector<spec::Row> mutant = rows;
        for (spec::Row& row : mutant)
            if (row.action == "inner fire")
                row = WithoutTerm(row, spec::Atom::Trigger);
        Check(!PriestInnerFireHolds(mutant), name + ": mutant: Inner Fire without the mana line fails it");
        mutant = rows;
        mutant.erase(std::remove_if(mutant.begin(), mutant.end(),
                                    [](spec::Row const& row) { return row.action == "inner fire"; }),
                     mutant.end());
        Check(!PriestInnerFireHolds(mutant), name + ": mutant: no Inner Fire row fails it");
    }

    for (spec::TableView const& table : {priest::HolyDpsTable.View(), priest::ShadowTable.View()})
    {
        std::string const name(table.name);
        std::vector<spec::Row> const rows = RowsOf(table);
        Check(PriestPurgeHolds(rows), name + ": Dispel Magic on the creature after the cure rows");
        std::vector<spec::Row> mutant = rows;
        for (spec::Row& row : mutant)
            if (row.action == "dispel magic on target")
                row.dispelOn = spec::DispelOn::Party;
        Check(!PriestPurgeHolds(mutant), name + ": mutant: the purge row on the party fails it");
        mutant = rows;
        mutant.erase(std::remove_if(mutant.begin(), mutant.end(),
                                    [](spec::Row const& row) { return row.action == "dispel magic on target"; }),
                     mutant.end());
        Check(!PriestPurgeHolds(mutant), name + ": mutant: no purge row fails it");
    }
}

// KC13e-1 (KC.64): Binding Heal stands behind the Medium rows that would take every patient first (Circle of Healing
// Group and Greater Heal Medium in the Holy heal table, Penance and Flash Heal Medium in the Discipline table), with
// the bot's own health line; Penance at the creature stands above Mind Blast; the shield on the main tank follows the
// bot's own shield row
size_t PriestMediumRowAt(std::vector<spec::Row> const& rows, std::string_view action, spec::HealScope scope)
{
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].action == action && rows[i].kind == spec::Kind::Heal &&
            rows[i].health == spec::HealthTier::Medium && rows[i].scope == scope)
            return i;
    return rows.size();
}

bool PriestBindingHealHolds(std::vector<spec::Row> const& rows, std::string_view before, spec::HealScope beforeScope,
                            std::string_view after)
{
    size_t at = 0;
    spec::Row const* binding = PriestRowAt(rows, "binding heal on party", at);
    if (!binding || binding->kind != spec::Kind::Heal || binding->health != spec::HealthTier::Medium ||
        spec::CheckRow(*binding) != spec::Fault::None)
        return false;
    bool line = false;
    for (uint8_t t = 0; t < binding->whenCount; ++t)
        line = line || (binding->when[t].atom == spec::Atom::HealthBelow && binding->when[t].number == 70);
    size_t const first = PriestMediumRowAt(rows, before, beforeScope);
    size_t const second = PriestMediumRowAt(rows, after, spec::HealScope::One);
    return line && first < at && at < second && second < rows.size();
}

bool PriestTankShieldHolds(std::vector<spec::Row> const& rows)
{
    size_t at = 0;
    spec::Row const* shield = PriestRowAt(rows, "power word: shield on main tank", at);
    size_t own = 0;
    spec::Row const* mine = PriestRowAt(rows, "power word: shield", own);
    size_t self = rows.size();
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].action == "power word: shield" && rows[i].kind == spec::Kind::Renewal)
            self = i;
    return shield && mine && shield->kind == spec::Kind::Renewal && shield->subject == spec::Subject::Tank &&
           spec::CheckRow(*shield) == spec::Fault::None && self < at;
}

bool PriestPenanceHolds(std::vector<spec::Row> const& rows)
{
    size_t at = 0;
    spec::Row const* penance = PriestRowAt(rows, "penance", at);
    size_t blast = 0;
    return penance && penance->kind == spec::Kind::Spender &&
           HasNamedTerm(*penance, spec::Atom::Trigger, "damage mana") && PriestRowAt(rows, "mind blast", blast) &&
           at < blast;
}

void TestPriestDisciplineDepth()
{
    struct Place
    {
        spec::TableView table;
        std::string_view before;
        spec::HealScope scope;
        std::string_view after;
    };
    for (Place const& place :
         {Place{priest::HolyHealTable.View(), "circle of healing on party", spec::HealScope::Group,
                "greater heal on party"},
          Place{priest::DiscTable.View(), "penance on party", spec::HealScope::One, "flash heal on party"}})
    {
        std::string const name(place.table.name);
        std::vector<spec::Row> const rows = RowsOf(place.table);
        Check(PriestBindingHealHolds(rows, place.before, place.scope, place.after),
              name + ": Binding Heal after " + std::string(place.before) + " and before " + std::string(place.after));
        std::vector<spec::Row> mutant = rows;
        size_t at = 0;
        PriestRowAt(mutant, "binding heal on party", at);
        size_t const after = PriestMediumRowAt(mutant, place.after, spec::HealScope::One);
        std::swap(mutant[at], mutant[after]);
        Check(!PriestBindingHealHolds(mutant, place.before, place.scope, place.after),
              name + ": mutant: Binding Heal behind the " + std::string(place.after) + " row fails it");
        mutant = rows;
        for (spec::Row& row : mutant)
            if (row.action == "binding heal on party")
                row = WithoutTerm(row, spec::Atom::HealthBelow);
        Check(!PriestBindingHealHolds(mutant, place.before, place.scope, place.after),
              name + ": mutant: Binding Heal without the bot's health line fails it");
        mutant = rows;
        mutant.erase(std::remove_if(mutant.begin(), mutant.end(),
                                    [](spec::Row const& row) { return row.action == "binding heal on party"; }),
                     mutant.end());
        Check(!PriestBindingHealHolds(mutant, place.before, place.scope, place.after),
              name + ": mutant: no Binding Heal row fails it");
    }

    std::vector<spec::Row> const disc = RowsOf(priest::DiscTable.View());
    Check(PriestTankShieldHolds(disc), "disc: the shield on the main tank after the bot's own");
    std::vector<spec::Row> mutant = disc;
    for (spec::Row& row : mutant)
        if (row.action == "power word: shield on main tank")
            row.subject = spec::Subject::Self;
    Check(!PriestTankShieldHolds(mutant), "disc: mutant: the tank shield row on the bot fails it");
    mutant = disc;
    mutant.erase(std::remove_if(mutant.begin(), mutant.end(),
                                [](spec::Row const& row) { return row.action == "power word: shield on main tank"; }),
                 mutant.end());
    Check(!PriestTankShieldHolds(mutant), "disc: mutant: no tank shield row fails it");

    std::vector<spec::Row> const dps = RowsOf(priest::HolyDpsTable.View());
    Check(PriestPenanceHolds(dps), "holy dps: Penance at the creature above Mind Blast");
    mutant = dps;
    size_t at = 0;
    size_t blast = 0;
    PriestRowAt(mutant, "penance", at);
    PriestRowAt(mutant, "mind blast", blast);
    std::swap(mutant[at], mutant[blast]);
    Check(!PriestPenanceHolds(mutant), "holy dps: mutant: Penance below Mind Blast fails it");
    mutant = dps;
    for (spec::Row& row : mutant)
        if (row.action == "penance")
            row = WithoutTerm(row, spec::Atom::Trigger);
    Check(!PriestPenanceHolds(mutant), "holy dps: mutant: Penance without the mana line fails it");
}

// KC14b-1 (KC.65): the shaman's own heals at the low tier. Elemental and Enhancement hold three class self-heals each
// (Riptide, Lesser Healing Wave, Healing Wave where Lesser Healing Wave is not learned; Enhancement's first is Healing
// Wave under five Maelstrom Weapon stacks), Restoration none; Stoneclaw at the low tier in all three tables
std::vector<spec::Row> ShamanSelfHeals(std::vector<spec::Row> const& rows)
{
    std::vector<spec::Row> out;
    for (spec::Row const& row : rows)
        if (row.kind == spec::Kind::Heal && row.scope == spec::HealScope::Self &&
            (row.action == "riptide" || row.action == "lesser healing wave" || row.action == "healing wave"))
            out.push_back(row);
    return out;
}

bool ShamanSelfHealsHold(std::vector<spec::Row> const& rows, size_t count, bool maelstrom)
{
    std::vector<spec::Row> const heals = ShamanSelfHeals(rows);
    if (heals.size() != count)
        return false;
    for (spec::Row const& row : heals)
        if (row.health != spec::HealthTier::Low || !row.instead.empty() || spec::CheckRow(row) != spec::Fault::None)
            return false;
    if (count == 0)
        return true;
    bool const gated = HasNamedTerm(heals[0], spec::Atom::Has, "maelstrom weapon") && heals[0].when[0].number == 5;
    if (maelstrom != gated)
        return false;
    // the last row is Healing Wave where Lesser Healing Wave is not learned
    spec::Row const& last = heals.back();
    return heals[0].action == (maelstrom ? "healing wave" : "riptide") && last.action == "healing wave" &&
           last.needCount == 1 && last.needs[0].need == spec::Need::NotKnows &&
           last.needs[0].spell == "lesser healing wave";
}

bool ShamanStoneclawHolds(std::vector<spec::Row> const& rows)
{
    for (spec::Row const& row : rows)
        if (row.action == "stoneclaw totem")
            return row.kind == spec::Kind::Defensive && row.health == spec::HealthTier::Low;
    return false;
}

void TestShamanSelfHeal()
{
    std::vector<spec::Row> const ele = RowsOf(shaman::ElementalTable.View());
    std::vector<spec::Row> const enh = RowsOf(shaman::EnhancementTable.View());
    std::vector<spec::Row> const resto = RowsOf(shaman::RestoTable.View());
    Check(ShamanSelfHealsHold(ele, 3, false), "ele: three class self-heals at the low tier, no Instead");
    Check(ShamanSelfHealsHold(enh, 3, true),
          "enh: three class self-heals at the low tier, the first Healing Wave under five Maelstrom Weapon stacks");
    Check(ShamanSelfHealsHold(resto, 0, false), "resto: no self-heal row (its party pick holds the bot)");
    Check(ShamanStoneclawHolds(ele) && ShamanStoneclawHolds(enh) && ShamanStoneclawHolds(resto),
          "Stoneclaw is a low-health Defensive row in all three shaman tables");

    std::vector<spec::Row> mutant = ele;
    for (spec::Row& row : mutant)
        if (row.kind == spec::Kind::Heal && row.action == "lesser healing wave" && row.scope == spec::HealScope::Self)
            row.health = spec::HealthTier::Medium;
    Check(!ShamanSelfHealsHold(mutant, 3, false), "ele: mutant: a row at the medium tier fails the rule");
    mutant = enh;
    for (spec::Row& row : mutant)
        if (row.kind == spec::Kind::Heal && row.scope == spec::HealScope::Self && row.action == "healing wave")
        {
            row = WithoutTerm(row, spec::Atom::Has);
            break;
        }
    Check(!ShamanSelfHealsHold(mutant, 3, true), "enh: mutant: the Maelstrom Weapon term dropped fails the rule");
    mutant = resto;
    mutant.push_back(spec::Heal("lesser healing wave", spec::HealthTier::Low, spec::HealScope::Self));
    Check(!ShamanSelfHealsHold(mutant, 0, false), "resto: mutant: a Self row fails the rule");
    mutant = enh;
    for (spec::Row& row : mutant)
        if (row.action == "stoneclaw totem")
            row.health = spec::HealthTier::Medium;
    Check(!ShamanStoneclawHolds(mutant), "enh: mutant: Stoneclaw at the medium tier fails the rule");
}

// KC14b-2 (KC.71): Elemental and Enhancement hold the hold's row on Hex, above every damage, pet and totem row;
// Restoration holds none
bool ShamanHexHolds(std::vector<spec::Row> const& rows)
{
    for (spec::Row const& row : rows)
    {
        // the hold before the fight (AX7d3) is TestHoldFirst's
        if (row.action == "hex" && !spec::IsHoldFirst(row))
            return row.kind == spec::Kind::Control && row.controlUse == spec::ControlUse::Cc && row.instead.empty() &&
                   spec::CheckRow(row) == spec::Fault::None;
        if (row.kind == spec::Kind::Pet || row.kind == spec::Kind::Renewal || row.kind == spec::Kind::Cooldown ||
            row.kind == spec::Kind::Aoe || row.kind == spec::Kind::Spender || row.kind == spec::Kind::Filler)
            return false;
    }
    return false;
}

void TestShamanHex()
{
    std::vector<spec::Row> const ele = RowsOf(shaman::ElementalTable.View());
    std::vector<spec::Row> const enh = RowsOf(shaman::EnhancementTable.View());
    std::vector<spec::Row> const resto = RowsOf(shaman::RestoTable.View());
    auto const isHex = [](spec::Row const& row) { return row.action == "hex" && !spec::IsHoldFirst(row); };
    Check(ShamanHexHolds(ele) && ShamanHexHolds(enh), "ele and enh: the hold on Hex heads the Rotation band");
    Check(std::none_of(resto.begin(), resto.end(), isHex), "resto: no Hex row");

    std::vector<spec::Row> mutant = ele;
    for (spec::Row& row : mutant)
        if (isHex(row))
            row = row.Instead("fleeing in reach");
    Check(!ShamanHexHolds(mutant), "ele: mutant: a Hex row with Instead fails the rule");
    mutant = enh;
    std::stable_partition(mutant.begin(), mutant.end(), [&](spec::Row const& row) { return !isHex(row); });
    Check(!ShamanHexHolds(mutant), "enh: mutant: the Hex row below the damage rows fails the rule");
}

// KC14c-1 (KC.70): Elemental casts Lava Burst above Chain Lightning, and every lust row skips a bot under the aura
// the core refuses it on
bool ShamanOrderHolds(std::vector<spec::Row> const& rows)
{
    auto const at = [&](std::string_view action)
    {
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (rows[i].action == action)
                return static_cast<int>(i);
        return -1;
    };
    int const shock = at("flame shock");
    int const burst = at("lava burst");
    return shock >= 0 && shock < burst && burst < at("chain lightning") && at("chain lightning") < at("earth shock") &&
           at("earth shock") < at("lightning bolt");
}

bool ShamanLustHolds(std::vector<spec::Row> const& rows)
{
    std::size_t lust = 0;
    for (spec::Row const& row : rows)
    {
        if (row.action != "heroism" && row.action != "bloodlust")
            continue;
        ++lust;
        std::string_view const aura = row.action == "heroism" ? "exhaustion" : "sated";
        bool holds = false;
        for (uint8_t t = 0; t < row.whenCount; ++t)
            holds = holds || (row.when[t].atom == spec::Atom::Lacks && row.when[t].name == aura);
        if (!holds)
            return false;
    }
    return lust == 2;
}

void TestShamanOrderAndLust()
{
    std::vector<spec::Row> const ele = RowsOf(shaman::ElementalTable.View());
    std::vector<spec::Row> const enh = RowsOf(shaman::EnhancementTable.View());
    std::vector<spec::Row> const resto = RowsOf(shaman::RestoTable.View());
    Check(ShamanOrderHolds(ele), "ele: Flame Shock, Lava Burst, Chain Lightning, Earth Shock, Lightning Bolt");
    Check(ShamanLustHolds(ele) && ShamanLustHolds(enh) && ShamanLustHolds(resto),
          "shaman: Heroism lacks Exhaustion, Bloodlust lacks Sated in all three tables");

    std::vector<spec::Row> mutant = ele;
    std::stable_partition(mutant.begin(), mutant.end(),
                          [](spec::Row const& row) { return row.action != "lava burst"; });
    Check(!ShamanOrderHolds(mutant), "ele: mutant: Lava Burst below Chain Lightning fails the rule");
    mutant = resto;
    for (spec::Row& row : mutant)
        if (row.action == "bloodlust")
            row = WithoutTerm(row, spec::Atom::Lacks);
    Check(!ShamanLustHolds(mutant), "resto: mutant: Bloodlust without its Lacks term fails the rule");
}

// KE7a: four rows
bool Ke7aEnhancementHolds(std::vector<spec::Row> const& rows)
{
    size_t chains = 0;
    size_t bolts = 0;
    for (spec::Row const& row : rows)
    {
        bool const chain = row.action == "chain lightning" && HasNamedTerm(row, spec::Atom::Has, "maelstrom weapon");
        bool const bolt = row.kind == spec::Kind::Proc && row.action == "lightning bolt";
        if (!chain && !bolt)
            continue;
        uint32_t const stacks = bolt ? row.stacks : row.when[0].number;
        if ((chain && row.count != 2) || HasNamedTerm(row, spec::Atom::Trigger, "enemy out of melee") != (stacks == 4))
            return false;
        ++(chain ? chains : bolts);
    }
    return chains == 2 && bolts == 2;
}

bool Ke7aShadowHolds(std::vector<spec::Row> const& rows)
{
    std::string order;
    for (spec::Row const& row : rows)
    {
        if (row.action != "mind blast" && row.action != "mind flay" && row.action != "smite")
            continue;
        if (!HasNamedTerm(row, spec::Atom::Trigger, "damage mana"))
            return false;
        order += std::string(row.action);
        if (HasNamedTerm(row, spec::Atom::TargetToSnare, ""))
            order += "(snare)";
        if (HasNamedTerm(row, spec::Atom::Lacks, "shadowform"))
            order += "(no form)";
        order += ",";
    }
    return order == "mind blast,mind flay(snare),smite(no form),mind flay,";
}

bool Ke7aExorcismHolds(std::vector<spec::Row> const& rows)
{
    int proc = -1;
    int plain = -1;
    for (size_t i = 0; i < rows.size(); ++i)
    {
        if (rows[i].action != "exorcism" || !rows[i].option.empty())
            continue;
        if (rows[i].kind == spec::Kind::Proc)
            proc = static_cast<int>(i);
        else
            plain = static_cast<int>(i);
    }
    return proc >= 0 && plain > proc && HasNamedTerm(rows[plain], spec::Atom::Trigger, "exorcism by hand");
}

// The instant Flash of Light asks for the proc's own aura (a trigger on a timed aura): Has of the name also finds
// the passive talent
bool Ke7aArtOfWarHealHolds(std::vector<spec::Row> const& rows)
{
    size_t asks = 0;
    for (spec::Row const& row : rows)
    {
        if (HasNamedTerm(row, spec::Atom::Has, "the art of war"))
            return false;
        if (row.action == "flash of light" && HasNamedTerm(row, spec::Atom::Trigger, "the art of war"))
            ++asks;
    }
    return asks == 1;
}

// The builder's rows: the 60 energy wait, and the row without it that opens on `open`
bool Ke7aWaitHolds(std::vector<spec::Row> const& rows, std::string_view action, bool (*open)(spec::Row const&))
{
    size_t waits = 0;
    size_t free = 0;
    for (spec::Row const& row : rows)
    {
        if (row.action != action || row.kind != spec::Kind::Builder)
            continue;
        if (HasNamedTerm(row, spec::Atom::PowerAtLeast, ""))
            ++waits;
        else if (open(row))
            ++free;
        else
            return false;
    }
    return waits == 1 && free == 1;
}

void TestKe7aRows()
{
    std::vector<spec::Row> const enh = RowsOf(shaman::EnhancementTable.View());
    Check(Ke7aEnhancementHolds(enh),
          "ke7a: enhancement: Chain Lightning at two, the four-stack rows only out of melee");
    std::vector<spec::Row> mutant = enh;
    for (spec::Row& row : mutant)
        if (row.action == "chain lightning")
            row.count = 3;
    Check(!Ke7aEnhancementHolds(mutant), "ke7a: mutant: Chain Lightning at three fails");
    mutant = enh;
    for (spec::Row& row : mutant)
        if (row.action == "lightning bolt")
            row = WithoutTerm(row, spec::Atom::Trigger);
    Check(!Ke7aEnhancementHolds(mutant), "ke7a: mutant: the four-stack bolt in melee fails");

    std::vector<spec::Row> const shadow = RowsOf(priest::ShadowTable.View());
    Check(Ke7aShadowHolds(shadow), "ke7a: shadow: Smite above Mind Flay outside the form, the slow above it");
    mutant = shadow;
    for (spec::Row& row : mutant)
        if (row.action == "smite")
            row = WithoutTerm(row, spec::Atom::Lacks);
    Check(!Ke7aShadowHolds(mutant), "ke7a: mutant: Smite in Shadowform fails");

    std::vector<spec::Row> const ret = RowsOf(paladin::RetributionTable.View());
    Check(Ke7aExorcismHolds(ret), "ke7a: ret: The Art of War's Exorcism above the plain one, which asks by hand");
    mutant = ret;
    for (spec::Row& row : mutant)
        if (row.action == "exorcism")
            row = WithoutTerm(row, spec::Atom::Trigger);
    Check(!Ke7aExorcismHolds(mutant), "ke7a: mutant: the plain Exorcism in melee fails");

    for (spec::TableView const& table :
         {paladin::RetributionTable.View(), paladin::ProtectionTable.View(), paladin::OffhealTable.View()})
        Check(Ke7aArtOfWarHealHolds(RowsOf(table)),
              std::string(table.name) + ": ke7a: the instant Flash of Light asks for the proc's own aura");

    auto const knivesFree = [](spec::Row const& row)
    { return HasNamedTerm(row, spec::Atom::Trigger, "knives not due"); };
    auto const noMutilate = [](spec::Row const& row)
    { return row.needCount == 1 && row.needs[0].need == spec::Need::NotKnows && row.needs[0].spell == "mutilate"; };
    auto const inFront = [](spec::Row const& row)
    { return HasNamedTerm(row, spec::Atom::Trigger, "not behind target"); };
    std::vector<spec::Row> const combat = RowsOf(rogue::CombatTable.View());
    std::vector<spec::Row> const assassin = RowsOf(rogue::AssassinationTable.View());
    std::vector<spec::Row> const subtlety = RowsOf(rogue::SubtletyTable.View());
    Check(Ke7aWaitHolds(combat, "sinister strike", knivesFree),
          "ke7a: combat: Sinister Strike waits only while Fan of Knives can be due");
    Check(Ke7aWaitHolds(assassin, "sinister strike", noMutilate),
          "ke7a: assassination: no wait while Mutilate is unknown");
    Check(Ke7aWaitHolds(subtlety, "hemorrhage", inFront), "ke7a: subtlety: no wait when not behind the target");
    mutant = subtlety;
    for (spec::Row& row : mutant)
        if (row.action == "hemorrhage")
            row = WithoutTerm(row, spec::Atom::Trigger);
    Check(!Ke7aWaitHolds(mutant, "hemorrhage", inFront), "ke7a: mutant: the free Hemorrhage without its term fails");
    mutant = combat;
    for (spec::Row& row : mutant)
        if (row.action == "sinister strike")
            row = WithoutTerm(row, spec::Atom::Trigger);
    Check(!Ke7aWaitHolds(mutant, "sinister strike", knivesFree),
          "ke7a: mutant: combat's free Sinister Strike without its term fails");
    mutant = assassin;
    for (spec::Row& row : mutant)
        if (row.action == "sinister strike")
            row.needCount = 0;
    Check(!Ke7aWaitHolds(mutant, "sinister strike", noMutilate),
          "ke7a: mutant: assassination's free Sinister Strike with Mutilate known fails");
}

// class-combat-3 KE1b: Retribution's seal family, Command above the stacking seals only solo; the finishers' Rupture
// rows ask for the target's life, Hunger for Blood's bleed does not
bool Ke1bRetSealHolds(std::vector<spec::Row> const& rows)
{
    std::vector<spec::Row> seals;
    for (spec::Row const& row : rows)
        if (row.action.starts_with("seal of ") && row.action != "seal of wisdom")
            seals.push_back(row);
    std::array<std::string_view, 5> const order = {"seal of command", "seal of corruption", "seal of vengeance",
                                                   "seal of command", "seal of righteousness"};
    if (seals.size() != order.size())
        return false;
    for (size_t i = 0; i < order.size(); ++i)
        if (seals[i].action != order[i] || seals[i].whenCount != (i == 0 ? 1 : 0))
            return false;
    return seals[0].when[0].atom == spec::Atom::Solo;
}

bool Ke1bRuptureHolds(std::vector<spec::Row> const& rows)
{
    size_t finishers = 0;
    for (spec::Row const& row : rows)
    {
        if (row.action != "rupture")
            continue;
        bool const life = HasNamedTerm(row, spec::Atom::Trigger, "target lives for rupture");
        if (HasNamedTerm(row, spec::Atom::Trigger, "rupture for hunger"))
        {
            if (life)
                return false;
            continue;
        }
        if (!life || !HasTerm(row, spec::Atom::Combo))
            return false;
        ++finishers;
    }
    return finishers == 1;
}

void TestKe1bRows()
{
    std::vector<spec::Row> const ret = RowsOf(paladin::RetributionTable.View());
    Check(Ke1bRetSealHolds(ret), "ke1b: ret: Seal of Command above the stacking seals, solo only");
    std::vector<spec::Row> mutant = ret;
    for (spec::Row& row : mutant)
        if (row.action == "seal of command")
            row = WithoutTerm(row, spec::Atom::Solo);
    Check(!Ke1bRetSealHolds(mutant), "ke1b: mutant: Seal of Command first in a group too fails");
    Check(!Ke1bRetSealHolds(RowsOf(paladin::OffhealTable.View())), "ke1b: mutant: the shared seal rows fail");

    for (spec::TableView const& table :
         {rogue::AssassinationTable.View(), rogue::CombatTable.View(), rogue::SubtletyTable.View()})
    {
        std::vector<spec::Row> const rows = RowsOf(table);
        Check(Ke1bRuptureHolds(rows), "ke1b: " + std::string(table.name) + ": the finisher Rupture asks for life");
        std::vector<spec::Row> bare = rows;
        for (spec::Row& row : bare)
            if (row.action == "rupture")
                row = WithoutTerm(row, spec::Atom::Trigger);
        Check(!Ke1bRuptureHolds(bare), "ke1b: " + std::string(table.name) + ": mutant: Rupture without the term");
    }
}

// KC14d-1 (KC.67, KC.68): every shaman table drops Magma Totem for three enemies round the bot, above the rows that
// drop the option's fire totem
bool ShamanMagmaHolds(std::vector<spec::Row> const& rows)
{
    for (spec::Row const& row : rows)
    {
        if (row.kind == spec::Kind::Aoe && row.action == "magma totem")
            return row.centre == spec::Centre::Self && row.count == 3 && row.instead.empty() && row.option == "aoe" &&
                   spec::CheckRow(row) == spec::Fault::None;
        if (row.instead == "no fire totem")
            return false;
    }
    return false;
}

// Enhancement's Fire Nova on one enemy in melee reach asks for half the mana; the area row does not
bool ShamanFireNovaHolds(std::vector<spec::Row> const& rows)
{
    bool single = false;
    for (spec::Row const& row : rows)
    {
        if (row.action != "fire nova")
            continue;
        bool half = false;
        for (uint8_t t = 0; t < row.whenCount; ++t)
            half = half || (row.when[t].atom == spec::Atom::PowerAtLeast && row.when[t].number == 50);
        if (half != (row.kind == spec::Kind::Spender))
            return false;
        single = single || (half && HasNamedTerm(row, spec::Atom::Trigger, "enemy within melee"));
    }
    return single;
}

// The factory's Enhancement strategies hold the fire option Searing Totem and not Magma Totem
bool ShamanFireOptionHolds(std::string const& factory)
{
    std::size_t const from = factory.find("addStrategiesNoInit(\"enh\"");
    if (from == std::string::npos)
        return false;
    std::string const set = factory.substr(from, factory.find(';', from) - from);
    return set.find("\"searing\"") != std::string::npos && set.find("\"magma\"") == std::string::npos;
}

void TestShamanFireTotem()
{
    std::vector<spec::Row> const ele = RowsOf(shaman::ElementalTable.View());
    std::vector<spec::Row> const enh = RowsOf(shaman::EnhancementTable.View());
    std::vector<spec::Row> const resto = RowsOf(shaman::RestoTable.View());
    Check(ShamanMagmaHolds(ele) && ShamanMagmaHolds(enh) && ShamanMagmaHolds(resto),
          "shaman: Magma Totem's area row above the fire drop rows in all three tables");
    Check(ShamanFireNovaHolds(enh), "enh: Fire Nova on one enemy from half the mana, for a pack at any");
    std::ifstream in("src/Bot/Factory/AiFactory.cpp", std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    std::string factory = text.str();
    Check(ShamanFireOptionHolds(factory), "enh: the factory's fire option is Searing Totem");

    std::vector<spec::Row> mutant = ele;
    std::stable_partition(mutant.begin(), mutant.end(), [](spec::Row const& row)
                          { return row.kind != spec::Kind::Aoe || row.action != "magma totem"; });
    Check(!ShamanMagmaHolds(mutant), "ele: mutant: the Magma Totem area row below the drop rows fails the rule");
    mutant = enh;
    for (spec::Row& row : mutant)
        if (row.action == "fire nova" && row.kind == spec::Kind::Spender)
            row = WithoutTerm(row, spec::Atom::PowerAtLeast);
    Check(!ShamanFireNovaHolds(mutant), "enh: mutant: Fire Nova without its mana floor fails the rule");
    std::size_t const option = factory.find("\"searing\"", factory.find("addStrategiesNoInit(\"enh\""));
    if (option != std::string::npos)
        factory.replace(option, 9, "\"magma\"");
    Check(!ShamanFireOptionHolds(factory), "enh: mutant: the fire option Magma Totem fails the rule");
}

using Recall = bool (*)(std::array<shaman::TotemStand, 4> const&);

bool ShamanRecallHolds(Recall recall)
{
    shaman::TotemStand const none{};
    shaman::TotemStand const near{true, false, 30.0f};
    shaman::TotemStand const far{true, false, 31.0f};
    shaman::TotemStand const kept{true, true, 80.0f};
    return !recall({none, none, none, none}) && recall({none, far, none, none}) && recall({far, far, far, far}) &&
           !recall({far, near, none, none}) && !recall({near, none, none, none}) && !recall({far, kept, none, none});
}

// The code review's small table gaps (class matchups VM21): a shaman without Mana Spring Totem sets Healing Stream
// under the same option; the paladin's instant self-heal asks for the proc by its trigger, since the talent has its
// name
void TestReviewTableGaps()
{
    for (spec::TableView const& view :
         {shaman::ElementalTable.View(), shaman::EnhancementTable.View(), shaman::RestoTable.View()})
    {
        bool stands = false;
        bool below = false;
        for (std::size_t i = 0; i < view.count; ++i)
        {
            spec::Row const& row = view.rows[i];
            if (row.option != "mana spring" || row.instead != "no water totem")
                continue;
            below = below || (stands && row.action == "healing stream totem" && row.needCount == 1);
            stands = stands || row.action == "mana spring totem";
        }
        Check(below, std::string(view.name) + ": Healing Stream stands in for the unknown Mana Spring Totem");
    }
    for (spec::TableView const& view : {paladin::ProtectionTable.View(), paladin::RetributionTable.View()})
    {
        bool proc = false;
        bool talent = false;
        for (std::size_t i = 0; i < view.count; ++i)
        {
            proc = proc || (view.rows[i].action == "flash of light" &&
                            HasNamedTerm(view.rows[i], spec::Atom::Trigger, "the art of war"));
            talent = talent || HasNamedTerm(view.rows[i], spec::Atom::Has, "the art of war");
        }
        Check(proc && !talent, std::string(view.name) + ": the instant self-heal waits for the proc");
    }
}

void TestShamanTotemRecall()
{
    Check(ShamanRecallHolds(&shaman::RecallTotems),
          "shaman: Totemic Recall only with every standing totem out of reach, Mana Tide and Fire Elemental kept");
    Check(!ShamanRecallHolds(
              [](std::array<shaman::TotemStand, 4> const& totems)
              {
                  for (shaman::TotemStand const& totem : totems)
                      if (totem.standing)
                          return true;
                  return false;
              }),
          "shaman: mutant: recall of any standing totem fails the rule");
    Check(!ShamanRecallHolds(
              [](std::array<shaman::TotemStand, 4> const& totems)
              {
                  bool any = false;
                  for (shaman::TotemStand const& totem : totems)
                      any = any || (totem.standing && totem.distance > shaman::TOTEM_USE_RANGE);
                  return any;
              }),
          "shaman: mutant: one totem out of reach is enough fails the rule");
    Check(!ShamanRecallHolds(
              [](std::array<shaman::TotemStand, 4> const& totems)
              {
                  std::array<shaman::TotemStand, 4> bare = totems;
                  for (shaman::TotemStand& totem : bare)
                      totem.keeps = false;
                  return shaman::RecallTotems(bare);
              }),
          "shaman: mutant: Mana Tide and Fire Elemental recalled fails the rule");
}

// KC14e-1 (KC.72): Restoration's Heal band starts with Nature's Swiftness, Tidal Force and the instant Healing Wave
// under it at any patient below almost full, and at the critical tier Lesser Healing Wave is above Healing Wave
bool ShamanEmergencyHolds(std::vector<spec::Row> const& rows)
{
    std::vector<spec::Row> heals;
    for (spec::Row const& row : rows)
        if (row.kind == spec::Kind::Heal && row.scope != spec::HealScope::Self)
            heals.push_back(row);
    auto const critical = [&](std::string_view action)
    {
        for (std::size_t i = 0; i < heals.size(); ++i)
            if (heals[i].action == action && heals[i].health == spec::HealthTier::Critical)
                return static_cast<int>(i);
        return -1;
    };
    return heals.size() > 3 && critical("nature's swiftness") == 0 && critical("tidal force") == 1 &&
           heals[2].action == "healing wave on party" && heals[2].health == spec::HealthTier::AlmostFull &&
           HasNamedTerm(heals[2], spec::Atom::Has, "nature's swiftness") &&
           critical("riptide on party") < critical("lesser healing wave on party") &&
           critical("lesser healing wave on party") < critical("healing wave on party");
}

void TestShamanEmergency()
{
    std::vector<spec::Row> const resto = RowsOf(shaman::RestoTable.View());
    Check(ShamanEmergencyHolds(resto),
          "resto: the two cooldowns and the instant Healing Wave head the Heal band; Lesser Healing Wave before "
          "Healing Wave at the critical tier");

    std::vector<spec::Row> mutant = resto;
    auto const at = [&](std::string_view action)
    {
        return std::find_if(mutant.begin(), mutant.end(), [&](spec::Row const& row)
                            { return row.action == action && row.health == spec::HealthTier::Critical; });
    };
    std::iter_swap(at("lesser healing wave on party"), at("healing wave on party"));
    Check(!ShamanEmergencyHolds(mutant), "resto: mutant: Healing Wave above Lesser Healing Wave fails the rule");
    mutant = resto;
    for (spec::Row& row : mutant)
        if (row.action == "healing wave on party" && HasNamedTerm(row, spec::Atom::Has, "nature's swiftness"))
            row.health = spec::HealthTier::Critical;
    Check(!ShamanEmergencyHolds(mutant),
          "resto: mutant: the Nature's Swiftness heal at the critical tier fails the rule");
}

// KE.9: no group heal with a cast time stands above a heal for a dying member; the instant ones may
bool DyingFirstHolds(std::vector<spec::Row> const& rows)
{
    bool found = false;
    bool dyingAfter = false;
    for (auto row = rows.rbegin(); row != rows.rend(); ++row)
    {
        if (row->kind != spec::Kind::Heal)
            continue;
        if (row->action == "prayer of healing on party" || row->action == "chain heal on party" ||
            row->action == "divine hymn")
        {
            found = true;
            if (dyingAfter)
                return false;
        }
        dyingAfter = dyingAfter || row->health == spec::HealthTier::Critical;
    }
    return found;
}

// KE5b: Evasion at low health, and below medium health only against two attackers
bool RogueEvasionHolds(std::vector<spec::Row> const& rows)
{
    int low = 0;
    int medium = 0;
    for (spec::Row const& row : rows)
        if (row.action == "evasion")
        {
            if (row.kind != spec::Kind::Defensive || spec::CheckRow(row) != spec::Fault::None)
                return false;
            if (row.health == spec::HealthTier::Low && !row.whenCount)
                ++low;
            else if (row.health == spec::HealthTier::Medium && row.whenCount == 1 &&
                     HasNumberedTerm(row, spec::Atom::Attackers, 2))
                ++medium;
            else
                return false;
        }
    return low == 1 && medium == 1;
}

// KE5b: on a flight a rogue alone Vanishes before it Sprints; in a group it never does
bool RogueFlightHolds(std::vector<spec::Row> const& rows)
{
    int vanish = -1;
    int sprint = -1;
    for (std::size_t i = 0; i < rows.size(); ++i)
    {
        spec::Row const& row = rows[i];
        if (row.kind != spec::Kind::MoveTool || row.instead != "fleeing in reach")
            continue;
        if (row.action == "vanish" && row.purpose == spec::Purpose::Escape && HasTerm(row, spec::Atom::Solo))
            vanish = static_cast<int>(i);
        else if (row.action == "sprint")
            sprint = static_cast<int>(i);
        else
            return false;
    }
    return vanish >= 0 && vanish < sprint;
}

void TestSavers()
{
    for (spec::TableView const& table :
         {priest::HolyHealTable.View(), priest::DiscTable.View(), shaman::RestoTable.View()})
    {
        std::string const name(table.name);
        std::vector<spec::Row> const rows = RowsOf(table);
        Check(DyingFirstHolds(rows), name + ": a dying member before every group heal with a cast time");
        std::vector<spec::Row> mutant = rows;
        auto const group =
            std::find_if(mutant.begin(), mutant.end(), [](spec::Row const& row)
                         { return row.action == "prayer of healing on party" || row.action == "chain heal on party"; });
        auto const dying =
            std::find_if(mutant.rbegin(), mutant.rend(), [](spec::Row const& row)
                         { return row.kind == spec::Kind::Heal && row.health == spec::HealthTier::Critical; });
        bool const both = group != mutant.end() && dying != mutant.rend();
        if (both)
            std::iter_swap(group, dying);
        Check(both && !DyingFirstHolds(mutant), name + ": mutant: the group heal above a critical heal fails the rule");
    }
    for (spec::TableView const& table :
         {rogue::AssassinationTable.View(), rogue::CombatTable.View(), rogue::SubtletyTable.View()})
    {
        std::string const name(table.name);
        std::vector<spec::Row> const rows = RowsOf(table);
        Check(RogueEvasionHolds(rows), name + ": Evasion at low health, at medium only against two");
        Check(RogueFlightHolds(rows), name + ": a rogue alone Vanishes on a flight, before Sprint");
        std::vector<spec::Row> mutant = rows;
        for (spec::Row& row : mutant)
            if (row.kind == spec::Kind::MoveTool && row.action == "vanish")
                row = WithoutTerm(row, spec::Atom::Solo);
        Check(!RogueFlightHolds(mutant), name + ": mutant: Vanish without Solo fails the rule");
    }
}

// The hunter's pet (KC.76): each table calls it in the fight by one Summon row, the first of its Rotation
// under the two flight rows, with no term or option
bool HunterPetHolds(std::vector<spec::Row> const& rows)
{
    auto const summon = [](spec::Row const& row) { return row.petUse == spec::PetUse::Summon; };
    auto const first =
        std::find_if(rows.begin(), rows.end(), [](spec::Row const& row)
                     { return spec::BandOf(row.kind) == spec::Band::Rotation && row.instead != "fleeing in reach"; });
    return std::count_if(rows.begin(), rows.end(), summon) == 1 && first != rows.end() && summon(*first) &&
           first->kind == spec::Kind::Pet && first->action == "call pet" && !first->whenCount && !first->needCount &&
           first->instead.empty() && first->option.empty();
}

void TestHunterPet()
{
    for (spec::TableView const& table :
         {hunter::BeastMasteryTable.View(), hunter::MarksmanshipTable.View(), hunter::SurvivalTable.View()})
    {
        std::string const name(table.name);
        std::vector<spec::Row> const rows = RowsOf(table);
        Check(HunterPetHolds(rows), name + ": Call Pet is the one Summon row and heads the Rotation");

        auto const at = [](std::vector<spec::Row>& list)
        {
            return std::find_if(list.begin(), list.end(),
                                [](spec::Row const& row) { return row.action == "call pet"; });
        };
        std::vector<spec::Row> mutant = rows;
        auto row = at(mutant);
        if (row == mutant.end())
            continue;
        mutant.erase(row);
        Check(!HunterPetHolds(mutant), name + ": mutant: the row dropped fails the rule");
        mutant = rows;
        row = at(mutant);
        std::iter_swap(row, row + 1);
        Check(!HunterPetHolds(mutant), name + ": mutant: another row above it fails the rule");
        mutant = rows;
        *at(mutant) = at(mutant)->When(spec::PowerAtLeast(50));
        Check(!HunterPetHolds(mutant), name + ": mutant: a term on the row fails the rule");
    }
}

// Feign Death (KC.77, KC.84): each hunter table answers low health with it while a pet is out, critical health with it
// in any case, else low health with Deterrence, all three only under an attacker; and keeps its one Shed row
bool HunterFeignHolds(std::vector<spec::Row> const& rows)
{
    std::vector<spec::Row> list;
    for (spec::Row const& row : rows)
        if (row.action == "feign death" || row.action == "deterrence")
            list.push_back(row);
    auto const isRow = [&](size_t i, std::string_view action, spec::Kind kind, uint8_t terms)
    {
        return list[i].action == action && list[i].kind == kind && list[i].whenCount == terms && !list[i].needCount &&
               list[i].instead.empty() && list[i].option.empty();
    };
    return list.size() == 4 && isRow(0, "feign death", spec::Kind::Defensive, 2) &&
           list[0].health == spec::HealthTier::Low && HasNamedTerm(list[0], spec::Atom::Trigger, "has pet") &&
           HasNumberedTerm(list[0], spec::Atom::Attackers, 1) && isRow(1, "feign death", spec::Kind::Defensive, 1) &&
           list[1].health == spec::HealthTier::Critical && HasNumberedTerm(list[1], spec::Atom::Attackers, 1) &&
           isRow(2, "deterrence", spec::Kind::Defensive, 1) && list[2].health == spec::HealthTier::Low &&
           HasNumberedTerm(list[2], spec::Atom::Attackers, 1) && isRow(3, "feign death", spec::Kind::Shed, 0);
}

void TestHunterFeign()
{
    for (spec::TableView const& table :
         {hunter::BeastMasteryTable.View(), hunter::MarksmanshipTable.View(), hunter::SurvivalTable.View()})
    {
        std::string const name(table.name);
        std::vector<spec::Row> const rows = RowsOf(table);
        Check(HunterFeignHolds(rows), name + ": Feign Death with a pet, Feign Death at critical, Deterrence, its Shed");

        auto const at = [](std::vector<spec::Row>& list, std::string_view action)
        { return std::find_if(list.begin(), list.end(), [&](spec::Row const& row) { return row.action == action; }); };
        auto const critical = [](std::vector<spec::Row>& list)
        {
            return std::find_if(list.begin(), list.end(), [](spec::Row const& row)
                                { return row.action == "feign death" && row.health == spec::HealthTier::Critical; });
        };
        std::vector<spec::Row> mutant = rows;
        if (at(mutant, "deterrence") == mutant.end() || at(mutant, "feign death") == mutant.end() ||
            critical(mutant) == mutant.end())
            continue;
        *at(mutant, "deterrence") = spec::Defensive("deterrence", spec::HealthTier::Low);
        Check(!HunterFeignHolds(mutant), name + ": mutant: Deterrence without its attacker term fails the rule");
        mutant = rows;
        *critical(mutant) = spec::Defensive("feign death", spec::HealthTier::Critical);
        Check(!HunterFeignHolds(mutant), name + ": mutant: the critical Feign Death without its attacker term fails");
        mutant = rows;
        std::iter_swap(critical(mutant), at(mutant, "deterrence"));
        Check(!HunterFeignHolds(mutant), name + ": mutant: Deterrence above the critical Feign Death fails the rule");
        mutant = rows;
        *at(mutant, "feign death") = spec::Defensive("feign death", spec::HealthTier::Low).When(spec::Attackers(1));
        Check(!HunterFeignHolds(mutant), name + ": mutant: the low Feign Death without a pet fails the rule");
    }
}

// Wing Clip and Concussive Shot (KC.78): each hunter table's Escape Wing Clip asks for an attacker and health below
// 65 %, the flight's two hinder rows ask for nothing, and one Concussive Shot row, of use Relieve, stands beside its
// flight row
bool HunterEscapeHolds(std::vector<spec::Row> const& rows)
{
    size_t escape = 0, flight = 0, relieve = 0, concussive = 0;
    for (spec::Row const& row : rows)
    {
        bool const fleeing = row.instead == "fleeing in reach";
        if (row.action == "wing clip" && !fleeing)
        {
            if (row.purpose != spec::Purpose::Escape || row.whenCount != 2 || row.needCount ||
                !HasNumberedTerm(row, spec::Atom::Attackers, 1) || !HasNumberedTerm(row, spec::Atom::HealthBelow, 65))
                return false;
            ++escape;
        }
        if (row.action != "wing clip" && row.action != "concussive shot")
            continue;
        if (fleeing)
        {
            if (row.whenCount || row.needCount)
                return false;
            ++flight;
        }
        else if (row.action == "concussive shot")
        {
            relieve += row.controlUse == spec::ControlUse::Relieve && row.instead.empty();
            ++concussive;
        }
    }
    return escape == 1 && flight == 2 && concussive == 1 && relieve == 1;
}

void TestHunterEscape()
{
    for (spec::TableView const& table :
         {hunter::BeastMasteryTable.View(), hunter::MarksmanshipTable.View(), hunter::SurvivalTable.View()})
    {
        std::string const name(table.name);
        std::vector<spec::Row> const rows = RowsOf(table);
        Check(HunterEscapeHolds(rows), name + ": Wing Clip when attacked and hurt, one Concussive Shot relieve row");

        auto const clip = [](std::vector<spec::Row>& list, bool fleeing)
        {
            return std::find_if(
                list.begin(), list.end(), [&](spec::Row const& row)
                { return row.action == "wing clip" && (row.instead == "fleeing in reach") == fleeing; });
        };
        std::vector<spec::Row> mutant = rows;
        if (clip(mutant, false) == mutant.end() || clip(mutant, true) == mutant.end())
            continue;
        *clip(mutant, false) = WithoutTerm(*clip(mutant, false), spec::Atom::HealthBelow);
        Check(!HunterEscapeHolds(mutant), name + ": mutant: Wing Clip without its health term fails the rule");
        mutant = rows;
        *clip(mutant, false) = WithoutTerm(*clip(mutant, false), spec::Atom::Attackers);
        Check(!HunterEscapeHolds(mutant), name + ": mutant: Wing Clip without its attacker term fails the rule");
        mutant = rows;
        *clip(mutant, true) = clip(mutant, true)->When(spec::HealthBelow(65));
        Check(!HunterEscapeHolds(mutant), name + ": mutant: a term on the flight's Wing Clip fails the rule");
        mutant = rows;
        mutant.push_back(spec::Control("concussive shot").Instead("has aggro"));
        Check(!HunterEscapeHolds(mutant), name + ": mutant: the second Concussive Shot row back fails the rule");
    }
}

// The traps by the number of enemies (KC.79): each hunter table has one Explosive Trap row, an area row of two round
// the bot under the option, and one Immolation Trap row below it for the single enemy in melee; in Survival one Black
// Arrow row, without Instead, stands above Immolation Trap, whose cooldown it shares
bool HunterTrapsHolds(std::vector<spec::Row> const& rows, bool survival)
{
    size_t explosive = 0, immolation = 0, arrow = 0;
    size_t explosiveAt = 0, immolationAt = 0, arrowAt = 0;
    for (size_t i = 0; i < rows.size(); ++i)
    {
        spec::Row const& row = rows[i];
        if (row.action == "explosive trap")
        {
            if (row.kind != spec::Kind::Aoe || row.centre != spec::Centre::Self || row.count != 2 ||
                row.option != "aoe" || row.whenCount || !row.instead.empty())
                return false;
            explosiveAt = i;
            ++explosive;
        }
        else if (row.action == "immolation trap")
        {
            if (row.kind != spec::Kind::Spender || row.whenCount != 1 ||
                !HasNamedTerm(row, spec::Atom::Trigger, "enemy within melee") || !row.instead.empty())
                return false;
            immolationAt = i;
            ++immolation;
        }
        else if (row.action == "black arrow")
        {
            if (row.kind != spec::Kind::Renewal || !row.instead.empty())
                return false;
            arrowAt = i;
            ++arrow;
        }
    }
    if (explosive != 1 || immolation != 1 || explosiveAt > immolationAt || arrow != (survival ? 1u : 0u))
        return false;
    return !survival || arrowAt < immolationAt;
}

void TestHunterTraps()
{
    for (spec::TableView const& table :
         {hunter::BeastMasteryTable.View(), hunter::MarksmanshipTable.View(), hunter::SurvivalTable.View()})
    {
        std::string const name(table.name);
        bool const survival = name == "surv";
        std::vector<spec::Row> const rows = RowsOf(table);
        Check(HunterTrapsHolds(rows, survival),
              name + ": Explosive Trap for two, Immolation Trap below it, Black Arrow above it");

        auto const at = [](std::vector<spec::Row>& list, std::string_view action)
        { return std::find_if(list.begin(), list.end(), [&](spec::Row const& row) { return row.action == action; }); };
        std::vector<spec::Row> mutant = rows;
        if (at(mutant, "explosive trap") == mutant.end() || at(mutant, "immolation trap") == mutant.end())
            continue;
        *at(mutant, "explosive trap") = spec::Spender("explosive trap").When(spec::Trigger("enemy within melee"));
        Check(!HunterTrapsHolds(mutant, survival), name + ": mutant: Explosive Trap for a single enemy fails the rule");
        mutant = rows;
        std::iter_swap(at(mutant, "explosive trap"), at(mutant, "immolation trap"));
        Check(!HunterTrapsHolds(mutant, survival), name + ": mutant: the traps' order swapped fails the rule");
        if (!survival || at(mutant, "black arrow") == mutant.end())
            continue;
        mutant = rows;
        std::iter_swap(at(mutant, "black arrow"), at(mutant, "immolation trap"));
        Check(!HunterTrapsHolds(mutant, survival), name + ": mutant: Immolation Trap above Black Arrow fails the rule");
    }
}

// The hunter's shots (KC.80): Kill Shot is the first Spender of each hunter table, one row with its one term; no action
// has two equal rows; Arcane Shot, only without Explosive Shot, stands above Steady Shot; Survival has one Explosive
// Shot row without a term, and no row names a rank
bool HunterShotsHolds(std::vector<spec::Row> const& rows, bool survival)
{
    auto const spender =
        std::find_if(rows.begin(), rows.end(), [](spec::Row const& row) { return row.kind == spec::Kind::Spender; });
    if (spender == rows.end() || spender->action != "kill shot" || spender->whenCount != 1 ||
        !HasNamedTerm(*spender, spec::Atom::Trigger, "target critical health"))
        return false;

    auto const same = [](spec::Row const& a, spec::Row const& b)
    {
        if (a.action != b.action || a.kind != b.kind || a.instead != b.instead || a.health != b.health ||
            a.dispelType != b.dispelType || a.whenCount != b.whenCount)
            return false;
        for (uint8_t t = 0; t < a.whenCount; ++t)
            if (a.when[t].atom != b.when[t].atom || a.when[t].name != b.when[t].name ||
                a.when[t].number != b.when[t].number)
                return false;
        return true;
    };
    // Auto Shot starts beside the other shots: right after Kill Shot, and as the filler in reach
    auto const next = spender + 1;
    if (next == rows.end() || next->action != "auto shot" || next->kind != spec::Kind::Spender || next->whenCount ||
        next->needCount)
        return false;
    size_t explosive = 0, arcane = 0, steady = 0, killShots = 0, arcaneAt = 0, steadyAt = 0;
    for (size_t i = 0; i < rows.size(); ++i)
    {
        spec::Row const& row = rows[i];
        if (std::any_of(rows.begin() + i + 1, rows.end(), [&](spec::Row const& other) { return same(row, other); }) ||
            row.action.find("shot rank") != std::string_view::npos)
            return false;
        killShots += row.action == "kill shot";
        if (row.action == "explosive shot")
        {
            if (row.kind != spec::Kind::Spender || row.whenCount || row.needCount)
                return false;
            ++explosive;
        }
        else if (row.action == "arcane shot")
        {
            if (row.needCount != 1 || row.needs[0].spell != "explosive shot" ||
                row.needs[0].need != spec::NotKnows("explosive shot").need)
                return false;
            arcaneAt = i;
            ++arcane;
        }
        else if (row.action == "steady shot")
        {
            steadyAt = i;
            ++steady;
        }
    }
    return killShots == 1 && arcane == 1 && steady == 1 && arcaneAt < steadyAt && explosive == (survival ? 1u : 0u);
}

void TestHunterShots()
{
    for (spec::TableView const& table :
         {hunter::BeastMasteryTable.View(), hunter::MarksmanshipTable.View(), hunter::SurvivalTable.View()})
    {
        std::string const name(table.name);
        bool const survival = name == "surv";
        std::vector<spec::Row> const rows = RowsOf(table);
        Check(HunterShotsHolds(rows, survival),
              name + ": Kill Shot first, then Auto Shot, Arcane Shot without Explosive Shot, no twins");

        auto const at = [](std::vector<spec::Row>& list, std::string_view action)
        { return std::find_if(list.begin(), list.end(), [&](spec::Row const& row) { return row.action == action; }); };
        std::vector<spec::Row> mutant = rows;
        if (at(mutant, "arcane shot") == mutant.end() || at(mutant, "kill shot") == mutant.end() ||
            at(mutant, "raptor strike") == mutant.end() || at(mutant, "steady shot") == mutant.end())
            continue;
        *at(mutant, "arcane shot") = spec::Spender("arcane shot");
        Check(!HunterShotsHolds(mutant, survival), name + ": mutant: Arcane Shot beside Explosive Shot fails the rule");
        mutant = rows;
        std::iter_swap(at(mutant, "kill shot"), at(mutant, "raptor strike"));
        Check(!HunterShotsHolds(mutant, survival), name + ": mutant: Kill Shot below Mark and the melee answers fails");
        mutant = rows;
        std::iter_swap(at(mutant, "arcane shot"), at(mutant, "steady shot"));
        Check(!HunterShotsHolds(mutant, survival), name + ": mutant: Arcane Shot below Steady Shot fails the rule");
        mutant = rows;
        std::iter_swap(at(mutant, "auto shot"), at(mutant, "steady shot"));
        Check(!HunterShotsHolds(mutant, survival), name + ": mutant: Auto Shot below the other shots fails the rule");
        mutant = rows;
        mutant.push_back(spec::Spender("steady shot"));
        Check(!HunterShotsHolds(mutant, survival), name + ": mutant: a second equal row fails the rule");
        if (!survival)
            continue;
        mutant = rows;
        mutant.push_back(spec::Spender("explosive shot rank 3"));
        Check(!HunterShotsHolds(mutant, survival), name + ": mutant: a row by rank fails the rule");
    }
}

// KC15d-1 (KC.81): Intimidation is a Threat Cooldown that waits for its trigger and an attacker; Readiness a Reset
// Cooldown that waits for Rapid Fire to cool with its effect over; the two flight rows and Master's Call on a member
// are the only Instead rows
bool HunterOwnHolds(std::vector<spec::Row> const& rows, bool beastMastery)
{
    size_t intimidations = 0, readiness = 0, instead = 0;
    for (spec::Row const& row : rows)
    {
        if (!row.instead.empty() && !spec::IsHoldFirst(row) && row.action != "reach hold target")
        {
            bool const call = row.action == "master's call on party" && row.instead == row.action;
            if (!call && (row.instead != "fleeing in reach" || row.kind != spec::Kind::Control))
                return false;
            ++instead;
        }
        if (row.action == "intimidation")
        {
            if (row.kind != spec::Kind::Cooldown || row.use != spec::CooldownUse::Threat || row.whenCount != 2 ||
                !HasNamedTerm(row, spec::Atom::Trigger, "intimidation") || !HasTerm(row, spec::Atom::Attackers))
                return false;
            ++intimidations;
        }
        else if (row.action == "readiness")
        {
            if (row.kind != spec::Kind::Cooldown || row.use != spec::CooldownUse::Reset || row.whenCount != 2 ||
                !HasNamedTerm(row, spec::Atom::Trigger, "rapid fire on cd") ||
                !HasNamedTerm(row, spec::Lacks("rapid fire").atom, "rapid fire"))
                return false;
            ++readiness;
        }
    }
    return intimidations == (beastMastery ? 1u : 0u) && readiness == 1 && instead == 3;
}

// KC15e-1 (KC.82): Survival holds the second enemy with Wyvern Sting, above Freezing Trap; the other specs have no row
bool HunterControlHolds(std::vector<spec::Row> const& rows)
{
    auto const at = [&](std::string_view action)
    {
        return std::find_if(rows.begin(), rows.end(),
                            [&](spec::Row const& row) { return row.action == action && !spec::IsHoldFirst(row); });
    };
    auto const sting = at("wyvern sting");
    auto const trap = at("freezing trap on cc");
    return sting != rows.end() && trap != rows.end() && sting < trap && sting->kind == spec::Kind::Control;
}

void TestHunterControl()
{
    for (spec::TableView const& table :
         {hunter::BeastMasteryTable.View(), hunter::MarksmanshipTable.View(), hunter::SurvivalTable.View()})
    {
        std::string const name(table.name);
        std::vector<spec::Row> const rows = RowsOf(table);
        auto const isSting = [](spec::Row const& row)
        { return row.action == "wyvern sting" && !spec::IsHoldFirst(row); };
        if (name != "surv")
        {
            Check(std::none_of(rows.begin(), rows.end(), isSting), name + ": no Wyvern Sting row");
            continue;
        }
        Check(HunterControlHolds(rows), name + ": Wyvern Sting as a hold above Freezing Trap");
        std::vector<spec::Row> mutant = rows;
        std::stable_partition(mutant.begin(), mutant.end(), [&](spec::Row const& row) { return !isSting(row); });
        Check(!HunterControlHolds(mutant), name + ": mutant: the row below Freezing Trap fails the rule");
    }
}

void TestHunterOwn()
{
    for (spec::TableView const& table :
         {hunter::BeastMasteryTable.View(), hunter::MarksmanshipTable.View(), hunter::SurvivalTable.View()})
    {
        std::string const name(table.name);
        bool const beastMastery = name == "bm";
        std::vector<spec::Row> const rows = RowsOf(table);
        Check(HunterOwnHolds(rows, beastMastery),
              name + ": Intimidation and Readiness by their terms, three Instead rows");
        if (!beastMastery)
            continue;
        std::vector<spec::Row> mutant = rows;
        for (spec::Row& row : mutant)
            if (row.action == "intimidation")
                row = spec::Cooldown("intimidation", spec::CooldownUse::Threat).When(spec::Trigger("intimidation"));
        Check(!HunterOwnHolds(mutant, beastMastery),
              name + ": mutant: Intimidation without an attacker fails the rule");
        mutant = rows;
        for (spec::Row& row : mutant)
            if (row.action == "readiness")
                row = spec::Cooldown("readiness", spec::CooldownUse::Reset).Instead("rapid fire");
        Check(!HunterOwnHolds(mutant, beastMastery), name + ": mutant: Readiness on the Rapid Fire trigger fails");
    }
}

int main()
{
    TestInvariant();
    TestMergeAndEndOfTick();
    TestNodes();
    TestBands();
    TestLive();
    TestSharedTrigger();
    TestStaticChecks();
    TestRowWithPush();
    TestRowChecks();
    TestFormBand();
    TestFormWait();
    TestAgainCount();
    TestHoldRow();
    TestKc5a1();
    TestResolveAgain();
    TestOpener();
    TestNonSpellRow();
    TestRoleNodes();
    TestBuilderRule();
    TestRenewalWindow();
    TestRealTables();
    TestFillers();
    TestHealYieldGate();
    TestSelfHealRows();
    TestWarriorSurvival();
    TestWarriorInterrupts();
    TestPaladinSurvival();
    TestPaladinHold();
    TestPaladinIdle();
    TestPaladinShieldSingle();
    TestPaladinSealAndAura();
    TestPaladinHolyRows();
    TestPaladinHands();
    TestBearRage();
    TestBalanceEclipse();
    TestRestoLadder();
    TestFreeRows();
    TestDruidReshift();
    TestCooldownRows();
    TestShedRedirectRows();
    TestThreatHold();
    TestRelieveUse();
    TestRogueSubtlety();
    TestRogueSap();
    TestKe1bRows();
    TestRogueUtility();
    TestSurvivalTools();
    TestHeldAndUnattacked();
    TestShortSpellsAtPlayers();
    TestArcaneBlastPhase();
    TestMageEscapeAttackers();
    TestHoldFirst();
    TestMageSurvivalRows();
    TestPriestManaLine();
    TestPriestSurvival();
    TestHolyDpsNoPlague();
    TestDruidPoison();
    TestPriestOwnRules();
    TestPriestDisciplineDepth();
    TestShamanSelfHeal();
    TestShamanHex();
    TestShamanOrderAndLust();
    TestKe7aRows();
    TestShamanFireTotem();
    TestShamanTotemRecall();
    TestReviewTableGaps();
    TestShamanEmergency();
    TestSavers();
    TestHunterPet();
    TestHunterFeign();
    TestHunterEscape();
    TestHunterTraps();
    TestHunterShots();
    TestHunterOwn();
    TestHunterControl();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
