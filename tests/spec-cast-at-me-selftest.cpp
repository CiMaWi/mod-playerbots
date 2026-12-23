/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Class combat KC5a-8: the cast-at-me atom (KC.25) of src/Ai/Base/Table/CastAtMeRowRules.h on plain facts and the real
// class tables. The stop schools, from the 3.3.5 Spell.dbc's aura effects (read offline, scratchpad/class-combat/kc5a8/
// spells.js): Fire Ward (543 .. 43010) a school absorb and a school reflect of fire, Frost Ward (6143 .. 43012) the
// same of frost, Spell Reflection (23920) a reflect-spells aura (every magic school). The atom: a fire cast at the bot
// makes fire ward's atom true, a frost cast does not, a fire cast at another unit does not, a finished cast does not,
// reflection takes any magic school and no physical one; KC11b-1 (KC.32): Shadow Ward (6229 .. 47891) a school absorb
// of shadow. Over the class tables: the four rows (the three of KC5a-8 and each warlock table's Shadow Ward) are Self
// renewals of the rotation band with one CastAtMe term and no Instead, no row keeps an absorbed deflect trigger, the
// atom sits on no other row, no table has a fault. Mutants: the school check dropped (fire ward against a frost cast),
// the target check dropped (a ward against a bolt at another unit). Exit code 1 on a failed check.

#define SPEC_CAST_AT_ME_MUTANTS

#include <array>
#include <cstdint>
#include <iostream>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "ArmsTable.h"
#include "BeastMasteryTable.h"
#include "CastAtMeRowRules.h"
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

using namespace CastAtMeRowRules;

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

// School masks as the core has them
constexpr uint32_t PHYSICAL = 1;
constexpr uint32_t HOLY = 2;
constexpr uint32_t FIRE = 4;
constexpr uint32_t NATURE = 8;
constexpr uint32_t FROST = 16;
constexpr uint32_t SHADOW = 32;
constexpr uint32_t ARCANE = 64;

// Aura types as the core has them
constexpr uint32_t REFLECT_SPELLS = 28;
constexpr uint32_t SCHOOL_ABSORB = 69;
constexpr uint32_t REFLECT_SPELLS_SCHOOL = 74;
constexpr uint32_t MOD_RESISTANCE = 22;

// The row spells' aura effects, as Spell.dbc has them (every rank of a ward alike)
std::array<Effect, 3> FireWard() { return {{{SCHOOL_ABSORB, 4}, {REFLECT_SPELLS_SCHOOL, 4}, {}}}; }
std::array<Effect, 3> FrostWard() { return {{{SCHOOL_ABSORB, 16}, {REFLECT_SPELLS_SCHOOL, 16}, {}}}; }
std::array<Effect, 3> SpellReflection() { return {{{REFLECT_SPELLS, 0}, {}, {}}}; }
std::array<Effect, 3> ShadowWard() { return {{{SCHOOL_ABSORB, 32}, {}, {}}}; }

Cast At(uint32_t schools, bool atBot = true, bool casting = true) { return {casting, atBot, schools}; }

void Schools()
{
    Check(StoppedSchools(FireWard()) == FIRE, "schools: fire ward stops fire");
    Check(StoppedSchools(FrostWard()) == FROST, "schools: frost ward stops frost");
    Check(StoppedSchools(ShadowWard()) == SHADOW, "schools: shadow ward stops shadow");
    Check(StoppedSchools(SpellReflection()) == (HOLY | FIRE | NATURE | FROST | SHADOW | ARCANE),
          "schools: spell reflection stops every magic school");
    Check(!(StoppedSchools(SpellReflection()) & PHYSICAL), "schools: spell reflection stops no physical blow");
    Check(StoppedSchools({{{MOD_RESISTANCE, 4}, {}, {}}}) == 0 && StoppedSchools({}) == 0,
          "schools: a spell without a stop aura stops nothing");
    Check(StoppedSchools({{{SCHOOL_ABSORB, 4}, {}, {}}}) == FIRE &&
              StoppedSchools({{{REFLECT_SPELLS_SCHOOL, 16}, {}, {}}}) == FROST,
          "schools: an absorb alone and a school reflect alone each give their misc value's schools");
}

void Atom()
{
    uint32_t const fire = StoppedSchools(FireWard());
    uint32_t const frost = StoppedSchools(FrostWard());
    uint32_t const reflect = StoppedSchools(SpellReflection());
    Check(Holds(fire, At(FIRE)), "atom: a fire cast at the bot makes fire ward's atom true");
    Check(!Holds(fire, At(FROST)), "atom: a frost cast does not");
    Check(!Holds(fire, At(FIRE, false)), "atom: a fire cast at another unit does not");
    Check(!Holds(fire, At(FIRE, true, false)), "atom: no cast under way, nothing");
    Check(Holds(frost, At(FROST)) && !Holds(frost, At(FIRE)), "atom: frost ward takes frost, not fire");
    Check(Holds(fire, At(FIRE | FROST)) && Holds(frost, At(FIRE | FROST)),
          "atom: a frostfire cast is stopped by either ward");
    bool everyMagic = true;
    for (uint32_t school : {HOLY, FIRE, NATURE, FROST, SHADOW, ARCANE})
        everyMagic = everyMagic && Holds(reflect, At(school));
    Check(everyMagic, "atom: reflection takes any magic school");
    Check(!Holds(reflect, At(PHYSICAL)), "atom: reflection takes no physical cast");
    Check(!Holds(reflect, At(SHADOW, false)), "atom: reflection not against a cast at another unit");
    Check(!Holds(0, At(FIRE)), "atom: a row spell that stops nothing never holds");
    uint32_t const shadow = StoppedSchools(ShadowWard());
    Check(Holds(shadow, At(SHADOW)) && !Holds(shadow, At(FIRE)) && !Holds(shadow, At(SHADOW, false)),
          "atom: shadow ward takes a shadow cast at the bot, not fire, not a cast at another unit");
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

bool HasCastAtMe(spec::Row const& row)
{
    for (uint8_t t = 0; t < row.whenCount; ++t)
        if (row.when[t].atom == spec::Atom::CastAtMe)
            return true;
    return false;
}

// The row of the action is a Self renewal of the rotation band, without Instead, whose one term is CastAtMe
bool IsCastAtMeRow(spec::TableView const& table, std::string_view action)
{
    for (size_t i = 0; i < table.count; ++i)
    {
        spec::Row const& row = table.rows[i];
        if (row.action != action)
            continue;
        return row.kind == spec::Kind::Renewal && row.subject == spec::Subject::Self && row.instead.empty() &&
               row.whenCount == 1 && HasCastAtMe(row) && spec::BandOf(row.kind) == spec::Band::Rotation;
    }
    return false;
}

void Tables()
{
    std::set<std::string> const absorbed = {"fire ward", "frost ward", "spell reflection"};
    std::set<std::string> const atomRows = {"fire ward", "frost ward", "spell reflection", "shadow ward",
                                            "anti-magic shell"};
    std::vector<std::string> bad;
    for (spec::TableView const& table : RealTables())
    {
        Check(spec::Check(table.rows, table.count) == spec::Fault::None,
              std::string(table.name) + ": the converted table has no fault");
        for (size_t i = 0; i < table.count; ++i)
        {
            spec::Row const& row = table.rows[i];
            if (!row.instead.empty() && absorbed.count(std::string(row.instead)))
                bad.push_back(std::string(table.name) + ":" + std::string(row.action) + " keeps " +
                              std::string(row.instead));
            if (HasCastAtMe(row) && !atomRows.count(std::string(row.action)))
                bad.push_back(std::string(table.name) + ":" + std::string(row.action) + " carries CastAtMe");
        }
    }
    for (std::string const& line : bad)
        std::cout << "  " << line << "\n";
    Check(bad.empty(),
          "no row keeps an absorbed deflect trigger; only the wards, the reflection and the shell carry the atom");
    for (spec::TableView const& table :
         {mage::ArcaneTable.View(), mage::FireTable.View(), mage::FrostTable.View(), mage::FrostfireTable.View()})
        Check(IsCastAtMeRow(table, "fire ward") && IsCastAtMeRow(table, "frost ward"),
              std::string(table.name) + ": fire ward and frost ward are cast-at-me renewals");
    Check(IsCastAtMeRow(warrior::ProtectionTable.View(), "spell reflection"),
          "prot: spell reflection is a cast-at-me renewal");
    for (spec::TableView const& table :
         {warlock::AfflictionTable.View(), warlock::DemonologyTable.View(), warlock::DestructionTable.View()})
        Check(IsCastAtMeRow(table, "shadow ward"), std::string(table.name) + ": shadow ward is a cast-at-me renewal");
}

void Mutants()
{
    uint32_t const fire = StoppedSchools(FireWard());
    mutant = Mutant::SchoolDropped;
    bool const schoolCaught = Holds(fire, At(FROST));
    mutant = Mutant::TargetDropped;
    bool const targetCaught = Holds(fire, At(FIRE, false));
    mutant = Mutant::None;
    Check(schoolCaught, "mutant SchoolDropped (fire ward against a frost cast) is caught");
    Check(targetCaught, "mutant TargetDropped (a ward against a bolt at another unit) is caught");
    Check(!Holds(fire, At(FROST)) && !Holds(fire, At(FIRE, false)), "with the mutants off the rules hold again");
}
}  // namespace

int main()
{
    Schools();
    Atom();
    Tables();
    Mutants();
    std::cout << "spec-cast-at-me: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
