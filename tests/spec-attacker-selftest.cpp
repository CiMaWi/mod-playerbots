/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Class combat KC5a-5 (KC.20): the attacker subject (src/Ai/Base/Table/AttackerRowRules.h) and the converted rows of
// the real class tables. The unit follows the row action's own target value: Rend's melee pick takes the attacker in
// melee before a healthier ranged one, a spell-range dot the healthiest; with two attackers, one carrying the bot's
// effect, the row is due on the other, with both carrying it on none, and another caster's effect does not count; the
// effect is the row's `.Effect`, not the action's name (Vampiric Touch is not due on a unit that carries it). Over the
// 33 class tables: no row keeps an absorbed Instead (`shadow word: pain on attacker`, `vampiric touch on attacker`,
// `rend on attacker`, and since A3 (KC5a-6) `serpent sting on attacker`, `corruption on attacker`), no Renewal row of
// an `on attacker` action keeps subject Target, the thirteen converted rows are Renewal rows of subject Attacker with
// their aura as `.Effect`, and no row waits for A3 any more (its per-caster exclusions: spec-exclusive). Mutants: the
// unit fixed to `attacker without aura` (Rend picks a ranged attacker), the effect from the action's name (Vampiric
// Touch always due). Exit code 1 on a failed check.

#define SPEC_ATTACKER_MUTANTS

#include <cstdint>
#include <iostream>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ArmsTable.h"
#include "AttackerRowRules.h"
#include "BeastMasteryTable.h"
#include "DeathKnightBloodTable.h"
#include "DeathKnightFrostTable.h"
#include "DeathKnightUnholyTable.h"
#include "DiscTable.h"
#include "DruidBalanceTable.h"
#include "DruidBearTable.h"
#include "DruidCatTable.h"
#include "DruidRestoTable.h"
#include "ElementalTable.h"
#include "EnhancementTable.h"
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
#include "ProtectionTable.h"
#include "RestoTable.h"
#include "RetributionTable.h"
#include "RogueAssassinationTable.h"
#include "RogueCombatTable.h"
#include "ShadowTable.h"
#include "SpecTable.h"
#include "SurvivalTable.h"
#include "WarlockAfflictionTable.h"
#include "WarlockDemonologyTable.h"
#include "WarlockDestructionTable.h"

using namespace AttackerRowRules;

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

constexpr uint32_t LEAD_MS = 1500;

// What the row reads: the unit its action's value names (through UnitValue, as Resolve asks it), then the rule there
int RowUnit(Foe const* foes, size_t count, Pick actionPick, std::string_view spell)
{
    Pick const pick = UnitValue(actionPick, [] { return Pick::Attacker; });
    return PickFoe(foes, count, pick, spell);
}

bool RowDue(Foe const* foes, size_t count, Pick actionPick, std::string_view spell, std::string_view effect)
{
    int const i = RowUnit(foes, count, actionPick, spell);
    return i >= 0 && DueOn(foes[i], effect, LEAD_MS);
}

// A caster behind the warrior's target: healthier, in spell range, out of melee
Foe Ranged() { return Foe{9000, true, false, {}, {}, -1}; }
Foe Melee() { return Foe{5000, true, true, {}, {}, -1}; }

void UnitFollowsAction()
{
    Foe const foes[] = {Ranged(), Melee()};
    Check(RowUnit(foes, 2, Pick::MeleeAttacker, "rend") == 1, "unit: rend's melee pick takes the attacker in melee");
    Check(RowUnit(foes, 2, Pick::Attacker, "corruption") == 0, "unit: a spell-range dot takes the healthiest attacker");
    Foe const far[] = {Ranged()};
    Check(RowUnit(far, 1, Pick::MeleeAttacker, "rend") < 0, "unit: no attacker in melee, no unit for rend");
    Check(!RowDue(far, 1, Pick::MeleeAttacker, "rend", "rend"), "unit: and the row is not due");
}

void TwoAttackers()
{
    Foe dotted = Melee();
    dotted.health = 8000;
    dotted.ownAura = "shadow word: pain";
    dotted.leftMs = 12000;
    Foe const clean = Melee();
    Foe const pair[] = {dotted, clean};
    Check(RowUnit(pair, 2, Pick::Attacker, "shadow word: pain") == 1,
          "two attackers: the one without the bot's effect is the unit");
    Check(RowDue(pair, 2, Pick::Attacker, "shadow word: pain", "shadow word: pain"),
          "two attackers: the row is due on the other");

    Foe both = clean;
    both.ownAura = "shadow word: pain";
    both.leftMs = 15000;
    Foe const carried[] = {dotted, both};
    Check(!RowDue(carried, 2, Pick::Attacker, "shadow word: pain", "shadow word: pain"),
          "two attackers: both carrying it, the row is due on none");

    Foe others = clean;
    others.otherAura = "shadow word: pain";  // another priest's
    Foe const shared[] = {dotted, others};
    Check(RowDue(shared, 2, Pick::Attacker, "shadow word: pain", "shadow word: pain") &&
              RowUnit(shared, 2, Pick::Attacker, "shadow word: pain") == 1,
          "two attackers: another caster's effect does not count (own only)");

    Foe rended = Melee();
    rended.ownAura = "rend";
    rended.leftMs = 10000;
    Foe const melee[] = {Ranged(), rended, Melee()};
    Check(RowUnit(melee, 3, Pick::MeleeAttacker, "rend") == 2,
          "two attackers in melee: rend goes to the one without it, never the ranged one");
}

void Effect()
{
    Check(RowEffect("vampiric touch", "vampiric touch", "vampiric touch on attacker") == "vampiric touch",
          "effect: the row's .Effect, not the action's name");
    Check(RowEffect("", "rend", "rend on attacker") == "rend", "effect: without .Effect the action's spell");
    Foe touched = Melee();
    touched.ownAura = "vampiric touch";
    touched.leftMs = 12000;
    Check(!DueOn(touched, RowEffect("vampiric touch", "vampiric touch", "vampiric touch on attacker"), LEAD_MS),
          "effect: vampiric touch is not due on a unit that carries it");
    touched.leftMs = 1000;
    Check(DueOn(touched, "vampiric touch", LEAD_MS), "effect: due again within the lead");
}

std::vector<spec::TableView> RealTables()
{
    return {deathknight::BloodTable.View(),  deathknight::FrostTable.View(),   deathknight::UnholyTable.View(),
            druid::BalanceTable.View(),      druid::BearTable.View(),          druid::CatTable.View(),
            druid::RestoTable.View(),        hunter::BeastMasteryTable.View(), hunter::MarksmanshipTable.View(),
            hunter::SurvivalTable.View(),    mage::ArcaneTable.View(),         mage::FireTable.View(),
            mage::FrostTable.View(),         mage::FrostfireTable.View(),      paladin::HolyTable.View(),
            paladin::OffhealTable.View(),    paladin::ProtectionTable.View(),  paladin::RetributionTable.View(),
            priest::DiscTable.View(),        priest::HolyDpsTable.View(),      priest::HolyHealTable.View(),
            priest::ShadowTable.View(),      rogue::AssassinationTable.View(), rogue::CombatTable.View(),
            shaman::ElementalTable.View(),   shaman::EnhancementTable.View(),  shaman::RestoTable.View(),
            warlock::AfflictionTable.View(), warlock::DemonologyTable.View(),  warlock::DestructionTable.View(),
            warrior::ArmsTable.View(),       warrior::FuryTable.View(),        warrior::ProtectionTable.View()};
}

bool EndsWith(std::string_view text, std::string_view tail)
{
    return text.size() >= tail.size() && text.substr(text.size() - tail.size()) == tail;
}

void Tables()
{
    std::set<std::string> const absorbed = {"shadow word: pain on attacker", "vampiric touch on attacker",
                                            "rend on attacker", "serpent sting on attacker", "corruption on attacker"};
    // the converted rows' auras, by action
    std::vector<std::pair<std::string_view, std::string_view>> const converted = {
        {"shadow word: pain on attacker", "shadow word: pain"},
        {"vampiric touch on attacker", "vampiric touch"},
        {"rend on attacker", "rend"},
        {"serpent sting on attacker", "serpent sting"},
        {"corruption on attacker", "corruption"}};
    std::set<std::string> const waiting = {"serpent sting on attacker", "corruption on attacker"};
    size_t convertedRows = 0;
    size_t waitingRows = 0;
    std::vector<std::string> bad;
    for (spec::TableView const& table : RealTables())
    {
        Check(spec::Check(table.rows, table.count) == spec::Fault::None,
              std::string(table.name) + ": the converted table has no fault");
        for (size_t i = 0; i < table.count; ++i)
        {
            spec::Row const& row = table.rows[i];
            std::string const where = std::string(table.name) + ":" + std::string(row.action);
            if (!row.instead.empty() && absorbed.count(std::string(row.instead)))
                bad.push_back(where + " keeps " + std::string(row.instead));
            if (row.kind == spec::Kind::Renewal && row.subject == spec::Subject::Target &&
                EndsWith(row.action, " on attacker"))
                bad.push_back(where + " keeps subject Target");
            if (!row.instead.empty() && waiting.count(std::string(row.instead)))
                ++waitingRows;
            for (auto const& [action, aura] : converted)
            {
                if (row.action != action)
                    continue;
                ++convertedRows;
                if (row.kind != spec::Kind::Renewal || row.subject != spec::Subject::Attacker || !row.instead.empty() ||
                    row.effect != aura)
                    bad.push_back(where + " is no Renewal of subject Attacker with .Effect " + std::string(aura));
            }
        }
    }
    for (std::string const& line : bad)
        std::cout << "  " << line << "\n";
    Check(bad.empty(), "no row keeps an absorbed Instead or subject Target, the converted rows carry their aura");
    Check(convertedRows == 13, "the thirteen converted rows stand (priest 4, warrior 3, hunter 3, warlock 3), found " +
                                   std::to_string(convertedRows));
    Check(waitingRows == 0, "no row waits for A3 with its Instead any more, found " + std::to_string(waitingRows));
    std::cout << "spec-attacker: " << convertedRows << " converted rows, " << waitingRows << " kept for A3\n";
}

void Mutants()
{
    Foe const foes[] = {Ranged(), Melee()};
    mutant = Mutant::UnitFixed;
    bool const fixedCaught = RowUnit(foes, 2, Pick::MeleeAttacker, "rend") == 0;
    mutant = Mutant::EffectFromAction;
    Foe touched = Melee();
    touched.ownAura = "vampiric touch";
    touched.leftMs = 12000;
    bool const effectCaught =
        DueOn(touched, RowEffect("vampiric touch", "vampiric touch", "vampiric touch on attacker"), LEAD_MS);
    mutant = Mutant::None;
    Check(fixedCaught, "mutant UnitFixed (rend picks the ranged attacker) is caught");
    Check(effectCaught, "mutant EffectFromAction (vampiric touch always due) is caught");
    Check(RowUnit(foes, 2, Pick::MeleeAttacker, "rend") == 1 &&
              !DueOn(touched, RowEffect("vampiric touch", "vampiric touch", "vampiric touch on attacker"), LEAD_MS),
          "with the mutants off the rule holds again");
}
}  // namespace

int main()
{
    UnitFollowsAction();
    TwoAttackers();
    Effect();
    Tables();
    Mutants();
    std::cout << "spec-attacker: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
