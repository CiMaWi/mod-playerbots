/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Class combat KC5a-7: the named member (KC.22) and the save scope (KC.24) of src/Ai/Base/Table/MemberRowRules.h on
// plain facts and the real class tables. The stack answer: a periodic trigger aura stacks from two casters, a dummy
// aura does not, a periodic aura aimed at an area does not, one in an exclusive spell_group does not, a channeled spell
// does. A Tank row as RenewalTrigger reads it: Beacon of Light is due on a tank that carries another paladin's beacon
// but not the bot's; Sacred Shield, Earth Shield and Fear Ward are not due while another caster's is on the tank; no
// tank, nothing due. The single-target clause: Vigilance is due once, then not while it is on any member. The save
// scope reads the protect pick: a tank at 10 % is not the unit. Over the class tables: the eight rows in their new
// form, no row keeps an absorbed Instead, no fault. Mutants: the stack answer dropped (the second paladin never
// beacons), IsSingleTarget in its place (two paladins recast Sacred Shield in turn), the clause dropped (Vigilance
// hops), the scope read from the heal pick (a tank gets Hand of Protection). Exit code 1 on a failed check.

#define SPEC_MEMBER_MUTANTS

#include <cstdint>
#include <iostream>
#include <set>
#include <string>
#include <string_view>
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
#include "MemberRowRules.h"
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

using namespace MemberRowRules;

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

// Aura types as the core has them
constexpr uint32_t DUMMY = 4;
constexpr uint32_t PERIODIC_TRIGGER = 23;
constexpr uint32_t PERIODIC_HEAL = 8;
constexpr uint32_t MOD_DAMAGE_PERCENT_TAKEN = 87;
constexpr uint32_t MECHANIC_IMMUNITY = 77;

StackFacts Spell(uint32_t aura0, uint32_t aura1 = 0, bool singleTarget = false)
{
    StackFacts facts;
    facts.effects[0] = {aura0, false};
    facts.effects[1] = {aura1, false};
    facts.singleTarget = singleTarget;
    return facts;
}

// The four Tank spells and Vigilance, shaped like the core's data: Beacon of Light a periodic trigger on one unit per
// caster; Sacred Shield a dummy on one unit per caster; Earth Shield a dummy of the elemental shields' per-target
// specific; Fear Ward a mechanic immunity; Vigilance a damage-taken modifier and a dummy on one unit per caster
StackFacts Beacon() { return Spell(PERIODIC_TRIGGER, DUMMY, true); }
StackFacts SacredShield() { return Spell(DUMMY, 0, true); }
StackFacts EarthShield()
{
    StackFacts facts = Spell(DUMMY, 0, true);
    facts.perTarget = true;
    return facts;
}
StackFacts FearWard() { return Spell(MECHANIC_IMMUNITY); }
StackFacts Vigilance() { return Spell(MOD_DAMAGE_PERCENT_TAKEN, DUMMY, true); }

// An effect on a unit: its name and whether the bot cast it
struct OnUnit
{
    std::string_view name;
    bool fromBot = false;
    int32_t leftMs = 60000;
};

// A Tank row as RenewalTrigger reads it: the `main tank` value names a unit (or none), the effect counted there is the
// bot's own where CountsOwn says so, else anyone's, and spec::RenewalDue decides
bool TankDue(bool tank, std::vector<OnUnit> const& onTank, std::string_view effect, StackFacts const& facts)
{
    if (!tank)
        return false;
    bool const own = CountsOwn(spec::Subject::Tank, facts);
    spec::EffectState state;
    for (OnUnit const& on : onTank)
        if (on.name == effect && (!own || on.fromBot))
        {
            state.present = true;
            state.stacks = 1;
            state.leftMs = on.leftMs;
        }
    return spec::RenewalDue(state, 1, LEAD_MS);
}

// A Party row as RenewalTrigger reads it: the single-target clause over the bot's own effect on any member, then the
// `party member without aura` pick (anyone's effect counts; the bot itself is a member); -1 not due, else the member
size_t const NONE = static_cast<size_t>(-1);

size_t PartyPick(std::vector<std::vector<OnUnit>> const& members, std::string_view effect, StackFacts const& facts)
{
    bool ownOnAny = false;
    for (std::vector<OnUnit> const& member : members)
        for (OnUnit const& on : member)
            ownOnAny |= on.name == effect && on.fromBot;
    if (!SingleCastFree(spec::Subject::Party, facts.singleTarget, facts.singleTarget && ownOnAny))
        return NONE;
    for (size_t i = 0; i < members.size(); ++i)
    {
        bool has = false;
        for (OnUnit const& on : members[i])
            has |= on.name == effect;
        if (!has)
            return i;
    }
    return NONE;
}

void Stack()
{
    Check(StacksFromTwoCasters(Spell(PERIODIC_TRIGGER)), "stack: a periodic trigger aura stacks from two casters");
    Check(StacksFromTwoCasters(Spell(PERIODIC_HEAL)), "stack: a heal over time stacks");
    Check(!StacksFromTwoCasters(Spell(DUMMY)), "stack: a dummy aura does not");
    StackFacts area = Spell(PERIODIC_TRIGGER);
    area.effects[0].area = true;
    Check(!StacksFromTwoCasters(area), "stack: a periodic aura aimed at an area does not");
    StackFacts grouped = Spell(PERIODIC_TRIGGER);
    grouped.exclusiveGroup = true;
    Check(!StacksFromTwoCasters(grouped), "stack: a periodic aura in an exclusive spell_group does not");
    StackFacts channeled = Spell(DUMMY);
    channeled.channeled = true;
    Check(StacksFromTwoCasters(channeled), "stack: a channeled spell does");
    StackFacts dot = Spell(DUMMY);
    dot.dotStacking = true;
    Check(StacksFromTwoCasters(dot), "stack: the dot-stacking attribute does");
    StackFacts aura = Spell(DUMMY);
    aura.paladinAura = true;
    Check(StacksFromTwoCasters(aura), "stack: a paladin aura does");
    StackFacts perTarget = Spell(PERIODIC_TRIGGER);
    perTarget.perTarget = true;
    Check(!StacksFromTwoCasters(perTarget), "stack: a periodic aura of a per-target specific does not");
    Check(StacksFromTwoCasters(Beacon()) && !StacksFromTwoCasters(SacredShield()) &&
              !StacksFromTwoCasters(EarthShield()) && !StacksFromTwoCasters(FearWard()),
          "stack: beacon stacks; sacred shield, earth shield and fear ward do not (single-target decides nothing)");
    Check(CountsOwn(spec::Subject::TargetMine, Spell(DUMMY)) && CountsOwn(spec::Subject::Attacker, Spell(DUMMY)) &&
              !CountsOwn(spec::Subject::Party, Beacon()) && !CountsOwn(spec::Subject::Self, Beacon()),
          "count: the other subjects keep spec::CountsOwnOnly");
}

void Tank()
{
    std::vector<OnUnit> const otherBeacon = {{"beacon of light", false}};
    Check(TankDue(true, otherBeacon, "beacon of light", Beacon()),
          "tank: beacon due on a tank that carries another paladin's beacon");
    Check(!TankDue(true, {{"beacon of light", true}}, "beacon of light", Beacon()),
          "tank: beacon not due while the bot's own is there");
    Check(TankDue(true, {}, "beacon of light", Beacon()), "tank: beacon due on a bare tank");
    Check(!TankDue(true, {{"sacred shield", false}}, "sacred shield", SacredShield()),
          "tank: sacred shield not due while another paladin's is on the tank (counts anyone's)");
    Check(TankDue(true, {{"beacon of light", false}}, "sacred shield", SacredShield()),
          "tank: sacred shield due on a tank without one");
    Check(!TankDue(true, {{"earth shield", false}}, "earth shield", EarthShield()),
          "tank: earth shield not due while another shaman's is there");
    Check(!TankDue(true, {{"fear ward", false}}, "fear ward", FearWard()),
          "tank: fear ward not due while another priest's is there");
    Check(TankDue(true, {{"beacon of light", true, 1000}}, "beacon of light", Beacon()),
          "tank: the bot's own beacon in its lead is due again");
    Check(!TankDue(false, {}, "beacon of light", Beacon()) && !TankDue(false, {}, "sacred shield", SacredShield()) &&
              !TankDue(false, {}, "earth shield", EarthShield()) && !TankDue(false, {}, "fear ward", FearWard()),
          "tank: no tank, nothing due");
}

void Clause()
{
    // the warrior (member 0) and three members; due: the pick names a member (the row's action picks its own dps)
    std::vector<std::vector<OnUnit>> party(4);
    Check(PartyPick(party, "vigilance", Vigilance()) != NONE, "clause: vigilance due once");
    party[1] = {{"vigilance", true}};
    Check(PartyPick(party, "vigilance", Vigilance()) == NONE,
          "clause: vigilance not due while the bot's own is on a member");
    std::vector<std::vector<OnUnit>> other(3);
    other[1] = {{"vigilance", false}};
    Check(PartyPick(other, "vigilance", Vigilance()) != NONE,
          "clause: another warrior's vigilance leaves the bot's own to place");
    StackFacts many = Vigilance();
    many.singleTarget = false;
    Check(PartyPick(party, "vigilance", many) != NONE, "clause: an effect on many units per caster is not held");
}

// The protect pick (PartyMemberToProtect outside the Protect tactic): the lowest Protectable member; the heal pick of
// the One scope at the critical tier: the lowest member under the tier line, tanks included
struct Grouped
{
    std::string_view name;
    Member member;
};

std::string_view Lowest(std::vector<Grouped> const& members, bool protect)
{
    std::string_view found;
    float best = protect ? PROTECT_HEALTH_PCT : 25.0f;
    for (Grouped const& grouped : members)
        if ((!protect || Protectable(grouped.member)) && grouped.member.healthPct < best)
        {
            best = grouped.member.healthPct;
            found = grouped.name;
        }
    return found;
}

// The unit the row's rule names: the rule's trigger reads its value
std::string_view UnitOf(std::vector<Grouped> const& members)
{
    std::string_view const rule = ProtectRule("party member critical health");
    if (rule == "protect party member")
        return Lowest(members, true);
    if (rule == "party member critical health")
        return Lowest(members, false);
    return "?";
}

std::vector<Grouped> Wounded()
{
    return {{"tank", {10.0f, true, true, false}},
            {"rogue", {25.0f, true, false, false}},
            {"mage", {20.0f, false, false, false}},
            {"carrier", {15.0f, true, false, true}}};
}

void Scope()
{
    Check(ProtectRule("party member critical health") == "protect party member",
          "scope: a Protect row is due by the protect pick's trigger");
    Check(UnitOf(Wounded()) == "rogue",
          "scope: a tank at 10 % is not the unit; nor a member without attackers or a flag carrier");
    Check(UnitOf({{"tank", {10.0f, true, true, false}}, {"rogue", {40.0f, true, false, false}}}).empty(),
          "scope: nobody under 30 % with attackers, nothing due");
    Check(Protectable({29.0f, true, false, false}) && !Protectable({30.0f, true, false, false}),
          "scope: the line is under 30 %");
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

spec::Row const* RowOf(spec::TableView const& table, std::string_view action)
{
    for (size_t i = 0; i < table.count; ++i)
        if (table.rows[i].action == action)
            return &table.rows[i];
    return nullptr;
}

bool IsTankRow(spec::TableView const& table, std::string_view action)
{
    spec::Row const* const row = RowOf(table, action);
    return row && row->kind == spec::Kind::Renewal && row->subject == spec::Subject::Tank && row->instead.empty();
}

bool IsProtectRow(spec::TableView const& table, std::string_view action)
{
    spec::Row const* const row = RowOf(table, action);
    return row && row->kind == spec::Kind::Heal && row->scope == spec::HealScope::Protect && row->instead.empty();
}

void Tables()
{
    std::set<std::string> const absorbed = {"beacon of light on main tank", "sacred shield on main tank",
                                            "earth shield on main tank",    "fear ward on main tank",
                                            "protect party member",         "vigilance"};
    std::vector<std::string> bad;
    for (spec::TableView const& table : RealTables())
    {
        Check(spec::Check(table.rows, table.count) == spec::Fault::None,
              std::string(table.name) + ": the converted table has no fault");
        for (size_t i = 0; i < table.count; ++i)
            if (!table.rows[i].instead.empty() && absorbed.count(std::string(table.rows[i].instead)))
                bad.push_back(std::string(table.name) + ":" + std::string(table.rows[i].action) + " keeps " +
                              std::string(table.rows[i].instead));
    }
    for (std::string const& line : bad)
        std::cout << "  " << line << "\n";
    Check(bad.empty(), "no row keeps an Instead the member rule or the save scope absorbed");

    Check(IsTankRow(paladin::HolyTable.View(), "beacon of light on main tank") &&
              IsTankRow(paladin::HolyTable.View(), "sacred shield on main tank") &&
              IsTankRow(paladin::OffhealTable.View(), "beacon of light on main tank"),
          "rows: holy beacon and sacred shield, offheal beacon on the tank");
    Check(IsTankRow(shaman::RestoTable.View(), "earth shield on main tank"), "rows: resto earth shield on the tank");
    Check(IsTankRow(priest::DiscTable.View(), "fear ward on main tank"), "rows: disc fear ward on the tank");
    spec::Row const* const vigilance = RowOf(warrior::ProtectionTable.View(), "vigilance");
    Check(vigilance && vigilance->kind == spec::Kind::Renewal && vigilance->subject == spec::Subject::Party &&
              vigilance->instead.empty(),
          "rows: prot vigilance a Party renewal without Instead");
    Check(IsProtectRow(priest::DiscTable.View(), "pain suppression on party"),
          "rows: disc pain suppression of scope Protect");
    size_t protectTables = 0;
    for (spec::TableView const& table : {paladin::HolyTable.View(), paladin::OffhealTable.View(),
                                         paladin::ProtectionTable.View(), paladin::RetributionTable.View()})
        if (RowOf(table, "hand of protection on party"))
        {
            ++protectTables;
            Check(IsProtectRow(table, "hand of protection on party"),
                  std::string(table.name) + ": hand of protection of scope Protect");
        }
    Check(protectTables > 0, "rows: a paladin table carries hand of protection");
}

void Mutants()
{
    std::vector<OnUnit> const otherBeacon = {{"beacon of light", false}};
    std::vector<OnUnit> const otherShield = {{"sacred shield", false}};
    std::vector<std::vector<OnUnit>> placed(4);
    placed[1] = {{"vigilance", true}};

    mutant = Mutant::StackDropped;
    bool const stackCaught = !TankDue(true, otherBeacon, "beacon of light", Beacon());
    mutant = Mutant::SingleTargetDecides;
    bool const singleCaught = TankDue(true, otherShield, "sacred shield", SacredShield());
    mutant = Mutant::ClauseDropped;
    bool const clauseCaught = PartyPick(placed, "vigilance", Vigilance()) != NONE;
    mutant = Mutant::ScopeFromHeal;
    bool const scopeCaught = UnitOf(Wounded()) == "tank";
    mutant = Mutant::None;
    Check(stackCaught, "mutant StackDropped (the second paladin never beacons) is caught");
    Check(singleCaught, "mutant SingleTargetDecides (two paladins recast sacred shield in turn) is caught");
    Check(clauseCaught, "mutant ClauseDropped (vigilance hops to the next member) is caught");
    Check(scopeCaught, "mutant ScopeFromHeal (the tank at 10 % gets hand of protection) is caught");
    Check(TankDue(true, otherBeacon, "beacon of light", Beacon()) &&
              !TankDue(true, otherShield, "sacred shield", SacredShield()) &&
              PartyPick(placed, "vigilance", Vigilance()) == NONE && UnitOf(Wounded()) == "rogue",
          "with the mutants off the rules hold again");
}
}  // namespace

int main()
{
    Stack();
    Tank();
    Clause();
    Scope();
    Tables();
    Mutants();
    std::cout << "spec-member: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
