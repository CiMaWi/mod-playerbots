/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the death knight's three tables (class combat KC20b to KC20e): which row plays in a modelled moment.
// A moment is the bot's health, runic power, runes, auras and cooldowns and the target's diseases; the walk asks each
// row of the real table its kind's rule as far as the model knows it, its terms, its requirements and its price, in the
// table's order, and gives the first row that can be cast. Exit code 1 on a failed check.
// Build (module root; the include folders as tests/selftests.json lists them):
//   clang++ -std=c++20 -I src/Bot/Engine -I src/Bot/Engine/Table -I tests/stubs/table -I src/Ai/Class/Dk/Table ...
//   tests/spec-death-knight-selftest.cpp

#define PESTILENCE_MUTANTS

#include <array>
#include <cstdint>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "CastPayRules.h"
#include "DeathKnightBloodTable.h"
#include "DeathKnightFrostTable.h"
#include "DeathKnightRuneRules.h"
#include "DeathKnightUnholyTable.h"
#include "HysteriaRules.h"
#include "PestilenceRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    ++(ok ? passed : failed);
    if (!ok)
        std::cout << "FAIL " << what << "\n";
}

// The lines of playerbots.conf.dist
constexpr float CRITICAL_PCT = 25.0f;
constexpr float LOW_PCT = 45.0f;
constexpr float MEDIUM_PCT = 65.0f;
constexpr uint32_t RENEWAL_LEAD_MS = 1500;

// The core's RuneType
enum Rune : uint8_t
{
    Blood = 0,
    Unholy = 1,
    Frost = 2,
    Death = 3
};

// What a spell costs: runes in the order of SpellRuneCost.dbc (blood, frost, unholy) and runic power in points
struct Price
{
    int32_t blood = 0;
    int32_t frost = 0;
    int32_t unholy = 0;
    uint32_t runic = 0;
};

std::map<std::string, Price> const PRICES = {{"anti-magic shell", {0, 0, 0, 20}},
                                             {"anti-magic zone", {0, 0, 1, 0}},
                                             {"army of the dead", {1, 1, 1, 0}},
                                             {"blood boil", {1, 0, 0, 0}},
                                             {"blood strike", {1, 0, 0, 0}},
                                             {"bone shield", {0, 0, 1, 0}},
                                             {"chains of ice", {0, 1, 0, 0}},
                                             {"chains of ice on target", {0, 1, 0, 0}},
                                             {"dancing rune weapon", {0, 0, 0, 60}},
                                             {"death and decay", {1, 1, 1, 0}},
                                             {"death coil", {0, 0, 0, 40}},
                                             {"death pact", {0, 0, 0, 40}},
                                             {"death strike", {0, 1, 1, 0}},
                                             {"frost strike", {0, 0, 0, 40}},
                                             {"ghoul frenzy", {0, 0, 1, 0}},
                                             {"heart strike", {1, 0, 0, 0}},
                                             {"howling blast", {0, 1, 1, 0}},
                                             {"icebound fortitude", {0, 0, 0, 20}},
                                             {"icy touch", {0, 1, 0, 0}},
                                             {"mark of blood", {1, 0, 0, 0}},
                                             {"obliterate", {0, 1, 1, 0}},
                                             {"pestilence", {1, 0, 0, 0}},
                                             {"plague strike", {0, 0, 1, 0}},
                                             {"rune strike", {0, 0, 0, 20}},
                                             {"rune tap", {1, 0, 0, 0}},
                                             {"scourge strike", {0, 1, 1, 0}},
                                             {"summon gargoyle", {0, 0, 0, 60}},
                                             {"unbreakable armor", {0, 1, 0, 0}},
                                             {"vampiric blood", {1, 0, 0, 0}}};

// The Damage cooldowns of 2 minutes or more: the big cooldown rule keeps them for a hard fight
std::set<std::string> const BIG = {"army of the dead", "hysteria", "raise dead", "summon gargoyle"};

struct Moment
{
    float health = 100.0f;
    uint32_t runic = 0;
    deathknight::RuneRules::Slots runes{{{Blood, 0}, {Blood, 0}, {Unholy, 0}, {Unholy, 0}, {Frost, 0}, {Frost, 0}}};
    int32_t frostFeverMs = 15000;  // -1: not on the target
    int32_t bloodPlagueMs = 15000;
    std::set<std::string> auras = {"horn of winter", "bone shield", "blood presence", "frost presence"};
    std::set<std::string> cooling = {"blood fury", "berserking", "arcane torrent"};
    std::set<std::string> unknown;
    std::set<std::string> options;   // strategies on the combat engine
    std::set<std::string> triggers;  // trigger terms and Instead triggers that hold, beside the modelled ones
    uint32_t enemies = 1;
    bool grouped = false;
    bool castAtBot = false;   // the target casts a spell of magic at the bot, and no interrupt is at hand
    bool relief = false;      // `relieve target` has a unit for Chains of Ice
    bool outOfReach = false;  // the target is out of melee reach
    bool hard = false;        // a hard fight, as the big cooldown rule reads it
    bool refused = false;     // a cast was just refused for runes
    bool pet = true;          // the ghoul is up, with Ghoul Frenzy on it
    bool ghoulFrenzy = true;
};

// The bot's runes set to a list of ready kinds, every other rune cooling for `coolingMs`
Moment WithReady(Moment moment, std::vector<uint8_t> ready, uint32_t coolingMs = 8000)
{
    for (deathknight::RuneRules::Slot& slot : moment.runes)
    {
        slot.cooldownMs = coolingMs;
        for (size_t i = 0; i < ready.size(); ++i)
            if (ready[i] == slot.kind)
            {
                slot.cooldownMs = 0;
                ready.erase(ready.begin() + i);
                break;
            }
    }
    // a kind no slot has of its own is a death rune: it takes the first cooling blood slot
    for (uint8_t const kind : ready)
        for (deathknight::RuneRules::Slot& slot : moment.runes)
            if (slot.cooldownMs && slot.kind == Blood)
            {
                slot = {kind, 0};
                break;
            }
    return moment;
}

bool Pays(Moment const& moment, std::string const& action)
{
    auto const found = PRICES.find(action);
    if (found == PRICES.end())
        return true;
    Price const& price = found->second;
    CastPay::Cost cost;
    cost.runeCost = true;
    // the core counts by RuneType
    cost.runes[Blood] = price.blood;
    cost.runes[Frost] = price.frost;
    cost.runes[Unholy] = price.unholy;
    for (size_t i = 0; i < moment.runes.size(); ++i)
        cost.slots[i] = {moment.runes[i].kind, moment.runes[i].cooldownMs == 0};
    return CastPay::RunesPaid(cost) && moment.runic >= price.runic;
}

bool RenewalLeft(int32_t leftMs) { return leftMs > static_cast<int32_t>(RENEWAL_LEAD_MS); }

// The rune terms by their rule, every other one as the moment sets it
bool TriggerHolds(Moment const& moment, std::string const& name)
{
    using namespace deathknight::RuneRules;
    if (name == "blood rune ready")
        return Ready(moment.runes, BLOOD) > 0;
    if (name == "blood rune cooling")
        return BloodCooling(moment.runes);
    if (name == "frost pair ready")
        return PairReady(moment.runes, FROST);
    if (name == "unholy pair ready")
        return PairReady(moment.runes, UNHOLY);
    if (name == "no rune")
        return NoneSoon(moment.runes) && moment.hard;
    if (name == "no gargoyle due")
        return moment.unknown.count("summon gargoyle") || !moment.hard ||
               !SavesForGargoyle(moment.cooling.count("summon gargoyle") ? 180000 : 0, moment.runic);
    if (name == "not beset")
        return !moment.triggers.count("beset");
    return moment.triggers.count(name) > 0;
}

bool TermHolds(Moment const& moment, spec::Term const& term)
{
    std::string const name(term.name);
    switch (term.atom)
    {
        case spec::Atom::HealthBelow:
            return moment.health < static_cast<float>(term.number);
        case spec::Atom::PowerAtLeast:
            return moment.runic >= term.number;
        case spec::Atom::Has:
            return moment.auras.count(name) > 0;
        case spec::Atom::Lacks:
            return !moment.auras.count(name);
        case spec::Atom::TargetHas:
            return name == "frost fever" ? moment.frostFeverMs > 0 : name == "blood plague" && moment.bloodPlagueMs > 0;
        case spec::Atom::Solo:
            return !moment.grouped;
        case spec::Atom::Grouped:
            return moment.grouped;
        case spec::Atom::CastAtMe:
            return moment.castAtBot;
        case spec::Atom::Trigger:
            return TriggerHolds(moment, name);
        default:
            return false;
    }
}

bool RuleHolds(Moment const& moment, spec::Row const& row)
{
    std::string const action(row.action);
    if (!row.instead.empty())
        return TriggerHolds(moment, std::string(row.instead));
    switch (row.kind)
    {
        case spec::Kind::Defensive:
            return moment.health < (row.health == spec::HealthTier::Critical ? CRITICAL_PCT
                                    : row.health == spec::HealthTier::Low    ? LOW_PCT
                                                                             : MEDIUM_PCT);
        case spec::Kind::Form:
            return !moment.auras.count(action);
        case spec::Kind::Renewal:
            if (row.effect == "frost fever")
                return !RenewalLeft(moment.frostFeverMs);
            if (row.effect == "blood plague")
                return !RenewalLeft(moment.bloodPlagueMs);
            if (row.subject == spec::Subject::Pet)
                return moment.pet && !moment.ghoulFrenzy;
            return !moment.auras.count(action);
        case spec::Kind::Proc:
            return moment.auras.count(std::string(row.effect)) > 0;
        case spec::Kind::Cooldown:
            return !BIG.count(action) || moment.hard;
        case spec::Kind::Recover:
            return moment.refused;
        case spec::Kind::Aoe:
            return moment.enemies >= row.count;
        case spec::Kind::Pet:
            return row.petUse == spec::PetUse::Summon && !moment.pet;
        case spec::Kind::Control:
            return row.controlUse == spec::ControlUse::Relieve && moment.relief;
        case spec::Kind::MoveTool:
            return row.purpose == spec::Purpose::Close && moment.outOfReach;
        case spec::Kind::Builder:
        case spec::Kind::Spender:
        case spec::Kind::Filler:
            return true;
        default:  // interrupts, taunts, race heals: no such event in a moment
            return false;
    }
}

// The row that plays: the first standing one that is due and can be paid
size_t Plays(spec::TableView const& table, Moment const& moment)
{
    for (size_t i = 0; i < table.count; ++i)
    {
        spec::Row const& row = table.rows[i];
        std::string const action(row.action);
        if (moment.unknown.count(action) || moment.cooling.count(action))
            continue;
        // the action refuses while a ghoul is out (CastRaiseDeadAction::isUseful)
        if (action == "raise dead" && moment.pet)
            continue;
        // the action refuses without a ghoul (CastDeathPactAction::isUseful)
        if (action == "death pact" && !moment.pet)
            continue;
        bool stands = row.option.empty() || moment.options.count(std::string(row.option));
        for (size_t n = 0; n < row.needCount; ++n)
        {
            bool const known = !moment.unknown.count(std::string(row.needs[n].spell));
            stands = stands && (row.needs[n].need == spec::Need::NotKnows ? !known : known);
        }
        for (size_t t = 0; stands && t < row.whenCount; ++t)
            stands = TermHolds(moment, row.when[t]);
        if (stands && RuleHolds(moment, row) && Pays(moment, action))
            return i;
    }
    return table.count;
}

std::string PlaysName(spec::TableView const& table, Moment const& moment)
{
    size_t const i = Plays(table, moment);
    return i < table.count ? std::string(table.rows[i].action) : std::string("nothing");
}

void Expect(spec::TableView const& table, Moment const& moment, std::string const& action, std::string const& what)
{
    std::string const got = PlaysName(table, moment);
    Check(got == action, std::string(table.name) + ": " + what + ": " + action + " expected, " + got + " played");
}

// A copy of a table with some rows edited: what the harness would see with a wrong row
struct Edited
{
    template <typename Edit>
    Edited(spec::TableView const& table, Edit&& edit) : rows(table.rows, table.rows + table.count), view(table)
    {
        for (spec::Row& row : rows)
            edit(row);
        view.rows = rows.data();
    }

    std::vector<spec::Row> rows;
    spec::TableView view;
};

void DropTerms(spec::Row& row, std::string_view action)
{
    if (row.action == action)
        row.whenCount = 0;
}

// KC20b-1: one big answer at a time above critical health, a ghoul only for Death Pact, the healing Death Strike
void TestSurvival()
{
    spec::TableView const blood = deathknight::BloodTable.View();
    spec::TableView const frost = deathknight::FrostTable.View();
    spec::TableView const unholy = deathknight::UnholyTable.View();

    Moment low;
    low.health = 40.0f;
    low.runic = 60;
    Expect(blood, low, "vampiric blood", "low health");
    low.cooling.insert("vampiric blood");
    low.auras.insert("vampiric blood");
    Expect(blood, low, "rune tap", "Icebound Fortitude waits while Vampiric Blood runs");
    Edited const both(blood, [](spec::Row& row) { DropTerms(row, "icebound fortitude"); });
    Check(PlaysName(both.view, low) == "icebound fortitude", "mutant: without the term both answers run at once");
    low.health = 20.0f;
    Expect(blood, low, "icebound fortitude", "at critical health it comes on top of Vampiric Blood");
    low.auras.erase("vampiric blood");
    low.health = 40.0f;
    Expect(blood, low, "icebound fortitude", "Vampiric Blood over and cooling");
    // the blood runes were spent, so Icebound Fortitude came first: Vampiric Blood waits for its end
    low.cooling.erase("vampiric blood");
    low.cooling.insert("icebound fortitude");
    low.auras.insert("icebound fortitude");
    Expect(blood, low, "rune tap", "Vampiric Blood waits while Icebound Fortitude runs");
    low.health = 20.0f;
    Expect(blood, low, "vampiric blood", "at critical health it comes on top of Icebound Fortitude");

    Moment critical;
    critical.pet = false;
    critical.health = 20.0f;
    critical.cooling.insert("icebound fortitude");
    critical.runic = 60;
    Expect(frost, critical, "raise dead", "critical health with the power for Death Pact");
    critical.pet = true;
    Expect(frost, critical, "death pact", "the ghoul is there");
    critical.pet = false;
    critical.cooling.insert("raise dead");
    Expect(frost, critical, "death strike", "no ghoul and Raise Dead cools: no Death Pact");
    critical.cooling.erase("raise dead");
    critical.runic = 30;
    Expect(frost, critical, "death strike", "no ghoul for a Death Pact it cannot pay");
    critical.runic = 60;
    critical.unknown.insert("death pact");
    Expect(frost, critical, "death strike", "no ghoul before Death Pact is learned");

    Moment hurt;
    hurt.health = 40.0f;
    hurt.cooling.insert(
        {"icebound fortitude", "anti-magic zone", "death and decay", "vampiric blood", "rune tap", "mark of blood"});
    Expect(frost, hurt, "death strike", "Death Strike heals at low health");
    Expect(unholy, hurt, "death strike", "Death Strike heals at low health");
    hurt.bloodPlagueMs = -1;
    Expect(unholy, hurt, "plague strike", "a missing disease comes back before the healing strike");
    hurt.frostFeverMs = -1;
    Expect(frost, hurt, "icy touch", "no healing strike without a disease");
    hurt.frostFeverMs = 15000;
    hurt.health = 60.0f;
    Expect(blood, WithReady(hurt, {Death, Frost}), "death strike", "at medium health it wins the tank's death rune");
    hurt.cooling.erase("mark of blood");
    Expect(blood, hurt, "mark of blood", "Mark of Blood at medium health");
}

// KC20c-1: the rune rules by the kind a rune has now
void TestRunes()
{
    using namespace deathknight::RuneRules;
    Slots runes{{{BLOOD, 0}, {DEATH, 0}, {UNHOLY, 0}, {UNHOLY, 4999}, {FROST, 0}, {FROST, 0}}};
    Check(Ready(runes, BLOOD) == 1 && Ready(runes, DEATH) == 1, "runes: a blood slot turned death is no blood rune");
    Check(PairReady(runes, FROST) && !PairReady(runes, UNHOLY), "runes: a pair is two ready runes of the kind");
    Check(!BloodCooling(runes), "runes: no blood rune cools");
    runes[0].cooldownMs = 5000;
    Check(BloodCooling(runes), "runes: a blood rune 5 s from ready is worth Blood Tap");
    runes[0].cooldownMs = 4999;
    runes[1].cooldownMs = 9000;
    Check(!BloodCooling(runes), "runes: one nearly ready and a cooling death rune are not");
}

// KC20c-1: Frost spends its pair at every level and keeps its death runes for it
void TestFrost()
{
    spec::TableView const frost = deathknight::FrostTable.View();
    Moment early;
    early.unknown = {"obliterate", "frost strike", "howling blast", "unbreakable armor", "army of the dead"};
    Expect(frost, early, "death strike", "level 58, all runes ready, diseases up");
    Expect(frost, WithReady(early, {Blood}), "blood strike", "level 58, a blood rune alone");
    Moment coil = WithReady(early, {});
    coil.runic = 60;
    Expect(frost, coil, "death coil", "no rune and no Frost Strike yet");
    Moment raw = early;
    raw.unknown.insert("death strike");
    Expect(frost, WithReady(raw, {Frost, Frost, Unholy}), "icy touch", "level 55 spends a frost pair");
    Expect(frost, WithReady(raw, {Unholy, Unholy, Frost}), "plague strike", "level 55 spends an unholy pair");

    Moment full;
    full.cooling.insert({"unbreakable armor", "horn of winter"});
    Expect(frost, full, "obliterate", "level 80, all runes ready");
    Expect(frost, WithReady(full, {Death, Frost}), "obliterate", "a death rune completes the pair");
    Moment const death = WithReady(full, {Death});
    Expect(frost, death, "melee", "a death rune alone waits for the pair");
    Edited const cheap(frost, [](spec::Row& row) { DropTerms(row, "blood strike"); });
    Check(PlaysName(cheap.view, death) == "blood strike", "mutant: without the term Blood Strike takes the death rune");
    Expect(frost, WithReady(full, {Frost}), "melee", "one frost rune waits for its unholy one");
    Moment rich = WithReady(full, {Blood});
    rich.runic = 90;
    Expect(frost, rich, "blood strike", "a blood rune turns into a death rune before runic power is spent");
    rich = WithReady(full, {});
    rich.runic = 90;
    Expect(frost, rich, "frost strike", "no rune, runic power to spend");
    rich.auras.insert("freezing fog");
    Expect(frost, WithReady(rich, {Frost, Unholy}), "obliterate", "the pair before Rime's free Howling Blast");
}

// KC20c-2: the hold for Death and Decay, from 2 s before it is ready to 4 s after, in a pack only
void TestDecayHold()
{
    using deathknight::RuneRules::DecayHold;
    DecayHold hold;
    Check(!hold.Holds(0, 1000, 5), "hold: never cast, never held");
    Check(!hold.Holds(15000, 1000, 5), "hold: just cast, the runes are free");
    Check(!hold.Holds(2100, 13900, 5), "hold: more than 2 s to go");
    Check(hold.Holds(1900, 14100, 3), "hold: 2 s before it is ready");
    Check(!hold.Holds(1900, 14100, 2), "hold: not for two enemies");
    Check(hold.Holds(0, 19000, 3), "hold: 3 s after it came ready and not cast yet");
    Check(!hold.Holds(0, 21000, 3), "hold: refused for 5 s, the runes are free again");
    Check(!hold.Holds(0, 19000, 3), "hold: a hold that is over stays over");
    // why AFTER_MS is not 0 and not endless: a hold that ends as the spell comes ready misses the cast, one without an
    // end starves the rows
    Check(DecayHold::AFTER_MS >= 1600, "hold: half of the casts come 1.6 s or more after it is ready");
    DecayHold wrap;
    wrap.Holds(3000, 0xFFFFFF00u, 3);
    Check(wrap.Holds(0, 3000, 3), "hold: the clock wraps round");
}

// KC20c-2: Unholy's strikes no longer wait for Death and Decay on one target
void TestUnholy()
{
    spec::TableView const unholy = deathknight::UnholyTable.View();
    Moment one;
    one.cooling.insert("horn of winter");
    one.triggers = {"no decay soon"};
    Expect(unholy, one, "scourge strike", "one target, all runes ready");
    Moment early = one;
    early.unknown = {"scourge strike", "bone shield", "summon gargoyle"};
    Expect(unholy, early, "death strike", "before Scourge Strike's talent");
    Expect(unholy, WithReady(one, {Blood}), "blood strike", "a blood rune alone");
    Expect(unholy, WithReady(one, {Death}), "melee", "a death rune alone waits for the pair");
    Moment coil = WithReady(one, {});
    coil.runic = 60;
    Expect(unholy, coil, "death coil", "no rune, runic power to spend");
    Moment frenzy = one;
    frenzy.ghoulFrenzy = false;
    Expect(unholy, frenzy, "ghoul frenzy", "the frenzy is off the ghoul");

    Moment pack = one;
    pack.enemies = 4;
    Expect(unholy, pack, "death and decay", "a pack");
    pack.cooling.insert("death and decay");
    pack.triggers.clear();
    pack.auras.insert("horn of winter");
    pack.cooling.insert("pestilence");
    Expect(unholy, pack, "melee", "a pack with Death and Decay due: every rune is left for it");
    pack.triggers = {"no decay soon"};
    pack.options.insert("unholy aoe");
    Expect(unholy, pack, "blood boil", "a pack with Death and Decay far off");
}

// KC20c-3: the tank's Icy Touch no longer eats Death Strike's frost rune
void TestBlood()
{
    spec::TableView const blood = deathknight::BloodTable.View();
    Moment tank;
    tank.cooling.insert({"horn of winter", "hysteria", "dancing rune weapon"});
    tank.triggers = {"no decay soon"};
    Expect(blood, tank, "heart strike", "all runes ready, diseases up");
    Expect(blood, WithReady(tank, {Frost, Unholy}), "death strike", "both blood runes cool, a pair is ready");
    Moment const lone = WithReady(tank, {Frost});
    Expect(blood, lone, "melee", "a frost rune alone waits for its unholy one");
    Edited const old(blood, [](spec::Row& row) { DropTerms(row, "icy touch"); });
    Check(PlaysName(old.view, lone) == "icy touch", "mutant: without the term Icy Touch takes the lone frost rune");
    Expect(blood, WithReady(tank, {Frost, Frost}), "icy touch", "two frost runes and no unholy one");
    Expect(blood, WithReady(tank, {Death, Frost, Unholy}), "heart strike", "a death rune goes to Heart Strike");
    Moment strike = tank;
    strike.unknown.insert("heart strike");
    Expect(blood, strike, "blood strike", "no Heart Strike in the build");
    Moment tap = WithReady(tank, {});
    tap.refused = true;
    Expect(blood, tap, "blood tap", "a blood rune with 8 s to go");
    Expect(blood, WithReady(tap, {}, 3000), "melee", "Blood Tap waits while the blood runes are nearly back");
    Moment power = WithReady(tank, {});
    power.cooling.insert("rune strike");
    power.runic = 50;
    Expect(blood, power, "melee", "20 runic power are kept back");
    power.runic = 60;
    Expect(blood, power, "death coil", "60 runic power");
    Moment young = tank;
    young.unknown.insert("frost presence");
    young.auras.erase("blood presence");
    Expect(blood, young, "blood presence", "before Frost Presence is learned");
    Moment known = tank;
    known.auras.erase("blood presence");
    Expect(blood, known, "heart strike", "Frost Presence is on: no Blood Presence");
}

// KC20d-1: Pestilence spreads what an enemy lacks, from the second enemy on, and renews with the glyph
void TestPestilence()
{
    using namespace deathknight::PestilenceRules;
    Check(Carries({3000, 3000}) && !Carries({2999, 9000}) && !Carries({9000, 0}),
          "pestilence: the target carries both diseases for 3 s or more");
    Other other;
    other.inRadius = true;
    Check(Wants(other), "pestilence: an enemy without a disease");
    other.diseases = {9000, 0};
    Check(Wants(other), "pestilence: an enemy that lacks one");
    other.takesBloodPlague = false;
    Check(!Wants(other), "pestilence: it lacks only what it is immune to");
    other.takesBloodPlague = true;
    other.diseases = {9000, 1000};
    Check(!Wants(other), "pestilence: an enemy with both");
    mutant = Mutant::OthersIgnored;
    Check(Wants(other), "mutant OthersIgnored (the spell repeated for nothing) is caught");
    mutant = Mutant::None;
    other.diseases = {};
    other.healthPct = 30.0f;
    Check(!Wants(other), "pestilence: an enemy nearly dead");
    other.healthPct = 100.0f;
    other.inRadius = false;
    Check(!Wants(other), "pestilence: an enemy out of its radius");

    for (spec::TableView const& table :
         {deathknight::BloodTable.View(), deathknight::FrostTable.View(), deathknight::UnholyTable.View()})
    {
        std::string const name(table.name);
        Moment two;
        two.triggers = {"no decay soon"};
        two.enemies = 2;
        Check(PlaysName(table, two) != "pestilence", name + ": two enemies with nothing to spread");
        two.triggers.insert("diseases to spread");
        Expect(table, two, "pestilence", "two enemies, one lacks a disease");
        two.enemies = 1;
        Check(PlaysName(table, two) != "pestilence", name + ": nothing to spread to");
        two.triggers = {"no decay soon", "pestilence glyph"};
        two.frostFeverMs = two.bloodPlagueMs = 1200;
        Expect(table, two, "pestilence", "the glyph renews both diseases before the disease rows do");
    }
}

// KC20e-1: the big cooldowns wait for a hard fight
void TestCooldowns()
{
    using namespace deathknight::RuneRules;
    spec::TableView const blood = deathknight::BloodTable.View();
    spec::TableView const frost = deathknight::FrostTable.View();
    spec::TableView const unholy = deathknight::UnholyTable.View();

    Moment low;
    low.health = 40.0f;
    low.cooling.insert({"vampiric blood", "icebound fortitude", "rune tap", "mark of blood"});
    low.triggers = {"no decay soon"};
    Expect(blood, low, "death strike", "low health is no reason for Army of the Dead");
    Moment beset;
    beset.auras.erase("frost presence");
    beset.triggers = {"no decay soon", "beset"};
    Expect(unholy, beset, "frost presence", "enemy players beat on it: armor (PvP survival VR17)");
    Expect(frost, beset, "frost presence", "enemy players beat on it: armor (PvP survival VR17)");
    Moment hard;
    hard.pet = false;
    hard.triggers = {"no decay soon"};
    hard.hard = true;
    hard.cooling.insert("hysteria");
    Expect(blood, hard, "army of the dead", "alone in a hard fight");
    hard.grouped = true;
    Expect(blood, hard, "heart strike", "not before a group");
    hard.unknown.insert("death pact");
    Expect(blood, hard, "raise dead", "a hard fight before Death Pact is known");
    hard.unknown.clear();
    Expect(frost, hard, "raise dead", "a hard fight");
    hard.pet = true;
    Expect(frost, hard, "army of the dead", "the ghoul is out");
    hard.pet = false;
    hard.hard = false;
    Expect(frost, hard, "obliterate", "an easy fight");

    using namespace deathknight::HysteriaRules;
    Check(SelfTakes(80.0f) && !SelfTakes(79.9f), "Hysteria: the bot itself from 80 % health");
    Check(MemberTakes(70.0f) && !MemberTakes(69.9f), "Hysteria: a member from 70 % health");

    Moment dry = WithReady(Moment{}, {});
    dry.triggers = {"no decay soon"};
    dry.refused = true;
    dry.cooling.insert(
        {"horn of winter", "raise dead", "army of the dead", "blood tap", "summon gargoyle", "hysteria"});
    for (spec::TableView const& table : {blood, frost, unholy})
    {
        dry.hard = true;
        Expect(table, dry, "empower rune weapon", "a hard fight and no rune soon");
        dry.hard = false;
        Expect(table, dry, "melee", "an easy fight keeps Empower Rune Weapon");
    }
    dry.hard = true;
    dry.runes[0].cooldownMs = EMPOWER_WAIT_MS;
    Expect(frost, dry, "melee", "a rune comes back within 3 s");

    Moment save = WithReady(Moment{}, {});
    save.triggers = {"no decay soon"};
    save.hard = true;
    save.runic = 50;
    save.cooling.insert({"army of the dead", "horn of winter"});
    Expect(unholy, save, "melee", "50 runic power are saved for the Gargoyle");
    Edited const spent(unholy, [](spec::Row& row) { DropTerms(row, "death coil"); });
    Check(PlaysName(spent.view, save) == "death coil",
          "mutant: without the term Death Coil takes the Gargoyle's power");
    save.runic = 60;
    Expect(unholy, save, "summon gargoyle", "60 runic power");
    save.cooling.insert("summon gargoyle");
    Expect(unholy, save, "death coil", "the Gargoyle is out");
    save.cooling.erase("summon gargoyle");
    save.hard = false;
    Expect(unholy, save, "death coil", "an easy fight saves nothing");
    Check(SavesForGargoyle(5000, 79) && !SavesForGargoyle(5001, 40) && !SavesForGargoyle(0, 80),
          "the Gargoyle's power is saved from 5 s before it is ready, below 80");
}

// KC20b-2: the answers to a cast, to a member's chaser and to a target out of reach
void TestAnswers()
{
    for (spec::TableView const& table :
         {deathknight::BloodTable.View(), deathknight::FrostTable.View(), deathknight::UnholyTable.View()})
    {
        std::string const name(table.name);
        std::vector<std::string> interrupts;
        for (size_t i = 0; i < table.count; ++i)
            if (table.rows[i].kind == spec::Kind::Interrupt)
                interrupts.push_back(std::string(table.rows[i].action));
        Check(interrupts == std::vector<std::string>{"mind freeze", "mind freeze on enemy healer", "strangulate",
                                                     "strangulate on enemy healer"},
              name + ": Mind Freeze, then Strangulate, each on the target and on an enemy healer");

        Moment cast;
        cast.runic = 60;
        cast.castAtBot = true;
        Expect(table, cast, "anti-magic shell", "a magic cast at the bot");
        cast.castAtBot = false;
        cast.health = 40.0f;
        cast.cooling.insert({"icebound fortitude", "anti-magic zone", "vampiric blood", "rune tap", "mark of blood",
                             "army of the dead"});
        Check(PlaysName(table, cast) != "anti-magic shell", name + ": no shell for low health alone");

        Moment away;
        away.outOfReach = true;
        Check(PlaysName(table, away) != "death grip", name + ": no grip that is not wanted");
        away.triggers = {"grip wanted", "target gets away"};
        Expect(table, away, "death grip", "the target out of reach");
        away.cooling.insert("death grip");
        Expect(table, away, "chains of ice on target", "Death Grip cools and the target gets away");

        bool const tank = table.role == spec::Role::Tank;
        Moment chaser;
        chaser.grouped = true;
        chaser.relief = true;
        Check(PlaysName(table, chaser) != "chains of ice",
              name + ": an enemy that runs at the bot itself is not slowed");
        chaser.triggers.insert("chaser of a member");
        Check((PlaysName(table, chaser) == "chains of ice") == !tank,
              name + ": a member's chaser is slowed, not by a tank");
    }
}
}  // namespace

int main()
{
    TestSurvival();
    TestAnswers();
    TestRunes();
    TestFrost();
    TestDecayHold();
    TestUnholy();
    TestBlood();
    TestPestilence();
    TestCooldowns();
    std::cout << "spec-death-knight: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
