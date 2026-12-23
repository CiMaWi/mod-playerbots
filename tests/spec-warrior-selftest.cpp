/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the warrior's three tables (class combat KC19c to KC19e): which row plays in a modelled moment. A
// moment is the bot's level (which spells it knows), rage, stance, auras and cooldowns, the target's debuffs and the
// enemies around; the walk asks each row of the real table its kind's rule as far as the model knows it, its terms, its
// requirements and its price, in the table's order, and gives the first row that can be cast. Exit code 1 on a failed
// check.
// Build (module root; the include folders as tests/selftests.json lists them):
//   clang++ -std=c++20 -I src/Bot/Engine/Table -I src/Ai/Base/Table -I tests/stubs/table
//   -I src/Ai/Class/Warrior/Table tests/spec-warrior-selftest.cpp

#define CHARGE_STANCE_MUTANTS

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "ArmsTable.h"
#include "ChargeStanceRules.h"
#include "FuryTable.h"
#include "ProtectionTable.h"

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

// A spell's level (trainer or first talent point) and its rage. A spell the list does not name is unknown to every bot
struct Spell
{
    uint32_t level = 0;
    uint32_t rage = 0;
    std::string_view spec;  // a talent: the table whose build learns it
};

std::map<std::string, Spell> const SPELLS = {{"battle shout", {1, 10, {}}},
                                             {"battle stance", {1, 0, {}}},
                                             {"berserker rage", {32, 0, {}}},
                                             {"berserker stance", {30, 0, {}}},
                                             {"bladestorm", {60, 25, "arms"}},
                                             {"bloodrage", {10, 0, {}}},
                                             {"bloodthirst", {40, 20, "fury"}},
                                             {"challenging shout", {26, 5, {}}},
                                             {"charge", {4, 0, {}}},
                                             {"cleave", {20, 20, {}}},
                                             {"commanding shout", {68, 10, {}}},
                                             {"concussion blow", {30, 15, "prot"}},
                                             {"defensive stance", {10, 0, {}}},
                                             {"demoralizing shout", {14, 10, {}}},
                                             {"devastate", {50, 15, "prot"}},
                                             {"disarm", {18, 15, {}}},
                                             {"enraged regeneration", {75, 15, {}}},
                                             {"execute", {24, 15, {}}},
                                             {"hamstring", {8, 10, {}}},
                                             {"heroic strike", {1, 15, {}}},
                                             {"heroic throw", {80, 0, {}}},
                                             {"intercept", {30, 10, {}}},
                                             {"mocking blow", {16, 10, {}}},
                                             {"mortal strike", {40, 30, "arms"}},
                                             {"overpower", {12, 5, {}}},
                                             {"rend", {4, 10, {}}},
                                             {"revenge", {14, 5, {}}},
                                             {"shattering throw", {71, 25, {}}},
                                             {"shield block", {16, 0, {}}},
                                             {"shield slam", {40, 20, {}}},
                                             {"shockwave", {60, 15, "prot"}},
                                             {"slam", {30, 15, {}}},
                                             {"spell reflection", {64, 15, {}}},
                                             {"sunder armor", {10, 15, {}}},
                                             {"sweeping strikes", {30, 30, "arms"}},
                                             {"taunt", {10, 0, {}}},
                                             {"thunder clap", {6, 20, {}}},
                                             {"victory rush", {6, 0, {}}},
                                             {"vigilance", {40, 0, "prot"}},
                                             {"whirlwind", {36, 25, {}}}};

// An action's spell where the names differ
std::string SpellOf(std::string const& action)
{
    if (action == "rend on attacker")
        return "rend";
    if (action == "demoralizing shout without life time check")
        return "demoralizing shout";
    if (action == "shockwave on snare target")
        return "shockwave";
    return action;
}

struct Moment
{
    uint32_t level = 80;
    uint32_t rage = 0;
    float health = 100.0f;
    float targetHealth = 100.0f;
    std::string stance;    // empty: the one the table's Form row wants
    bool inCombat = true;  // the core's combat
    bool warbringer = false;
    std::set<std::string> auras;                   // on the bot
    std::set<std::string> targetAuras = {"rend"};  // on the target, the bot's own among them
    std::set<std::string> cooling = {"shield block", "vigilance"};
    std::set<std::string> unknown;
    std::set<std::string> triggers;  // trigger terms that hold, beside the modelled ones
    uint32_t enemies = 1;
    bool grouped = false;
    bool relief = false;       // `relieve target` has a unit
    bool lost = false;         // the target turned to a member
    bool outOfReach = false;   // the target is out of melee reach
    bool refused = false;      // a cast was just refused for rage
    bool keepsThrow = false;   // Heroic Throw is a silence kept for a player's cast
    bool rendMissing = false;  // another attacker carries no Rend of the bot
};

bool Knows(spec::TableView const& table, Moment const& moment, std::string const& action)
{
    std::string const name = SpellOf(action);
    auto const found = SPELLS.find(name);
    return found != SPELLS.end() && moment.level >= found->second.level && !moment.unknown.count(name) &&
           (found->second.spec.empty() || found->second.spec == table.name);
}

warrior::ChargeStanceRules::Facts ChargeFacts(Moment const& moment)
{
    return {moment.level >= SPELLS.at("charge").level, moment.warbringer, moment.cooling.count("charge") > 0,
            moment.inCombat};
}

bool TriggerHolds(Moment const& moment, std::string const& name)
{
    if (name == "charge over")
        return warrior::ChargeStanceRules::ChargeOver(ChargeFacts(moment));
    if (name == "heroic throw free")
        return !moment.keepsThrow;
    if (name == "sunder armor")
        return !moment.targetAuras.count("sunder armor");
    if (name == "bloodrage")
        return moment.health >= MEDIUM_PCT && moment.rage < 20;
    return moment.triggers.count(name) > 0;
}

bool TermHolds(Moment const& moment, spec::Term const& term)
{
    std::string const name(term.name);
    switch (term.atom)
    {
        case spec::Atom::HealthBelow:
            return moment.health < static_cast<float>(term.number);
        case spec::Atom::TargetHealthBelow:
            return moment.targetHealth < static_cast<float>(term.number);
        case spec::Atom::PowerAtLeast:
            return moment.rage >= term.number;
        case spec::Atom::Has:
            return moment.auras.count(name) > 0;
        case spec::Atom::Lacks:
            return !moment.auras.count(name);
        case spec::Atom::Attackers:
            return moment.enemies >= term.number;
        case spec::Atom::Solo:
            return !moment.grouped;
        case spec::Atom::Grouped:
            return moment.grouped;
        case spec::Atom::Trigger:
            return TriggerHolds(moment, name);
        default:
            return false;
    }
}

bool RuleHolds(Moment const& moment, spec::Row const& row)
{
    std::string const effect = row.effect.empty() ? SpellOf(std::string(row.action)) : std::string(row.effect);
    if (!row.instead.empty())
        return TriggerHolds(moment, std::string(row.instead));
    switch (row.kind)
    {
        case spec::Kind::Defensive:
        case spec::Kind::Heal:
            return moment.health < (row.health == spec::HealthTier::Critical ? CRITICAL_PCT
                                    : row.health == spec::HealthTier::Low    ? LOW_PCT
                                                                             : MEDIUM_PCT);
        case spec::Kind::Form:
            return !moment.stance.empty() && moment.stance != row.action;
        case spec::Kind::Renewal:
            if (row.subject == spec::Subject::Attacker)
                return moment.rendMissing;
            if (row.subject == spec::Subject::Self || row.subject == spec::Subject::Party)
                return !moment.auras.count(effect);
            return !moment.targetAuras.count(effect);
        case spec::Kind::Proc:
            return moment.auras.count(effect) > 0;
        case spec::Kind::Recover:
            return moment.refused;
        case spec::Kind::Aoe:
            return moment.enemies >= row.count;
        case spec::Kind::Control:
            return row.controlUse == spec::ControlUse::Relieve && moment.relief;
        case spec::Kind::MoveTool:
            return row.purpose == spec::Purpose::Close && moment.outOfReach;
        case spec::Kind::Taunt:
            return moment.lost;
        case spec::Kind::Builder:
        case spec::Kind::Spender:
        case spec::Kind::Filler:
            return true;
        default:  // interrupts, dispels, cooldowns: no such event in a moment
            return false;
    }
}

// What an action asks beside its row
bool ActionPossible(spec::TableView const& table, Moment const& moment, spec::Row const& row)
{
    std::string const action(row.action);
    if (action == "melee")
        return !moment.outOfReach;
    if (!Knows(table, moment, action) || moment.cooling.count(SpellOf(action)))
        return false;
    // CastSunderArmorAction::isUseful: in a group only
    if (action == "sunder armor" && !moment.grouped)
        return false;
    // the core's stance and combat checks of the two approach tools
    if (action == "charge" && !moment.warbringer && (moment.inCombat || moment.stance != "battle stance"))
        return false;
    if (action == "intercept" && moment.stance != "berserker stance")
        return false;
    // CastMeleeSpellAction::isUseful, as far as a moment out of reach asks it
    if (moment.outOfReach && (row.kind == spec::Kind::Spender || row.kind == spec::Kind::Aoe ||
                              (row.kind == spec::Kind::Taunt && action != "taunt" && action != "heroic throw")))
        return false;
    return moment.rage >= SPELLS.at(SpellOf(action)).rage;
}

// The row that plays: the first standing one that is due and can be paid
size_t Plays(spec::TableView const& table, Moment const& moment)
{
    for (size_t i = 0; i < table.count; ++i)
    {
        spec::Row const& row = table.rows[i];
        bool stands = true;
        for (size_t n = 0; n < row.needCount; ++n)
        {
            if (row.needs[n].need == spec::Need::Wields)
                continue;
            bool const known = Knows(table, moment, std::string(row.needs[n].spell));
            stands = stands && (row.needs[n].need == spec::Need::NotKnows ? !known : known);
        }
        for (size_t t = 0; stands && t < row.whenCount; ++t)
            stands = TermHolds(moment, row.when[t]);
        if (stands && RuleHolds(moment, row) && ActionPossible(table, moment, row))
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

// Every rage gate of an action set to one number
void Gate(spec::Row& row, std::string_view action, uint32_t rage)
{
    for (size_t t = 0; row.action == action && t < row.whenCount; ++t)
        if (row.when[t].atom == spec::Atom::PowerAtLeast)
            row.when[t].number = rage;
}

size_t RowsOf(spec::TableView const& table, std::string_view action)
{
    size_t rows = 0;
    for (size_t i = 0; i < table.count; ++i)
        rows += table.rows[i].action == action;
    return rows;
}

// A fighting warrior with its shout up and Rend on the target
Moment Fight(uint32_t level, uint32_t rage)
{
    Moment moment;
    moment.level = level;
    moment.rage = rage;
    moment.auras = {"battle shout", "commanding shout"};
    return moment;
}

// KC19c-1 (KC.240, KC.241): rage is held only for what the warrior knows, and Mortal Strike and Bloodthirst play when
// they are ready
void TestArmsRage()
{
    spec::TableView const arms = warrior::ArmsTable.View();
    Expect(arms, Fight(10, 30), "heroic strike", "level 10 at 30 rage");
    Expect(arms, Fight(10, 29), "melee", "level 10 leaves one cheap button");
    Expect(arms, Fight(20, 30), "heroic strike", "level 20 at 30 rage");
    Expect(arms, Fight(30, 25), "slam", "level 30, Slam known and nothing to hold for");
    Expect(arms, Fight(30, 24), "melee", "level 30 leaves one cheap button");

    Moment sixty = Fight(60, 40);
    sixty.cooling.insert("bladestorm");
    Expect(arms, sixty, "mortal strike", "level 60 at 40 rage");
    sixty.targetAuras.insert("mortal strike");
    Expect(arms, sixty, "mortal strike", "its debuff on the target is no reason to wait");
    sixty.cooling.insert("mortal strike");
    Expect(arms, sixty, "melee", "level 60 at 40 rage, Mortal Strike cooling");
    sixty.rage = 45;
    Expect(arms, sixty, "slam", "45 rage leave Mortal Strike's 30");
    sixty.triggers.insert("overpower");
    Expect(arms, sixty, "overpower", "Overpower before Slam");
    sixty.triggers.clear();
    sixty.cooling.insert("slam");
    sixty.rage = 59;
    Expect(arms, sixty, "melee", "Heroic Strike waits for 60 once Slam is known");
    sixty.rage = 60;
    Expect(arms, sixty, "heroic strike", "60 rage");

    Moment pack = Fight(60, 49);
    pack.enemies = 2;
    pack.targetAuras.insert({"thunder clap", "demoralizing shout"});
    pack.cooling = {"bladestorm", "sweeping strikes", "thunder clap", "demoralizing shout", "mortal strike", "slam"};
    Expect(arms, pack, "melee", "Cleave waits too while Mortal Strike is known");
    pack.rage = 50;
    Expect(arms, pack, "cleave", "50 rage leave Mortal Strike's 30");
    pack.level = 20;
    pack.rage = 20;
    Expect(arms, pack, "cleave", "level 20: Cleave at its cost");

    Edited const old(arms,
                     [](spec::Row& row)
                     {
                         Gate(row, "heroic strike", 60);
                         Gate(row, "slam", 60);
                     });
    Check(PlaysName(old.view, Fight(10, 50)) == "melee" && PlaysName(old.view, Fight(30, 50)) == "melee",
          "arms: the mutant with the old 60 rage gates waits at 50 rage");
    Check(RowsOf(arms, "mortal strike") == 2 && RowsOf(arms, "overpower") == 1,
          "arms: one Mortal Strike row, one more against a side with a healer, one Overpower row");
}

void TestFuryRage()
{
    spec::TableView const fury = warrior::FuryTable.View();
    Expect(fury, Fight(10, 30), "heroic strike", "level 10 at 30 rage");
    Expect(fury, Fight(10, 29), "melee", "level 10 leaves one cheap button");
    Expect(fury, Fight(35, 30), "heroic strike", "level 35: Slam is Bloodsurge's, Heroic Strike takes the rage");

    Moment sixty = Fight(60, 40);
    Expect(fury, sixty, "bloodthirst", "level 60");
    sixty.auras.insert("bloodthirst");
    Expect(fury, sixty, "bloodthirst", "its buff on the bot is no reason to wait");
    sixty.cooling.insert("bloodthirst");
    Expect(fury, sixty, "whirlwind", "Bloodthirst cooling");
    sixty.cooling.insert("whirlwind");
    sixty.rage = 39;
    Expect(fury, sixty, "melee", "Whirlwind known: Heroic Strike waits for 40");
    sixty.rage = 40;
    Expect(fury, sixty, "heroic strike", "40 rage");
    sixty.triggers.insert("instant slam");
    Expect(fury, sixty, "slam", "Bloodsurge");

    Edited const old(fury, [](spec::Row& row) { Gate(row, "heroic strike", 40); });
    Check(PlaysName(old.view, Fight(10, 35)) == "melee", "fury: the mutant with the old 40 rage gate waits at 35 rage");
    Check(RowsOf(fury, "bloodthirst") == 1 && RowsOf(fury, "slam") == 1, "fury: one Bloodthirst and one Slam row");
}

// KC19c-2 (KC.240, KC.244): Shield Slam and Revenge at their cost, first; Devastate, Sunder Armor and Cleave leave
// Shield Slam's rage; Rend only below it
void TestProtectionRage()
{
    spec::TableView const prot = warrior::ProtectionTable.View();
    Moment low = Fight(10, 30);
    low.targetAuras.insert({"thunder clap", "demoralizing shout", "disarm"});
    Expect(prot, low, "heroic strike", "level 10 alone at 30 rage");
    low.rage = 29;
    Expect(prot, low, "melee", "level 10 leaves one cheap button");
    low.grouped = true;
    low.rage = 15;
    Expect(prot, low, "sunder armor", "level 10 in a group: Sunder Armor at its cost");
    low.targetAuras.erase("rend");
    Expect(prot, low, "sunder armor", "the missing Sunder Armor before Rend");
    low.targetAuras.insert("sunder armor");
    Expect(prot, low, "rend", "Rend before the filler while Shield Slam is unknown");

    Moment sixty = Fight(60, 25);
    sixty.targetAuras.insert({"thunder clap", "demoralizing shout", "disarm", "sunder armor"});
    Expect(prot, sixty, "shield slam", "level 60 at 25 rage");
    sixty.cooling.insert("shield slam");
    Expect(prot, sixty, "melee", "Shield Slam cooling: 25 rage stay for it");
    sixty.triggers.insert("revenge");
    Expect(prot, sixty, "revenge", "Revenge at its cost");
    sixty.triggers.clear();
    sixty.targetAuras.erase("rend");
    Expect(prot, sixty, "melee", "no Rend once Shield Slam is known");
    sixty.rage = 34;
    Expect(prot, sixty, "melee", "34 rage would leave less than Shield Slam's 20");
    sixty.rage = 35;
    Expect(prot, sixty, "devastate", "35 rage");
    sixty.targetAuras.erase("sunder armor");
    sixty.rage = 15;
    Expect(prot, sixty, "devastate", "the debuff is missing: Devastate at its cost");
    sixty.targetAuras.insert("sunder armor");
    sixty.targetAuras.erase("thunder clap");
    sixty.rage = 25;
    Expect(prot, sixty, "thunder clap", "Thunder Clap keeps its slow up");

    Moment forty = Fight(45, 32);
    forty.targetAuras.insert({"thunder clap", "demoralizing shout", "disarm"});
    Expect(prot, forty, "shield slam", "level 45 at 32 rage");
    forty.cooling.insert("shield slam");
    forty.grouped = true;
    forty.targetAuras.insert("sunder armor");
    Expect(prot, forty, "melee", "level 45, Shield Slam cooling: Sunder Armor waits");
    forty.rage = 35;
    Expect(prot, forty, "sunder armor", "level 45 at 35 rage, no Devastate yet");

    Moment pack = Fight(45, 39);
    pack.enemies = 2;
    pack.targetAuras.insert({"thunder clap", "demoralizing shout", "disarm"});
    pack.cooling.insert({"shield slam", "thunder clap", "demoralizing shout"});
    Expect(prot, pack, "melee", "Cleave waits while Shield Slam is known");
    pack.rage = 40;
    Expect(prot, pack, "cleave", "40 rage leave Shield Slam's 20");
    pack.level = 20;
    pack.rage = 20;
    Expect(prot, pack, "cleave", "level 20: Cleave at its cost");

    Edited const old(prot,
                     [](spec::Row& row)
                     {
                         if (row.action == "shield slam" && row.kind == spec::Kind::Spender)
                             row = row.When(spec::PowerAtLeast(40));
                     });
    sixty.targetAuras.insert("thunder clap");
    sixty.cooling.erase("shield slam");
    Check(PlaysName(old.view, sixty) == "melee", "prot: the mutant with the old 40 rage gate waits at 25 rage");
    Check(!RowsOf(prot, "victory rush") && !RowsOf(prot, "sweeping strikes") && !RowsOf(prot, "bladestorm") &&
              RowsOf(prot, "revenge") == 1 && RowsOf(prot, "demoralizing shout") == 1,
          "prot: no row it can never press, one Revenge and one Demoralizing Shout row");
}

// KC19d-1 (KC.247): Battle Stance at rest, Charge, then the spec's stance
void TestChargeFromRest()
{
    using namespace warrior::ChargeStanceRules;
    Facts const rest{true, false, false, false};
    Check(StanceDue(rest, false, false, 0) && StanceDue(rest, false, false, 10), "charge stance: due at rest");
    Check(!StanceDue(rest, false, false, 11), "charge stance: not with more rage than a swap keeps");
    Check(!StanceDue(rest, true, false, 0), "charge stance: not in Battle Stance already");
    Check(!StanceDue(rest, false, true, 0), "charge stance: not on a mount");
    Check(StanceDue({true, false, true, false}, false, false, 0), "charge stance: a cooling Charge comes back at rest");
    Check(!StanceDue({true, false, false, true}, false, false, 0), "charge stance: not in a fight");
    Check(!StanceDue({true, true, false, false}, false, false, 0), "charge stance: Warbringer needs none");
    Check(!StanceDue({false, false, false, false}, false, false, 0), "charge stance: not before Charge is known");

    spec::TableView const fury = warrior::FuryTable.View();
    spec::TableView const prot = warrior::ProtectionTable.View();
    Moment pull = Fight(60, 0);
    pull.inCombat = false;
    pull.outOfReach = true;
    pull.stance = "battle stance";
    Expect(fury, pull, "charge", "a pull from rest");
    pull.cooling.insert("charge");
    Expect(fury, pull, "berserker stance", "Charge is used");
    pull.cooling.erase("charge");
    pull.inCombat = true;
    Expect(fury, pull, "berserker stance", "attacked at rest");
    mutant = Mutant::NeverOver;
    Check(PlaysName(fury, pull) != "berserker stance", "fury: mutant NeverOver (it stays in Battle Stance) is caught");
    mutant = Mutant::None;
    pull.stance = "berserker stance";
    pull.inCombat = false;
    pull.rage = 20;
    Expect(fury, pull, "intercept", "rage in hand kept its stance at rest: Intercept opens");
    mutant = Mutant::AnyRage;
    Check(StanceDue(rest, false, false, 20), "charge stance: mutant AnyRage (20 rage are shed) is caught");
    mutant = Mutant::None;

    Moment tank = Fight(30, 0);
    tank.inCombat = false;
    tank.outOfReach = true;
    tank.stance = "battle stance";
    Expect(prot, tank, "charge", "a pull from rest");
    tank.inCombat = true;
    Expect(prot, tank, "defensive stance", "the fight began");
    tank.inCombat = false;
    tank.level = 60;
    tank.warbringer = true;
    Expect(prot, tank, "defensive stance", "Warbringer: no reason to stay in Battle Stance");
    tank.stance = "defensive stance";
    Expect(prot, tank, "charge", "Warbringer charges from Defensive Stance");
}

// KC19d-2 (KC.245): Mocking Blow while Taunt cools, no second owner of an enemy on a member, Challenging Shout in a
// group only
void TestTaunts()
{
    spec::TableView const prot = warrior::ProtectionTable.View();
    Moment moment = Fight(40, 50);
    moment.grouped = true;
    moment.lost = true;
    Expect(prot, moment, "taunt", "the target turned to a member");
    moment.cooling.insert("taunt");
    Expect(prot, moment, "mocking blow", "Taunt cooling");
    moment.cooling.insert("mocking blow");
    Expect(prot, moment, "shield slam", "both taunts cooling: the threat of a Shield Slam");
    moment.cooling.erase("mocking blow");
    moment.rage = 9;
    moment.level = 80;
    Expect(prot, moment, "heroic throw", "no rage for Mocking Blow");
    moment.rage = 50;
    moment.outOfReach = true;
    Expect(prot, moment, "heroic throw", "the enemy is out of Mocking Blow's reach");
    // class matchups VM10: no taunt or closer spends the throw that waits for a player's cast
    moment.keepsThrow = true;
    for (size_t i = 0; i < prot.count; ++i)
        if (prot.rows[i].action == "heroic throw" && prot.rows[i].kind != spec::Kind::Interrupt)
            Check(prot.rows[i].whenCount == 1 && !TermHolds(moment, prot.rows[i].when[0]),
                  "prot: Heroic Throw kept for a cast is no taunt and no closer");
    for (size_t i = 0; i < prot.count; ++i)
        Check(prot.rows[i].instead != "taunt on snare target", "prot: no taunt row beside the taunt rule");

    Moment pack = Fight(60, 50);
    pack.enemies = 4;
    pack.cooling.insert({"thunder clap", "shockwave"});
    pack.targetAuras.insert("thunder clap");
    pack.grouped = true;
    Expect(prot, pack, "challenging shout", "four enemies on a group");
    pack.grouped = false;
    Check(PlaysName(prot, pack) != "challenging shout", "prot: no Challenging Shout alone");
}

// KC19e-1 (KC.246): Sunder Armor and Bladestorm on one enemy only for a long fight, Shattering Throw a plain row, and
// no row of a talent no Arms build has
void TestLongFights()
{
    spec::TableView const arms = warrior::ArmsTable.View();
    spec::TableView const fury = warrior::FuryTable.View();
    Moment moment = Fight(60, 30);
    moment.grouped = true;
    moment.cooling.insert({"mortal strike", "slam"});
    Expect(arms, moment, "melee", "an enemy that dies soon");
    moment.triggers.insert("long target life");
    Expect(arms, moment, "bladestorm", "a long fight");
    moment.cooling.insert("bladestorm");
    Expect(arms, moment, "sunder armor", "a long fight, Bladestorm cooling");
    moment.triggers.clear();
    moment.cooling.erase("bladestorm");
    moment.cooling.insert({"sweeping strikes", "thunder clap"});
    moment.enemies = 2;
    Expect(arms, moment, "bladestorm", "two enemies, however long they live");

    Moment berserker = Fight(60, 30);
    berserker.grouped = true;
    berserker.cooling.insert({"bloodthirst", "whirlwind"});
    Expect(fury, berserker, "melee", "an enemy that dies soon");
    berserker.triggers.insert("long target life");
    Expect(fury, berserker, "sunder armor", "a long fight");

    Moment immune = Fight(80, 100);
    immune.triggers = {"shattering throw trigger", "victory rush"};
    Expect(arms, immune, "shattering throw", "an immune enemy");
    for (size_t i = 0; i < arms.count; ++i)
        Check(arms.rows[i].kind != spec::Kind::Dispel, "arms: Shattering Throw is no dispel");
    Check(!RowsOf(arms, "death wish") && !RowsOf(arms, "shockwave") && !RowsOf(arms, "shockwave on snare target"),
          "arms: no row of another build's talent");
}
}  // namespace

int main()
{
    TestArmsRage();
    TestFuryRage();
    TestProtectionRage();
    TestChargeFromRest();
    TestTaunts();
    TestLongFights();
    std::cout << "spec-warrior: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
