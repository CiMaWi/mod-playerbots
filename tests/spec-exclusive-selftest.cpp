/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Class combat KC5a-6 (KC.21): exclusive effects from the core's data (src/Ai/Base/Table/ExclusiveRowRules.h) on the
// real class tables. A model reads each Renewal row as SpecRowTrigger does (standing, the Renewal rule with (b), the
// family's turn, the terms), over fake spell data shaped like the core's (specifics, spell_group siblings, amounts).
// Seals: 10 % mana picks Wisdom, 50 % with Wisdom up holds it, 80 % switches to the first damage seal the bot knows,
// an unknown seal is skipped. Two warlocks: the second's Curse of the Elements is not due while the first's holds; in a
// table with two curse options the second casts its next curse. Battle Shout yields to a stronger Blessing of Might,
// not a weaker one; Serpent Sting on an attacker yields to the bot's own Scorpid Sting there; Scorch to a Winter's
// Chill as strong as Improved Scorch; Mangle (Cat) to Mangle (Bear) or Trauma; the aspect family takes Viper under the
// mana line and holds it; a stray armor gives way to the table's. Over the 33 class tables: no fault, no absorbed
// Instead, the families' sizes. Mutants: the table's own effects as blockers (seals never switch), no pass-on for
// another source (the second warlock idles), the highest rule without strength (any blessing stops the shout),
// Target and TargetMine apart (two curses due at once). Exit code 1 on a failed check.

#define SPEC_EXCLUSIVE_MUTANTS

#include <algorithm>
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

using namespace ExclusiveRowRules;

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

// SpellSpecificType values and aura types as the core has them
constexpr uint32_t SEAL = 1;
constexpr uint32_t AURA = 3;
constexpr uint32_t STING = 4;
constexpr uint32_t CURSE = 5;
constexpr uint32_t ASPECT = 6;
constexpr uint32_t MAGE_ARMOR = 9;
constexpr uint32_t PERIODIC_DAMAGE = 3;
constexpr uint32_t MOD_RESISTANCE = 22;
constexpr uint32_t MOD_DAMAGE_PERCENT_TAKEN = 87;
constexpr uint32_t MOD_ATTACK_POWER = 99;
constexpr uint32_t MOD_MELEE_RANGED_HASTE = 192;
constexpr uint32_t MOD_ATTACKER_SPELL_CRIT = 179;
constexpr uint32_t MOD_MECHANIC_DAMAGE_TAKEN = 255;

Amounts One(uint32_t type, int32_t amount) { return Amounts{{{type, amount}, {}, {}}}; }
Amounts Two(uint32_t t1, int32_t a1, uint32_t t2, int32_t a2) { return Amounts{{{t1, a1}, {t2, a2}, {}}}; }

struct Spell
{
    std::string_view name;
    uint32_t id;  // the first rank
    uint32_t specific;
    Scope scope;
    Amounts amounts;
};

std::vector<Spell> const& Spells()
{
    static std::vector<Spell> const spells = {
        {"seal of wisdom", 20166, SEAL, Scope::PerCaster, {}},
        {"seal of corruption", 53736, SEAL, Scope::PerCaster, {}},
        {"seal of vengeance", 31801, SEAL, Scope::PerCaster, {}},
        {"seal of command", 20375, SEAL, Scope::PerCaster, {}},
        {"seal of righteousness", 21084, SEAL, Scope::PerCaster, {}},
        {"seal of justice", 20164, SEAL, Scope::PerCaster, {}},
        {"retribution aura", 7294, AURA, Scope::PerCaster, {}},
        {"devotion aura", 465, AURA, Scope::PerCaster, {}},
        {"concentration aura", 19746, AURA, Scope::PerCaster, {}},
        {"crusader aura", 32223, AURA, Scope::PerCaster, {}},
        {"fire resistance aura", 19891, AURA, Scope::PerCaster, {}},
        {"frost resistance aura", 19888, AURA, Scope::PerCaster, {}},
        {"shadow resistance aura", 19876, AURA, Scope::PerCaster, {}},
        {"aspect of the pack", 13159, ASPECT, Scope::PerCaster, {}},
        {"aspect of the cheetah", 5118, ASPECT, Scope::PerCaster, {}},
        {"aspect of the wild", 20043, ASPECT, Scope::PerCaster, {}},
        {"aspect of the viper", 34074, ASPECT, Scope::PerCaster, {}},
        {"aspect of the dragonhawk", 61846, ASPECT, Scope::PerCaster, {}},
        {"aspect of the hawk", 13165, ASPECT, Scope::PerCaster, {}},
        {"aspect of the monkey", 13163, ASPECT, Scope::PerCaster, {}},
        {"serpent sting", 1978, STING, Scope::PerCaster, {}},
        {"scorpid sting", 3043, STING, Scope::PerCaster, {}},
        {"viper sting", 3034, STING, Scope::PerCaster, {}},
        {"wyvern sting", 19386, STING, Scope::PerCaster, {}},
        {"curse of doom", 603, CURSE, Scope::PerCaster, {}},
        {"curse of the elements", 1490, CURSE, Scope::PerCaster,
         Two(MOD_DAMAGE_PERCENT_TAKEN, 13, MOD_RESISTANCE, -165)},
        {"curse of exhaustion", 18223, CURSE, Scope::PerCaster, {}},
        {"curse of tongues", 1714, CURSE, Scope::PerCaster, {}},
        {"curse of weakness", 702, CURSE, Scope::PerCaster, One(MOD_ATTACK_POWER, -478)},
        {"curse of agony", 980, CURSE, Scope::PerCaster, {}},
        {"molten armor", 30482, MAGE_ARMOR, Scope::PerTarget, {}},
        {"mage armor", 6117, MAGE_ARMOR, Scope::PerTarget, {}},
        {"ice armor", 7302, MAGE_ARMOR, Scope::PerTarget, {}},
        {"battle shout", 6673, 0, Scope::None, One(MOD_ATTACK_POWER, 548)},
        {"blessing of might", 19740, 0, Scope::None, One(MOD_ATTACK_POWER, 550)},
        {"improved scorch", 22959, 0, Scope::None, One(MOD_ATTACKER_SPELL_CRIT, 5)},
        {"winter's chill", 12579, 0, Scope::None, One(MOD_ATTACKER_SPELL_CRIT, 1)},
        {"mangle (cat)", 33876, 0, Scope::None, One(MOD_MECHANIC_DAMAGE_TAKEN, 30)},
        {"mangle (bear)", 33878, 0, Scope::None, One(MOD_MECHANIC_DAMAGE_TAKEN, 30)},
        {"trauma", 46856, 0, Scope::None, One(MOD_MECHANIC_DAMAGE_TAKEN, 30)},
        {"earth and moon", 60431, 0, Scope::None, One(MOD_DAMAGE_PERCENT_TAKEN, 13)},
        {"ebon plague", 51726, 0, Scope::None, One(MOD_DAMAGE_PERCENT_TAKEN, 13)}};
    return spells;
}

struct Group
{
    StackRule rule;
    std::vector<uint32_t> members;
};

// The spell_group rows the old triggers listed by id (checked against the world database at KC5a-6's start)
std::vector<Group> const& Groups()
{
    static std::vector<Group> const groups = {{StackRule::ExclusiveHighest, {6673, 19740}},
                                              {StackRule::ExclusiveSameEffect, {22959, 12579}},
                                              {StackRule::Exclusive, {33876, 33878, 46856}},
                                              {StackRule::ExclusiveSameEffect, {1490, 60431, 51726}}};
    return groups;
}

Spell const* Find(std::string_view name)
{
    for (Spell const& spell : Spells())
        if (spell.name == name)
            return &spell;
    return nullptr;
}

SpellFacts FactsOf(std::string_view name)
{
    Spell const* const spell = Find(name);
    return spell ? SpellFacts{spell->id, spell->specific, spell->scope} : SpellFacts{};
}

std::vector<Sibling> SiblingsOf(uint32_t id)
{
    std::vector<Sibling> siblings;
    for (Group const& group : Groups())
        if (std::find(group.members.begin(), group.members.end(), id) != group.members.end())
            for (uint32_t const member : group.members)
                if (member != id)
                    siblings.push_back({member, group.rule});
    return siblings;
}

bool EndsWith(std::string_view text, std::string_view tail)
{
    return text.size() >= tail.size() && text.substr(text.size() - tail.size()) == tail;
}

enum class Place : uint8_t
{
    Self,
    Target,
    Attacker
};

Place PlaceOf(spec::Subject subject)
{
    return subject == spec::Subject::Self       ? Place::Self
           : subject == spec::Subject::Attacker ? Place::Attacker
                                                : Place::Target;
}

// An aura in the world
struct Effect
{
    std::string_view name;
    Place place = Place::Self;
    bool fromBot = true;
    int32_t leftMs = -1;
    Amounts amounts{};  // all zero: the spell's
};

struct World
{
    uint32_t mana = 100;
    bool grouped = false;
    std::set<std::string_view> known;
    std::set<std::string_view> options;
    std::vector<Effect> effects;
    std::set<std::string_view> triggers;  // the class triggers that hold
};

// The rows as SpecRowTrigger reads them: standing, the Renewal rule with (b), the family's turn, then the terms
class Model
{
public:
    Model(spec::TableView const& view, World const& state) : table(view), world(state) {}

    std::string_view EffectOf(size_t i) const
    {
        spec::Row const& row = table.rows[i];
        return row.effect.empty() ? row.action : row.effect;
    }

    bool Standing(size_t i) const
    {
        spec::Row const& row = table.rows[i];
        std::string_view const cast = EndsWith(row.action, " on attacker") ? EffectOf(i) : row.action;
        return world.known.count(cast) && (row.option.empty() || world.options.count(row.option));
    }

    bool Has(std::string_view name, Place place, bool own) const
    {
        for (Effect const& effect : world.effects)
            if (effect.name == name && effect.place == place && (!own || effect.fromBot))
                return true;
        return false;
    }

    bool Terms(size_t i) const
    {
        spec::Row const& row = table.rows[i];
        for (uint8_t t = 0; t < row.whenCount; ++t)
        {
            spec::Term const& term = row.when[t];
            bool holds = false;
            if (term.atom == spec::Atom::PowerBelow)
                holds = world.mana < term.number;
            else if (term.atom == spec::Atom::Has || term.atom == spec::Atom::Lacks)
                holds = Has(term.name, Place::Self, false) == (term.atom == spec::Atom::Has);
            else if (term.atom == spec::Atom::Grouped)
                holds = world.grouped;
            else if (term.atom == spec::Atom::Trigger)
                holds = world.triggers.count(term.name) != 0;
            else if (term.atom == spec::Atom::TargetHas || term.atom == spec::Atom::TargetLacks)
                holds = Has(term.name, Place::Target, term.owner == spec::Owner::Mine) ==
                        (term.atom == spec::Atom::TargetHas);
            if (!holds)
                return false;
        }
        return true;
    }

    Effect const* Counted(size_t i) const
    {
        spec::Row const& row = table.rows[i];
        bool const mine = spec::CountsOwnOnly(row.subject);
        for (Effect const& effect : world.effects)
            if (effect.name == EffectOf(i) && effect.place == PlaceOf(row.subject) && (!mine || effect.fromBot))
                return &effect;
        return nullptr;
    }

    std::vector<uint32_t> Chains(size_t i) const
    {
        std::vector<uint32_t> chains;
        for (size_t j = 0; j < table.count; ++j)
            if (table.rows[j].kind == spec::Kind::Renewal && SameUnit(table.rows[i].subject, table.rows[j].subject))
                if (uint32_t const first = FactsOf(EffectOf(j)).firstRank)
                    chains.push_back(first);
        return chains;
    }

    bool Blocked(size_t i) const
    {
        SpellFacts const facts = FactsOf(EffectOf(i));
        if (!facts.firstRank)
            return false;
        std::vector<Sibling> const siblings = SiblingsOf(facts.firstRank);
        std::vector<uint32_t> const chains = Chains(i);
        Amounts row = Find(EffectOf(i))->amounts;
        for (Amount& amount : row)
            amount.amount *= static_cast<int32_t>(table.rows[i].stacks);
        for (Effect const& effect : world.effects)
        {
            Spell const* const spell = Find(effect.name);
            if (!spell || effect.place != PlaceOf(table.rows[i].subject))
                continue;
            Block const block = BlockedBy(facts, siblings.data(), siblings.size(), chains.data(), chains.size(),
                                          Present{spell->id, spell->specific, effect.fromBot});
            bool const own = effect.amounts[0].auraType || effect.amounts[1].auraType;
            if (block == Block::Yes ||
                (block == Block::IfCovered && Covered(row, own ? effect.amounts : spell->amounts)))
                return true;
        }
        return false;
    }

    bool Provided(size_t i) const
    {
        spec::Row const& row = table.rows[i];
        if (spec::CountsOwnOnly(row.subject))
            return false;
        bool other = false;
        for (Effect const& effect : world.effects)
            other |= effect.name == EffectOf(i) && effect.place == PlaceOf(row.subject) && !effect.fromBot;
        return other && !Has(EffectOf(i), PlaceOf(row.subject), true);
    }

    std::vector<size_t> Family(size_t i) const
    {
        std::vector<size_t> family;
        SpellFacts const facts = FactsOf(EffectOf(i));
        for (size_t j = 0; j < table.count; ++j)
            if (SameFamily(table.rows[i], facts, table.rows[j], FactsOf(EffectOf(j))))
                family.push_back(j);
        return family;
    }

    bool MemberEligible(size_t j, size_t familySize) const
    {
        Member member;
        member.standing = Standing(j);
        member.termsHold = member.standing && Terms(j);
        member.blocked = !Counted(j) && Blocked(j);
        member.providedByOther = Provided(j);
        return Eligible(member, familySize);
    }

    bool Due(size_t i) const
    {
        spec::Row const& row = table.rows[i];
        if (!Applies(row) || !Standing(i))
            return false;
        spec::EffectState state;
        Effect const* const counted = Counted(i);
        if (counted)
        {
            state.present = true;
            state.stacks = row.stacks;
            state.leftMs = counted->leftMs;
        }
        else if (Blocked(i))
            return false;
        if (!spec::RenewalDue(state, row.stacks, LEAD_MS))
            return false;
        std::vector<size_t> const family = Family(i);
        if (!family.empty())
        {
            size_t const position = static_cast<size_t>(std::find(family.begin(), family.end(), i) - family.begin());
            if (!IsChoice(position, [&](size_t k) { return MemberEligible(family[k], family.size()); }) ||
                PassesOn(family.size(), Provided(i)))
                return false;
        }
        return Terms(i);
    }

    // The actions due among the rows whose action starts with `prefix`
    std::set<std::string> DueWith(std::string_view prefix) const
    {
        std::set<std::string> due;
        for (size_t i = 0; i < table.count; ++i)
            if (table.rows[i].action.substr(0, prefix.size()) == prefix && Due(i))
                due.insert(std::string(table.rows[i].action));
        return due;
    }

    size_t FamilySizeOf(std::string_view action) const
    {
        for (size_t i = 0; i < table.count; ++i)
            if (table.rows[i].action == action && Applies(table.rows[i]))
                return Family(i).size();
        return 0;
    }

private:
    spec::TableView const& table;
    World const& world;
};

using Due = std::set<std::string>;

World Paladin(uint32_t mana, std::string_view seal)
{
    World world;
    world.mana = mana;
    world.known = {"seal of wisdom", "seal of command", "seal of righteousness"};
    if (!seal.empty())
        world.effects.push_back({seal, Place::Self, true});
    return world;
}

Due SealsDue(spec::TableView const& table, World const& world) { return Model(table, world).DueWith("seal of "); }

void Seals()
{
    spec::TableView const ret = paladin::RetributionTable.View();
    Check(SealsDue(ret, Paladin(10, "seal of command")) == Due{"seal of wisdom"}, "seals: 10 % mana picks wisdom");
    Check(SealsDue(ret, Paladin(50, "seal of wisdom")).empty(), "seals: 50 % with wisdom up holds it");
    Check(SealsDue(ret, Paladin(80, "seal of wisdom")) == Due{"seal of command"},
          "seals: 80 % switches to the first damage seal the bot knows (corruption, vengeance unknown: skipped)");
    World all = Paladin(80, "seal of wisdom");
    all.known.insert("seal of corruption");
    Check(SealsDue(ret, all) == Due{"seal of corruption"}, "seals: with corruption known it is the first damage seal");
    Check(SealsDue(ret, Paladin(50, "seal of command")).empty(), "seals: 50 % with a damage seal up keeps it");
    World unlearned = Paladin(10, "");
    unlearned.known.erase("seal of wisdom");
    Check(SealsDue(ret, unlearned) == Due{"seal of command"},
          "seals: under the low line without wisdom learned, the first damage seal");
    Check(SealsDue(ret, Paladin(80, "seal of justice")).empty(),
          "seals: the bot's own seal of justice, cast outside the table, is left alone");

    spec::TableView const holy = paladin::HolyTable.View();
    Check(SealsDue(holy, Paladin(90, "seal of wisdom")).empty(), "holy: wisdom up at 90 % stays");
    Check(SealsDue(holy, Paladin(90, "")) == Due{"seal of wisdom"}, "holy: without a seal, wisdom");
    World holyUnlearned = Paladin(90, "");
    holyUnlearned.known.erase("seal of wisdom");
    Check(SealsDue(holy, holyUnlearned) == Due{"seal of command"}, "holy: wisdom unlearned, the damage seal");

    spec::TableView const prot = paladin::ProtectionTable.View();
    World protWorld = Paladin(80, "seal of wisdom");
    protWorld.known = {"seal of wisdom", "seal of vengeance", "seal of righteousness"};
    Check(SealsDue(prot, protWorld) == Due{"seal of vengeance"}, "prot: 80 % switches in its own order");
    protWorld.mana = 10;
    protWorld.effects = {{"seal of righteousness", Place::Self, true}};
    Check(SealsDue(prot, protWorld) == Due{"seal of wisdom"}, "prot: 10 % picks wisdom");
}

// Another paladin's Retribution Aura passes the turn on to Devotion; the bot goes back once the other has left
void PaladinAuras()
{
    auto const auras = [](spec::TableView const& table, World const& world)
    {
        Due due;
        for (char const* name : {"retribution aura", "devotion aura", "concentration aura"})
            due.merge(Model(table, world).DueWith(name));
        return due;
    };
    for (spec::TableView const& table : {paladin::RetributionTable.View(), paladin::OffhealTable.View()})
    {
        std::string const name(table.name);
        World world;
        world.known = {"retribution aura", "devotion aura"};
        world.options = {"baoe"};
        Check(auras(table, world) == Due{"retribution aura"}, name + ": alone, Retribution Aura");
        world.effects = {{"retribution aura", Place::Self, true}};
        Check(auras(table, world).empty(), name + ": its own Retribution Aura stays");
        world.effects = {{"retribution aura", Place::Self, false}};
        Check(auras(table, world) == Due{"devotion aura"}, name + ": under another's Retribution Aura, Devotion Aura");
        world.effects.push_back({"devotion aura", Place::Self, true});
        Check(auras(table, world).empty(), name + ": both up, nothing to do");
        world.effects = {{"devotion aura", Place::Self, true}};
        Check(auras(table, world) == Due{"retribution aura"}, name + ": the other gone, Retribution Aura again");
        world.known = {"devotion aura"};
        world.effects = {{"retribution aura", Place::Self, false}};
        Check(auras(table, world) == Due{"devotion aura"}, name + ": Retribution Aura unlearned, Devotion Aura");
    }
}

World Warlock(std::string_view option, bool grouped = true)
{
    World world;
    world.known = {"curse of doom",    "curse of the elements", "curse of exhaustion",
                   "curse of tongues", "curse of weakness",     "curse of agony"};
    if (!option.empty())
        world.options = {option};
    world.grouped = grouped;
    return world;
}

inline constexpr auto TwoCurseRows =
    spec::Rows(spec::Renewal("curse of the elements", spec::Subject::Target).Option("curse of elements"),
               spec::Renewal("curse of tongues", spec::Subject::TargetMine).Option("curse of tongues"));

spec::TableView TwoCurses()
{
    return spec::TableView{"two curses", spec::Role::Ranged, 0, TwoCurseRows.rows.data(), TwoCurseRows.Size()};
}

World BothCurses()
{
    World world = Warlock("curse of elements");
    world.options.insert("curse of tongues");
    return world;
}

// The curses due on the target: the family's choice, without the attackers' Agony row
Due TargetCurses(spec::TableView const& table, World const& world)
{
    Due due = Model(table, world).DueWith("curse of ");
    due.erase("curse of agony on attacker");
    return due;
}

void Curses()
{
    // KC.36: one family by context, every spec the same: a hand-set curse, else Elements in a group, else Agony
    spec::TableView const destro = warlock::DestructionTable.View();
    World world = Warlock("");
    Check(TargetCurses(destro, world) == Due{"curse of the elements"},
          "curses: a grouped warlock's elements is due on a clean target");
    Check(TargetCurses(destro, Warlock("", false)) == Due{"curse of agony"},
          "curses: a solo warlock casts agony, not elements");
    world.effects = {{"curse of the elements", Place::Target, false, 60000}};
    Check(TargetCurses(destro, world) == Due{"curse of agony"},
          "two warlocks: with another's elements up the second casts agony");
    world.effects = {{"curse of the elements", Place::Target, false, 500}};
    Check(TargetCurses(destro, world) == Due{"curse of agony"},
          "two warlocks: within the lead the turn passes on to agony");
    world.effects = {{"earth and moon", Place::Target, false}};
    Check(TargetCurses(destro, world) == Due{"curse of the elements"},
          "curses: elements stays due beside earth and moon (its resistance part is not shared)");
    world.effects = {{"curse of the elements", Place::Target, true, 60000}};
    Check(TargetCurses(destro, world).empty(), "curses: the bot's own elements holds, no other curse replaces it");
    Check(TargetCurses(destro, Warlock("curse of weakness")) == Due{"curse of weakness"},
          "curses: a curse set by hand comes before elements");
    for (spec::TableView const& table : {warlock::AfflictionTable.View(), warlock::DemonologyTable.View()})
        Check(TargetCurses(table, Warlock("")) == Due{"curse of the elements"} &&
                  TargetCurses(table, Warlock("", false)) == Due{"curse of agony"},
              "curses: affliction and demonology play the same family");

    spec::TableView const affli = warlock::AfflictionTable.View();
    World agony = Warlock("", false);
    agony.effects = {{"curse of agony", Place::Target, false, 20000}};
    Check(TargetCurses(affli, agony) == Due{"curse of agony"},
          "curses: another warlock's agony does not count (own only, both stay)");
    agony.effects = {{"curse of the elements", Place::Target, true, 60000}};
    Check(TargetCurses(affli, agony) == Due{"curse of agony"},
          "curses: the bot's own elements from a group left is a switch, not a blocker");
    World attacker = Warlock("");
    attacker.effects = {{"curse of the elements", Place::Attacker, true, 60000}};
    Check(Model(affli, attacker).DueWith("curse of agony on attacker").empty(),
          "curses: no agony on an attacker that carries the bot's own elements (one curse per caster)");
    attacker.effects = {{"curse of the elements", Place::Attacker, false, 60000}};
    Check(Model(affli, attacker).DueWith("curse of agony on attacker") == Due{"curse of agony on attacker"},
          "curses: agony on an attacker with another's elements");

    spec::TableView const two = TwoCurses();
    World other = BothCurses();
    other.effects = {{"curse of the elements", Place::Target, false, 60000}};
    Check(Model(two, other).DueWith("curse of ") == Due{"curse of tongues"},
          "two curse options: with another's elements up the second warlock casts its next curse");
    Check(Model(two, BothCurses()).DueWith("curse of ") == Due{"curse of the elements"},
          "two curse options: one curse due at a time, the first in table order");
}

// KC.37: Affliction's Immolate only while the bot's own Unstable Affliction is not on the target (the core keeps the
// two apart per caster, spell_group 1099, which is no family and no block: without the term the two would replace each
// other)
void AfflictionImmolate()
{
    spec::TableView const affli = warlock::AfflictionTable.View();
    World world;
    world.known = {"immolate", "unstable affliction"};
    Check(Model(affli, world).DueWith("immolate") == Due{"immolate"},
          "affliction: immolate is due on a target without the bot's unstable affliction");
    world.effects = {{"unstable affliction", Place::Target, true, 15000}};
    Check(Model(affli, world).DueWith("immolate").empty(),
          "affliction: no immolate over the bot's own unstable affliction");
    world.effects = {{"unstable affliction", Place::Target, false, 15000}};
    Check(Model(affli, world).DueWith("immolate") == Due{"immolate"},
          "affliction: another warlock's unstable affliction does not stop the bot's immolate");
}

World Warrior(int32_t blessing)
{
    World world;
    world.known = {"battle shout"};
    if (blessing)
        world.effects.push_back({"blessing of might", Place::Self, false, 600000, One(MOD_ATTACK_POWER, blessing)});
    return world;
}

void Shout()
{
    spec::TableView const arms = warrior::ArmsTable.View();
    Check(Model(arms, Warrior(550)).DueWith("battle shout").empty(),
          "battle shout: not due beside a stronger blessing of might");
    Check(Model(arms, Warrior(300)).DueWith("battle shout") == Due{"battle shout"},
          "battle shout: due beside a weaker blessing of might");
    Check(Model(arms, Warrior(0)).DueWith("battle shout") == Due{"battle shout"}, "battle shout: due alone");
}

void Stings()
{
    spec::TableView const bm = hunter::BeastMasteryTable.View();
    World world;
    world.known = {"serpent sting"};
    world.effects = {{"scorpid sting", Place::Attacker, true, 15000}};
    Check(Model(bm, world).DueWith("serpent sting on attacker").empty(),
          "serpent sting: not due on an attacker with the bot's own scorpid sting");
    world.effects = {{"scorpid sting", Place::Attacker, false, 15000}};
    Check(Model(bm, world).DueWith("serpent sting on attacker") == Due{"serpent sting on attacker"},
          "serpent sting: another hunter's scorpid sting does not stop it");
    // KC.82: a sleeper keeps the bot's one sting, so no Serpent Sting wakes it
    world.effects = {{"wyvern sting", Place::Attacker, true, 25000}};
    Check(Model(bm, world).DueWith("serpent sting on attacker").empty(),
          "serpent sting: not due on an attacker the bot's Wyvern Sting holds");
    world.effects = {{"serpent sting", Place::Attacker, true, 12000}};
    Check(Model(bm, world).DueWith("serpent sting on attacker").empty(),
          "serpent sting: not due where the bot's own runs");
}

void Debuffs()
{
    spec::TableView const fire = mage::FireTable.View();
    World mage;
    mage.known = {"scorch"};
    Check(Model(fire, mage).DueWith("scorch").empty(), "scorch: never due without the talent that leaves the debuff");
    mage.triggers = {"improved scorch talent"};
    Check(Model(fire, mage).DueWith("scorch") == Due{"scorch"}, "scorch: due on a clean target with the talent");
    mage.effects = {{"winter's chill", Place::Target, false, 15000, One(MOD_ATTACKER_SPELL_CRIT, 5)}};
    Check(Model(fire, mage).DueWith("scorch").empty(), "scorch: not due beside a full winter's chill");
    mage.effects = {{"winter's chill", Place::Target, false, 15000, One(MOD_ATTACKER_SPELL_CRIT, 1)}};
    Check(Model(fire, mage).DueWith("scorch") == Due{"scorch"}, "scorch: due beside one stack of winter's chill");
    mage.effects = {{"improved scorch", Place::Target, false, 20000}};
    Check(Model(fire, mage).DueWith("scorch").empty(), "scorch: another mage's improved scorch counts");

    spec::TableView const cat = druid::CatTable.View();
    World druid;
    druid.known = {"mangle (cat)"};
    Check(Model(cat, druid).DueWith("mangle (cat)") == Due{"mangle (cat)"}, "mangle (cat): due on a clean target");
    druid.effects = {{"mangle (bear)", Place::Target, false, 30000}};
    Check(Model(cat, druid).DueWith("mangle (cat)").empty(), "mangle (cat): not beside mangle (bear)");
    druid.effects = {{"trauma", Place::Target, false, 30000}};
    Check(Model(cat, druid).DueWith("mangle (cat)").empty(), "mangle (cat): not beside trauma");
    druid.effects = {{"prowl", Place::Self, true}};
    Check(Model(cat, druid).DueWith("mangle (cat)").empty(), "mangle (cat): not in prowl");
}

World Hunter(uint32_t mana, std::string_view aspect)
{
    World world;
    world.mana = mana;
    world.known = {"aspect of the pack", "aspect of the cheetah",    "aspect of the wild",  "aspect of the viper",
                   "aspect of the hawk", "aspect of the dragonhawk", "aspect of the monkey"};
    world.options = {"bdps"};
    if (!aspect.empty())
        world.effects.push_back({aspect, Place::Self, true});
    return world;
}

void Aspects()
{
    spec::TableView const bm = hunter::BeastMasteryTable.View();
    Check(Model(bm, Hunter(5, "aspect of the dragonhawk")).DueWith("aspect of") == Due{"aspect of the viper"},
          "aspects: viper under half the low-mana line");
    Check(Model(bm, Hunter(40, "aspect of the viper")).DueWith("aspect of").empty(), "aspects: viper held under 60 %");
    Check(Model(bm, Hunter(70, "aspect of the viper")).DueWith("aspect of") == Due{"aspect of the dragonhawk"},
          "aspects: back to dragonhawk at 70 %");
    World hawk = Hunter(70, "");
    hawk.known.erase("aspect of the dragonhawk");
    Check(Model(bm, hawk).DueWith("aspect of") == Due{"aspect of the hawk"},
          "aspects: hawk where dragonhawk is unknown");
    World pack = Hunter(70, "");
    pack.options = {"bspeed"};
    pack.effects = {{"aspect of the pack", Place::Self, false}};
    Check(Model(bm, pack).DueWith("aspect of").empty(), "aspects: another hunter's pack, nothing to cast");

    spec::TableView const arcane = mage::ArcaneTable.View();
    World armor;
    armor.known = {"molten armor", "mage armor"};
    armor.options = {"bdps"};
    armor.effects = {{"ice armor", Place::Self, true}};
    Check(Model(arcane, armor).DueWith("m") == Due{"molten armor"},
          "armors: a stray ice armor gives way to the table's molten armor");
}

void Coverage()
{
    Check(!Covered(Two(PERIODIC_DAMAGE, 50, MOD_MELEE_RANGED_HASTE, -14), One(MOD_MELEE_RANGED_HASTE, -20)),
          "covered: a stronger slow leaves frost fever's damage");
    Check(!Covered(Two(MOD_DAMAGE_PERCENT_TAKEN, 13, MOD_RESISTANCE, -165), One(MOD_DAMAGE_PERCENT_TAKEN, 13)),
          "covered: earth and moon leaves elements' resistance part");
    Check(Covered(One(MOD_ATTACK_POWER, 548), One(MOD_ATTACK_POWER, 550)), "covered: an equal or stronger blessing");
    Check(!Covered(One(MOD_ATTACK_POWER, 548), One(MOD_ATTACK_POWER, 300)), "covered: not by a weaker one");
    Check(!Covered(Amounts{}, One(MOD_ATTACK_POWER, 300)), "covered: a row without an amount never");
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

void Tables()
{
    std::set<std::string> const absorbed = {"seal",
                                            "low mana",
                                            "aspect of the viper",
                                            "aspect of the dragonhawk",
                                            "aspect of the pack",
                                            "improved scorch",
                                            "molten armor",
                                            "mage armor",
                                            "curse of agony",
                                            "curse of doom",
                                            "curse of the elements",
                                            "curse of exhaustion",
                                            "curse of tongues",
                                            "curse of weakness",
                                            "battle shout",
                                            "mangle (cat)",
                                            "serpent sting on attacker",
                                            "corruption on attacker"};
    std::vector<std::string> bad;
    World const none;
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
    Check(bad.empty(), "no row keeps an Instead the exclusive rule absorbed");

    auto const size = [&](spec::TableView const& table, std::string_view action)
    { return Model(table, none).FamilySizeOf(action); };
    Check(size(paladin::RetributionTable.View(), "seal of wisdom") == 7 &&
              size(paladin::OffhealTable.View(), "seal of command") == 6 &&
              size(paladin::ProtectionTable.View(), "seal of vengeance") == 5 &&
              size(paladin::HolyTable.View(), "seal of righteousness") == 5,
          "families: the seal families hold 7, 6, 5 and 5 rows (ret, offheal, prot, holy)");
    Check(size(paladin::RetributionTable.View(), "devotion aura") == 8,
          "families: the aura family holds its eight rows without Instead");
    Check(size(hunter::BeastMasteryTable.View(), "aspect of the viper") == 8 &&
              size(hunter::MarksmanshipTable.View(), "aspect of the hawk") == 8 &&
              size(hunter::SurvivalTable.View(), "aspect of the pack") == 8,
          "families: each hunter table's aspect family holds 8 rows");
    Check(size(warlock::AfflictionTable.View(), "curse of agony") == 9 &&
              size(warlock::DemonologyTable.View(), "curse of doom") == 9 &&
              size(warlock::DestructionTable.View(), "curse of the elements") == 9,
          "families: each warlock table's curse family holds 9 rows (Target and TargetMine one unit)");
    Check(size(mage::ArcaneTable.View(), "molten armor") == 2 && size(mage::FrostTable.View(), "mage armor") == 2,
          "families: the mage armor family holds 2 rows");
    Check(size(warlock::AfflictionTable.View(), "corruption on attacker") == 0 &&
              size(hunter::SurvivalTable.View(), "serpent sting on attacker") == 0,
          "families: an attacker row shares no family");
}

void Mutants()
{
    spec::TableView const ret = paladin::RetributionTable.View();
    mutant = Mutant::OwnFamilyBlocks;
    bool const ownCaught = SealsDue(ret, Paladin(10, "seal of command")).empty();
    mutant = Mutant::NoOtherSourceSkip;
    World other = BothCurses();
    other.effects = {{"curse of the elements", Place::Target, false, 60000}};
    bool const skipCaught = Model(TwoCurses(), other).DueWith("curse of ").empty();
    mutant = Mutant::HighestWithoutStrength;
    bool const strengthCaught = Model(warrior::ArmsTable.View(), Warrior(300)).DueWith("battle shout").empty();
    mutant = Mutant::TargetMineApart;
    bool const apartCaught = Model(TwoCurses(), BothCurses()).DueWith("curse of ").size() == 2;
    mutant = Mutant::None;
    Check(ownCaught, "mutant OwnFamilyBlocks (the bot's own seal blocks wisdom: seals never switch) is caught");
    Check(skipCaught, "mutant NoOtherSourceSkip (the second warlock idles) is caught");
    Check(strengthCaught, "mutant HighestWithoutStrength (a weaker blessing stops the shout) is caught");
    Check(apartCaught, "mutant TargetMineApart (two curses due at once) is caught");
    Check(SealsDue(ret, Paladin(10, "seal of command")) == Due{"seal of wisdom"} &&
              Model(TwoCurses(), BothCurses()).DueWith("curse of ").size() == 1,
          "with the mutants off the rules hold again");
}
}  // namespace

int main()
{
    Seals();
    PaladinAuras();
    Curses();
    AfflictionImmolate();
    Shout();
    Stings();
    Debuffs();
    Aspects();
    Coverage();
    Tables();
    Mutants();
    std::cout << "spec-exclusive: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
