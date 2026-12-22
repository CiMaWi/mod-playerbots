/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Class combat KC5a-4 (KC.19): the pet rule (src/Ai/Base/Table/PetRowRules.h) and the converted rows of the real
// class tables. Summon is due with no pet and not mounted, not mounted or with a pet; Order is due on the first tick of
// a new guid, not on the next, again on another guid and on a pet that comes back; Heal Pet at 39 % with tier Medium,
// not with a dead pet, not mounted, not above the line; Renewal Pet not without a pet. Over the 33 class tables: no row
// keeps an absorbed Instead (`no pet`, `has pet`, `new pet`, the hunter's pet health triggers, `demonic empowerment`),
// every Pet row has a use or another end's Instead, the Summon rows are the ghoul's, the elemental's and the warlock's
// two (Fel Domination, then the rule's summon under it: KC.34), Mend Pet is one Heal row of scope Pet in every hunter
// table, Demonic Empowerment a Renewal on the pet. Mutants: Order without its guid memory, Summon while mounted, Pet
// kind still reserved (the converted tables refused). Exit code 1 on a failed check.

#define SPEC_TABLE_MUTANTS
#define SPEC_PET_MUTANTS

#include <cstdint>
#include <iostream>
#include <set>
#include <string>
#include <vector>

#include "ArmsTable.h"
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
#include "PetRowRules.h"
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

using namespace PetRowRules;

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

constexpr uint64_t GUID_A = 0xF140000000001234ull;
constexpr uint64_t GUID_B = 0xF140000000005678ull;

void Summon()
{
    Check(SummonDue(SummonFacts{false, false}), "summon: no pet and not mounted is due");
    Check(!SummonDue(SummonFacts{false, true}), "summon: mounted is not due");
    Check(!SummonDue(SummonFacts{true, false}), "summon: a pet out is not due");
    Check(SUMMON_CHECK_MS == 5000, "summon: the old no-pet trigger's 5 s interval");
}

void Order()
{
    OrderMemory memory;
    Check(!OrderDue(memory, 0), "order: no pet is not due");
    Check(OrderDue(memory, GUID_A), "order: the first tick of a new guid is due");
    Check(!OrderDue(memory, GUID_A), "order: the next tick on the same guid is not due");
    Check(!OrderDue(memory, GUID_A), "order: nor the tick after");
    Check(OrderDue(memory, GUID_B), "order: another guid is due again");
    Check(!OrderDue(memory, 0), "order: the pet gone is not due");
    Check(OrderDue(memory, GUID_B), "order: the pet back after a tick without it is new again");

    OrderMemory first;
    OrderMemory second;
    Check(OrderDue(first, GUID_A) && OrderDue(second, GUID_A), "order: each row keeps its own memory");
}

void Heal()
{
    float const medium = 65.0f;  // the config's MediumHealth default
    Check(HealDue(HealFacts{true, false, 39.0f, medium}), "heal pet: 39 % with tier Medium is due");
    Check(!HealDue(HealFacts{false, false, 39.0f, medium}), "heal pet: a dead pet is not due");
    Check(!HealDue(HealFacts{true, true, 39.0f, medium}), "heal pet: the bot mounted is not due");
    Check(!HealDue(HealFacts{true, false, 70.0f, medium}), "heal pet: above the line is not due");
    Check(!HealDue(HealFacts{true, false, medium, medium}), "heal pet: at the line is not due");
}

void Renewal()
{
    spec::EffectState missing;
    spec::EffectState fresh;
    fresh.present = true;
    fresh.stacks = 1;
    fresh.leftMs = 15000;
    Check(!PetRowRules::RenewalDue(false, missing, 1, 0), "renewal pet: no pet is not due");
    Check(PetRowRules::RenewalDue(true, missing, 1, 0), "renewal pet: the pet without the effect is due");
    Check(!PetRowRules::RenewalDue(true, fresh, 1, 3000), "renewal pet: the effect fresh on the pet is not due");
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

size_t Count(spec::TableView const& table, bool (*match)(spec::Row const&))
{
    size_t n = 0;
    for (size_t i = 0; i < table.count; ++i)
        n += match(table.rows[i]) ? 1 : 0;
    return n;
}

bool IsSummon(spec::Row const& row) { return row.kind == spec::Kind::Pet && row.petUse == spec::PetUse::Summon; }

bool IsMendPet(spec::Row const& row)
{
    return row.kind == spec::Kind::Heal && row.action == "mend pet" && row.scope == spec::HealScope::Pet &&
           row.health == spec::HealthTier::Medium && row.instead.empty();
}

bool IsOldMendPet(spec::Row const& row) { return row.kind == spec::Kind::Pet && row.action == "mend pet"; }

bool IsEmpowerment(spec::Row const& row)
{
    return row.kind == spec::Kind::Renewal && row.action == "demonic empowerment" &&
           row.subject == spec::Subject::Pet && row.instead.empty();
}

void Tables()
{
    std::set<std::string> const absorbed = {
        "no pet", "has pet", "new pet", "hunters pet low health", "hunters pet medium health", "demonic empowerment"};
    std::vector<spec::TableView> const tables = RealTables();
    size_t petRows = 0;
    size_t orders = 0;
    std::vector<std::string> bad;
    for (spec::TableView const& table : tables)
    {
        Check(spec::Check(table.rows, table.count) == spec::Fault::None,
              std::string(table.name) + ": the converted table has no fault");
        for (size_t i = 0; i < table.count; ++i)
        {
            spec::Row const& row = table.rows[i];
            if (!row.instead.empty() && absorbed.count(std::string(row.instead)))
                bad.push_back(std::string(table.name) + ":" + std::string(row.action) + " keeps " +
                              std::string(row.instead));
            if (row.kind != spec::Kind::Pet)
                continue;
            ++petRows;
            orders += row.petUse == spec::PetUse::Order ? 1 : 0;
            // a row of another end keeps its own Instead (ghoul frenzy, spirit walk); none is left bare
            if (row.petUse == spec::PetUse::None && row.instead.empty())
                bad.push_back(std::string(table.name) + ":" + std::string(row.action) + " has no use");
        }
    }
    for (std::string const& line : bad)
        std::cout << "  " << line << "\n";
    Check(bad.empty(), "no row keeps an absorbed Instead and every Pet row has a use or another end's Instead");
    Check(orders >= 8, "the Order rows stand (DK, druid, mage, priest, shaman)");

    Check(Count(deathknight::UnholyTable.View(), IsSummon) == 1 && Count(mage::FrostTable.View(), IsSummon) == 1,
          "unholy and frost each have their one Summon row");
    for (spec::TableView const& table :
         {warlock::AfflictionTable.View(), warlock::DemonologyTable.View(), warlock::DestructionTable.View()})
        Check(Count(table, IsSummon) == 2, "each warlock table has Fel Domination and the rule's summon (KC.34)");
    size_t summons = 0;
    for (spec::TableView const& table : tables)
        summons += Count(table, IsSummon);
    Check(summons == 11, "the ghoul's, the elemental's, the warlocks' and the hunters' are the only Summon rows");
    for (spec::TableView const& table :
         {hunter::BeastMasteryTable.View(), hunter::MarksmanshipTable.View(), hunter::SurvivalTable.View()})
        Check(Count(table, IsMendPet) == 1 && Count(table, IsOldMendPet) == 0,
              std::string(table.name) + ": Mend Pet is one Heal row of scope Pet at the medium line");
    Check(Count(warlock::DemonologyTable.View(), IsEmpowerment) == 1,
          "demonology: Demonic Empowerment is a Renewal on the pet");
    std::cout << "spec-pet: " << petRows << " Pet rows, " << orders << " of them Order, over " << tables.size()
              << " tables\n";
}

void Mutants()
{
    PetRowRules::mutant = PetRowRules::Mutant::OrderForgets;
    OrderMemory memory;
    bool const firstTick = OrderDue(memory, GUID_A);
    bool const forgetCaught = firstTick && OrderDue(memory, GUID_A);
    PetRowRules::mutant = PetRowRules::Mutant::SummonMounted;
    bool const mountCaught = SummonDue(SummonFacts{false, true});
    PetRowRules::mutant = PetRowRules::Mutant::None;
    Check(forgetCaught, "mutant OrderForgets (no guid memory: due every tick) is caught");
    Check(mountCaught, "mutant SummonMounted (a summon while mounted) is caught");

    spec::mutant = spec::Mutant::PetStillReserved;
    bool refused = true;
    for (spec::TableView const& table :
         {deathknight::UnholyTable.View(), druid::BalanceTable.View(), mage::FrostTable.View(),
          priest::ShadowTable.View(), shaman::ElementalTable.View()})
        refused = refused && spec::Check(table.rows, table.count) == spec::Fault::ReservedWithoutInstead;
    spec::mutant = spec::Mutant::None;
    Check(refused, "mutant PetStillReserved (a Pet row without Instead refused) is caught on every converted table");
}
}  // namespace

int main()
{
    Summon();
    Order();
    Heal();
    Renewal();
    Tables();
    Mutants();
    std::cout << "spec-pet: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
