/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SPECTABLE_H
#define PLAYERBOTS_SPECTABLE_H

// A spec's combat as one ordered constexpr table of rows (the combat foundation's spec table). Pure: no core
// header, so tests/spec-table-selftest.cpp compiles it alone.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "EnemyKinds.h"

namespace spec
{
// The twenty kinds; a kind selects the band and the shared "when" (its rule, owned by the base)
enum class Kind : uint8_t
{
    Defensive,
    Dispel,
    Interrupt,
    MoveTool,
    Opener,
    Heal,
    Form,
    Renewal,
    Proc,
    Cooldown,
    Recover,
    Aoe,
    Control,
    Pet,
    Builder,
    Spender,
    Filler,
    Taunt,
    Shed,     // a spell that sheds the bot's threat while an enemy turns on it (CF.254)
    Redirect  // a spell that gives the bot's threat to the tank (CF.255)
};

// What a Cooldown row is for (CF.201): the kind stays, the use sorts the rows. Its owner is INTERFACE 15.39's: Damage
// is the big cooldown rule's (CooldownRules.h), the others have none yet
enum class CooldownUse : uint8_t
{
    Damage,   // a burst: the rule holds it for a hard fight
    Recover,  // a resource back (rage, mana, energy)
    Reset,    // other cooldowns reset
    Move,     // a charge
    Threat,   // threat given or redirected, a stun for the pet's threat
    Revive,   // a dead party member back
    Guard     // a ward used freely
};
constexpr size_t KIND_COUNT = 20;

// In the order a table lists its rows, top to bottom
enum class Band : uint8_t
{
    Survive,
    Dispel,
    Interrupt,
    Move,
    Heal,
    Rotation,
    Filler
};
constexpr size_t BAND_COUNT = 7;

enum class Role : uint8_t
{
    Melee,
    Ranged,
    Healer,
    Tank
};

enum class HealthTier : uint8_t
{
    Critical,
    Low,
    Medium,
    AlmostFull
};

// None: a Recover row of another resource (it names it) or one that carries Instead
enum class ManaTier : uint8_t
{
    None,
    Low,
    Medium,
    High
};

// What a Recover row gets back (CF.78; INTERFACE §3.1): CombatTally::Resource's values, checked where the core is
// included; None: a mana row (its tier) or one with Instead
enum class Resource : uint8_t
{
    Mana = 0,
    Rage = 1,
    Energy = 3,
    Runes = 5,
    RunicPower = 6,
    Reagent = 8,
    Ammo = 9,
    None = 255
};

enum class HealScope : uint8_t
{
    One,
    Group,
    GroupHard,
    Self,    // the bot itself, by the defensive rule (CF.189)
    Pet,     // the bot's pet, below the tier line while it lives (KC.19)
    Protect  // the unit `party member to protect` names (KC.24)
};

// Party: the group's members, the bot itself among them (CF.278 (1))
enum class DispelOn : uint8_t
{
    Party,
    Enemy
};

// The core's DispelType values (SharedDefines.h), checked where the core is included
enum class DispelType : uint8_t
{
    Magic = 1,
    Curse = 2,
    Disease = 3,
    Poison = 4,
    Enrage = 9  // DISPEL_ENRAGE (KC.18)
};

// What a Pet row does (KC.19): summon the pet, or order it once per new pet
enum class PetUse : uint8_t
{
    None,
    Summon,
    Order
};

// What a Control row does (KC.23): crowd-control a target (the `cc target` rule), or relieve a held one
enum class ControlUse : uint8_t
{
    Cc,
    Relieve
};

// A Renewal or Proc row's subject, whom its action acts on (a Renewal counts its effect there; CF.250); Totem is
// reserved for Renewal (Instead only). Tank: the unit of the `main tank` value (KC.22). Attacker: an attacker of the
// bot without the bot's effect (the pick of the old "... on attacker" triggers)
enum class Subject : uint8_t
{
    Self,
    Party,
    Target,
    TargetMine,
    Totem,
    Pet,
    Attacker,
    Tank
};

// Whose effect a Renewal row counts: the bot's own on a mine subject, anyone's otherwise
constexpr bool CountsOwnOnly(Subject subject) { return subject == Subject::TargetMine || subject == Subject::Attacker; }

enum class Who : uint8_t
{
    Target,
    EnemyHealer
};

enum class Purpose : uint8_t
{
    Close,
    Escape,
    Free  // frees the bot from a hold: the row names what it frees (Frees), its rule is FreeRowTrigger (CF.191)
};

// The core's Mechanics values (SharedDefines.h) a Free row names, checked where the core is included
enum class Mechanic : uint8_t
{
    Charm = 1,
    Disoriented = 2,
    Fear = 5,
    Root = 7,
    Sleep = 10,
    Snare = 11,
    Stun = 12,
    Freeze = 13,
    Knockout = 14,
    Polymorph = 17,
    Banish = 18,
    Shackle = 20,
    Turn = 23,
    Horror = 24,
    Daze = 27,
    Sapped = 30
};

template <typename... Mechanics>
constexpr uint64_t MechanicMask(Mechanics... mechanics)
{
    return ((uint64_t{1} << static_cast<uint8_t>(mechanics)) | ...);
}

// Every loss of control and movement mechanic: the core's IMMUNE_TO_MOVEMENT_IMPAIRMENT_AND_LOSS_CONTROL_MASK
constexpr uint64_t LOSS_OF_CONTROL_AND_MOVEMENT = MechanicMask(
    Mechanic::Charm, Mechanic::Disoriented, Mechanic::Fear, Mechanic::Root, Mechanic::Sleep, Mechanic::Snare,
    Mechanic::Stun, Mechanic::Freeze, Mechanic::Knockout, Mechanic::Polymorph, Mechanic::Banish, Mechanic::Shackle,
    Mechanic::Turn, Mechanic::Horror, Mechanic::Daze, Mechanic::Sapped);

enum class Centre : uint8_t
{
    Self,
    Target,
    Ground,
    Totem,
    Pet
};

enum class Owner : uint8_t
{
    Any,
    Mine
};
inline constexpr Owner Any = Owner::Any;
inline constexpr Owner Mine = Owner::Mine;

// A `when` term: O(1), read every tick
enum class Atom : uint8_t
{
    None,
    HealthBelow,
    TargetHealthBelow,
    PowerAtLeast,
    PowerBelow,
    Combo,
    Has,
    Lacks,
    TargetHas,
    TargetLacks,
    Attackers,
    Solo,
    Grouped,
    Trigger,
    CastAtMe,      // the current target casts at the bot in a school the row's spell stops (KC.25)
    TargetUnheld,  // the current target is neither frozen nor rooted (KC.43)
    Unattacked,    // no unit or casting player is on the bot (KC.45: its "my attacker count" is 0)
    // The enemy picture (EnemyPicture.h, class matchups VM3). All are false against a creature but TargetIsCreature
    TargetIsPlayer,
    TargetIsCreature,
    TargetStyle,     // it fights in one of the styles
    TargetReady,     // it may have one of the kinds of tool ready
    TargetSpent,     // it used one of a kind, and none of that kind can be back
    EnemyReady,      // any enemy of the fight, seen a moment ago, may have one of the kinds ready
    TargetSheds,     // it shows a form or a buff that sheds roots and snares
    TargetToSnare,   // a melee player that comes for the bot, neither slowed nor able to shed it
    TargetToCatch,   // a shooter, caster or healer that leaves the bot's melee reach, not slowed
    TargetToDrain,   // a healer whose mana is worth more than its health now
    TargetToWeaken,  // a player with a healer on its side, whose heals nothing weakens yet
    TargetCasts,     // it lives by its casts
    NoEnemyReady,    // no enemy of the fight can have one of the kinds ready
    FearableOnMe     // an enemy player of one of the styles is on the bot in reach, and shows nothing that stops fear
};

struct Term
{
    Atom atom = Atom::None;
    uint32_t number = 0;    // a percentage, power or combo points, stacks, attackers, a mask of kinds or of styles
    std::string_view name;  // an aura or a registered trigger
    Owner owner = Owner::Any;
};

constexpr Term MakeTerm(Atom atom, uint32_t number, std::string_view name = {}, Owner owner = Owner::Any)
{
    Term term;
    term.atom = atom;
    term.number = number;
    term.name = name;
    term.owner = owner;
    return term;
}

constexpr Term HealthBelow(uint32_t percent) { return MakeTerm(Atom::HealthBelow, percent); }
constexpr Term TargetHealthBelow(uint32_t percent) { return MakeTerm(Atom::TargetHealthBelow, percent); }
// Rage, energy and runic power in points, mana in percent
constexpr Term PowerAtLeast(uint32_t amount) { return MakeTerm(Atom::PowerAtLeast, amount); }
constexpr Term PowerBelow(uint32_t amount) { return MakeTerm(Atom::PowerBelow, amount); }
constexpr Term Combo(uint32_t points) { return MakeTerm(Atom::Combo, points); }
constexpr Term Has(std::string_view aura, uint32_t stacks = 1) { return MakeTerm(Atom::Has, stacks, aura); }
constexpr Term Lacks(std::string_view aura) { return MakeTerm(Atom::Lacks, 0, aura); }
constexpr Term TargetHas(std::string_view aura, Owner owner) { return MakeTerm(Atom::TargetHas, 0, aura, owner); }
constexpr Term TargetLacks(std::string_view aura, Owner owner) { return MakeTerm(Atom::TargetLacks, 0, aura, owner); }
constexpr Term Attackers(uint32_t count) { return MakeTerm(Atom::Attackers, count); }
constexpr Term Solo() { return MakeTerm(Atom::Solo, 0); }
constexpr Term Grouped() { return MakeTerm(Atom::Grouped, 0); }
constexpr Term Trigger(std::string_view name) { return MakeTerm(Atom::Trigger, 0, name); }
constexpr Term CastAtMe() { return MakeTerm(Atom::CastAtMe, 0); }
constexpr Term TargetUnheld() { return MakeTerm(Atom::TargetUnheld, 0); }
constexpr Term Unattacked() { return MakeTerm(Atom::Unattacked, 0); }
constexpr Term TargetIsPlayer() { return MakeTerm(Atom::TargetIsPlayer, 0); }
constexpr Term TargetIsCreature() { return MakeTerm(Atom::TargetIsCreature, 0); }
template <typename... Styles>
constexpr Term TargetStyle(Styles... styles)
{
    return MakeTerm(Atom::TargetStyle, (EnemyPictureRules::StyleBit(styles) | ...));
}
// The kinds are EnemyPictureRules::Tool bits: of several, one is enough
constexpr Term TargetReady(uint32_t kinds) { return MakeTerm(Atom::TargetReady, kinds); }
constexpr Term TargetSpent(uint32_t kinds) { return MakeTerm(Atom::TargetSpent, kinds); }
constexpr Term EnemyReady(uint32_t kinds) { return MakeTerm(Atom::EnemyReady, kinds); }
constexpr Term TargetSheds() { return MakeTerm(Atom::TargetSheds, 0); }
constexpr Term TargetToSnare() { return MakeTerm(Atom::TargetToSnare, 0); }
constexpr Term TargetToCatch() { return MakeTerm(Atom::TargetToCatch, 0); }
constexpr Term TargetToDrain() { return MakeTerm(Atom::TargetToDrain, 0); }
constexpr Term TargetToWeaken() { return MakeTerm(Atom::TargetToWeaken, 0); }
constexpr Term TargetCasts() { return MakeTerm(Atom::TargetCasts, 0); }
constexpr Term NoEnemyReady(uint32_t kinds) { return MakeTerm(Atom::NoEnemyReady, kinds); }
template <typename... Styles>
constexpr Term FearableOnMe(Styles... styles)
{
    return MakeTerm(Atom::FearableOnMe, (EnemyPictureRules::StyleBit(styles) | ...));
}

// The attacker atoms on the bot's attacker count: Attackers(n) at n or more, Unattacked at none (KC12b-1). The count
// takes in an open-world enemy player or pet that fights the bot without swinging at it, a caster (VW11)
constexpr bool AttackerTermHolds(Term const& term, uint32_t attackers)
{
    return term.atom == Atom::Unattacked ? attackers == 0 : attackers >= term.number;
}

// TargetUnheld on the current target's state: a target that is there and neither frozen nor rooted (KC.43)
constexpr bool UnheldTermHolds(bool hasTarget, bool frozen, bool rooted) { return hasTarget && !frozen && !rooted; }

// What the picture says of the current target; each is asked only when the term needs it
template <typename StyleFn, typename KindsFn, typename ShedsFn>
constexpr bool PictureTermHolds(Term const& term, bool hasTarget, bool isPlayer, StyleFn&& style, KindsFn&& kinds,
                                ShedsFn&& sheds)
{
    if (!hasTarget || term.atom == Atom::TargetIsCreature)
        return hasTarget && !isPlayer;
    if (!isPlayer)
        return false;
    switch (term.atom)
    {
        case Atom::TargetIsPlayer:
            return true;
        case Atom::TargetStyle:
            return (EnemyPictureRules::StyleBit(style()) & term.number) != 0;
        case Atom::TargetReady:
            return (kinds().ready & term.number) != 0;
        case Atom::TargetSpent:
            return (kinds().spent & term.number) != 0;
        case Atom::TargetSheds:
            return sheds();
        default:
            return false;
    }
}

constexpr bool TermNeedsMask(Atom atom)
{
    return atom == Atom::TargetStyle || atom == Atom::TargetReady || atom == Atom::TargetSpent ||
           atom == Atom::EnemyReady || atom == Atom::NoEnemyReady || atom == Atom::FearableOnMe;
}

constexpr bool TermNeedsName(Atom atom)
{
    return atom == Atom::Has || atom == Atom::Lacks || atom == Atom::TargetHas || atom == Atom::TargetLacks ||
           atom == Atom::Trigger;
}

// A standing requirement, refreshed with the row's known state, not every tick
enum class Need : uint8_t
{
    None,
    Knows,
    NotKnows,
    Wields
};

enum class Gear : uint8_t
{
    None,
    OffHandWeapon,
    Shield,
    TwoHand,
    Wand,
    Ranged
};

struct Requirement
{
    Need need = Need::None;
    std::string_view spell;
    Gear gear = Gear::None;
};

constexpr Requirement MakeRequirement(Need need, std::string_view spell, Gear gear)
{
    Requirement requirement;
    requirement.need = need;
    requirement.spell = spell;
    requirement.gear = gear;
    return requirement;
}

constexpr Requirement Knows(std::string_view spell) { return MakeRequirement(Need::Knows, spell, Gear::None); }
constexpr Requirement NotKnows(std::string_view spell) { return MakeRequirement(Need::NotKnows, spell, Gear::None); }
constexpr Requirement Wields(Gear gear) { return MakeRequirement(Need::Wields, {}, gear); }

constexpr size_t MAX_WHEN = 4;
constexpr size_t MAX_REQUIRES = 2;

struct Row
{
    Kind kind = Kind::Filler;
    CooldownUse use = CooldownUse::Damage;  // a Cooldown row's use (its builder takes it, no default there)
    std::string_view action;                // a registered action name
    std::string_view effect;                // the aura the kind's rule looks for; empty: the action's spell
    uint32_t stacks = 1;
    HealthTier health = HealthTier::Critical;
    ManaTier mana = ManaTier::None;
    Resource resource = Resource::None;  // a Recover row of a resource other than mana
    HealScope scope = HealScope::One;
    DispelOn dispelOn = DispelOn::Party;
    DispelType dispelType = DispelType::Magic;
    Subject subject = Subject::Self;
    PetUse petUse = PetUse::None;            // a Pet row's use
    ControlUse controlUse = ControlUse::Cc;  // a Control row's use
    Who who = Who::Target;
    Purpose purpose = Purpose::Close;
    Centre centre = Centre::Target;
    uint64_t frees = 0;  // the mechanics a Free row ends on the bot, a Dispel row on a friend (MechanicMask)
    uint32_t count = 0;
    std::array<Term, MAX_WHEN> when{};
    uint8_t whenCount = 0;
    std::array<Requirement, MAX_REQUIRES> needs{};
    uint8_t needCount = 0;
    std::string_view instead;  // a registered trigger that replaces the kind's rule
    std::string_view option;   // a strategy that must be on the combat engine
    bool atOnce = false;       // never waits for a reaction, whatever its kind (AnswerRowRules.h)
    bool overflow = false;     // more terms or requirements than the row holds
    bool awayOnly = false;     // a Free row that is due only to walk away (BreakRules::Reason::Away)

    template <typename... Terms>
    constexpr Row When(Terms const&... terms) const
    {
        Row row = *this;
        (row.AddTerm(terms), ...);
        return row;
    }

    template <typename... Requirements>
    constexpr Row Requires(Requirements const&... requirements) const
    {
        Row row = *this;
        (row.AddRequirement(requirements), ...);
        return row;
    }

    constexpr Row Instead(std::string_view trigger) const
    {
        Row row = *this;
        row.instead = trigger;
        return row;
    }

    constexpr Row Option(std::string_view strategy) const
    {
        Row row = *this;
        row.option = strategy;
        return row;
    }

    constexpr Row Effect(std::string_view aura) const
    {
        Row row = *this;
        row.effect = aura;
        return row;
    }

    // A Free row that is due only to walk away from a melee attacker (pvp-2 VZ7)
    constexpr Row AwayOnly() const
    {
        Row row = *this;
        row.awayOnly = true;
        return row;
    }

    // An exception to its kind: the press prepares another or is the rotation's own, so it does not wait for the bot's
    // reaction (skill-reaction VS14)
    constexpr Row AtOnce() const
    {
        Row row = *this;
        row.atOnce = true;
        return row;
    }

    // The holds a Free row's tool ends (CF.191), or a Dispel row's that frees a friend instead of taking an aura
    constexpr Row Frees(uint64_t mask) const
    {
        Row row = *this;
        row.frees = mask;
        return row;
    }

    // A Renewal row's stack target: due while its effect has fewer stacks (CF.79)
    constexpr Row Stacks(uint32_t target) const
    {
        Row row = *this;
        row.stacks = target;
        return row;
    }

    constexpr void AddTerm(Term const& term)
    {
        if (whenCount < MAX_WHEN)
            when[whenCount++] = term;
        else
            overflow = true;
    }

    constexpr void AddRequirement(Requirement const& requirement)
    {
        if (needCount < MAX_REQUIRES)
            needs[needCount++] = requirement;
        else
            overflow = true;
    }
};

constexpr Row MakeRow(Kind kind, std::string_view action)
{
    Row row;
    row.kind = kind;
    row.action = action;
    return row;
}

// One builder per kind, with the kind's own inputs
constexpr Row Defensive(std::string_view action, HealthTier tier)
{
    Row row = MakeRow(Kind::Defensive, action);
    row.health = tier;
    return row;
}

constexpr Row Dispel(std::string_view action, DispelOn on, DispelType type)
{
    Row row = MakeRow(Kind::Dispel, action);
    row.dispelOn = on;
    row.dispelType = type;
    return row;
}

constexpr Row Interrupt(std::string_view action, Who who = Who::Target)
{
    Row row = MakeRow(Kind::Interrupt, action);
    row.who = who;
    return row;
}

constexpr Row MoveTool(std::string_view action, Purpose purpose)
{
    Row row = MakeRow(Kind::MoveTool, action);
    row.purpose = purpose;
    return row;
}

constexpr Row Opener(std::string_view action) { return MakeRow(Kind::Opener, action); }

// awareness-5 AX7d2: a tool cast before the fight at the neighbour the bot promised to hold first
// (HoldFirstRules::State::Pending). A class's take counts a neighbour as held only by the tools of such rows
inline constexpr std::string_view HOLD_FIRST = "hold first";
constexpr Row HoldFirst(std::string_view action) { return Opener(action).Instead(HOLD_FIRST); }
// The walk into that tool's range, above the tool's own row
constexpr Row ReachHold() { return Opener("reach hold target").Instead("hold out of reach"); }
constexpr bool IsHoldFirst(Row const& row) { return row.kind == Kind::Opener && row.instead == HOLD_FIRST; }

constexpr Row Heal(std::string_view action, HealthTier tier, HealScope scope = HealScope::One)
{
    Row row = MakeRow(Kind::Heal, action);
    row.health = tier;
    row.scope = scope;
    return row;
}

constexpr Row Form(std::string_view action) { return MakeRow(Kind::Form, action); }

constexpr Row Renewal(std::string_view action, Subject subject)
{
    Row row = MakeRow(Kind::Renewal, action);
    row.subject = subject;
    return row;
}

constexpr Row Proc(std::string_view action, std::string_view effect, Subject subject, uint32_t stacks = 1)
{
    Row row = MakeRow(Kind::Proc, action);
    row.effect = effect;
    row.subject = subject;
    row.stacks = stacks;
    return row;
}

constexpr Row Cooldown(std::string_view action, CooldownUse use)
{
    Row row = MakeRow(Kind::Cooldown, action);
    row.use = use;
    return row;
}
constexpr Row Taunt(std::string_view action) { return MakeRow(Kind::Taunt, action); }
constexpr Row Shed(std::string_view action) { return MakeRow(Kind::Shed, action); }
constexpr Row Redirect(std::string_view action) { return MakeRow(Kind::Redirect, action); }

constexpr Row Recover(std::string_view action, ManaTier tier = ManaTier::None)
{
    Row row = MakeRow(Kind::Recover, action);
    row.mana = tier;
    return row;
}

// A Recover row of another resource: due within 2 s of a cast gate refusal for it (CF.78)
constexpr Row Recover(std::string_view action, Resource resource)
{
    Row row = MakeRow(Kind::Recover, action);
    row.resource = resource;
    return row;
}

constexpr Row Aoe(std::string_view action, Centre centre, uint32_t count)
{
    Row row = MakeRow(Kind::Aoe, action);
    row.centre = centre;
    row.count = count;
    return row;
}

constexpr Row Control(std::string_view action, ControlUse use = ControlUse::Cc)
{
    Row row = MakeRow(Kind::Control, action);
    row.controlUse = use;
    return row;
}

constexpr Row Pet(std::string_view action, PetUse use = PetUse::None)
{
    Row row = MakeRow(Kind::Pet, action);
    row.petUse = use;
    return row;
}
constexpr Row Builder(std::string_view action) { return MakeRow(Kind::Builder, action); }
constexpr Row Spender(std::string_view action) { return MakeRow(Kind::Spender, action); }
constexpr Row Filler(std::string_view action) { return MakeRow(Kind::Filler, action); }

// Rows and row groups flattened into one array, in place
template <size_t N>
struct RowList
{
    std::array<Row, N> rows{};

    static constexpr size_t Size() { return N; }
    constexpr Row const& operator[](size_t index) const { return rows[index]; }
};

namespace detail
{
template <typename Part>
struct PartSize;

template <>
struct PartSize<Row>
{
    static constexpr size_t value = 1;
};

template <size_t N>
struct PartSize<RowList<N>>
{
    static constexpr size_t value = N;
};

template <size_t N>
constexpr void Append(RowList<N>& out, size_t& at, Row const& row)
{
    out.rows[at++] = row;
}

template <size_t N, size_t M>
constexpr void Append(RowList<N>& out, size_t& at, RowList<M> const& group)
{
    for (Row const& row : group.rows)
        out.rows[at++] = row;
}
}  // namespace detail

template <typename... Parts>
constexpr auto Rows(Parts const&... parts)
{
    RowList<(detail::PartSize<Parts>::value + ... + 0)> out{};
    size_t at = 0;
    (detail::Append(out, at, parts), ...);
    return out;
}

// Bands: a row's relevance is (top - 1 - ROW_STEP * k) hundredths, k = the table's rows of its band above it, and
// stays above the band's floor (the engine constant it sits on)
struct BandData
{
    uint32_t top;    // hundredths
    uint32_t floor;  // hundredths
    std::string_view word;
};

constexpr uint32_t ROW_STEP = 5;
constexpr std::array<BandData, BAND_COUNT> BANDS = {{{9500, 9000, "survive"},
                                                     {5500, 5000, "dispel"},
                                                     {4500, 4000, "interrupt"},
                                                     {4000, 3500, "move"},
                                                     {3500, 3000, "heal"},
                                                     {1000, 600, "rotation"},
                                                     {600, 500, "filler"}}};

constexpr BandData const& BandInfo(Band band) { return BANDS[static_cast<size_t>(band)]; }

// The rows a band holds: the last one sits ROW_STEP - 1 hundredths above the floor at most
constexpr uint32_t BandCapacity(Band band) { return (BandInfo(band).top - 1 - BandInfo(band).floor) / ROW_STEP + 1; }

constexpr uint32_t RowHundredths(Band band, uint32_t k) { return BandInfo(band).top - 1 - ROW_STEP * k; }
constexpr float RowRelevance(Band band, uint32_t k) { return static_cast<float>(RowHundredths(band, k)) / 100.0f; }

constexpr bool BandsNest()
{
    for (size_t band = 0; band < BAND_COUNT; ++band)
    {
        if (BANDS[band].floor >= BANDS[band].top)
            return false;
        if (band > 0 && BANDS[band].top > BANDS[band - 1].floor)
            return false;
        if (RowHundredths(static_cast<Band>(band), BandCapacity(static_cast<Band>(band)) - 1) <= BANDS[band].floor)
            return false;
    }
    return true;
}
static_assert(BandsNest(), "each band lies below the one above it and its last row above its floor");

constexpr Band BandOf(Kind kind)
{
    switch (kind)
    {
        case Kind::Defensive:
        case Kind::Shed:  // a threat shed answers a danger as a defensive does (CF.253)
            return Band::Survive;
        case Kind::Dispel:
            return Band::Dispel;
        case Kind::Interrupt:
        case Kind::Taunt:  // an enemy that left the bot, answered before the approach (INTERFACE 15.13)
            return Band::Interrupt;
        case Kind::Form:  // a form comes before the approach and heads the band (CF.41)
        case Kind::MoveTool:
        case Kind::Opener:
            return Band::Move;
        case Kind::Heal:
            return Band::Heal;
        case Kind::Filler:
            return Band::Filler;
        default:
            return Band::Rotation;
    }
}

constexpr std::array<std::string_view, KIND_COUNT> KIND_WORDS = {
    "defensive", "dispel", "interrupt", "move tool", "opener",  "heal",    "form",   "renewal", "proc", "cooldown",
    "recover",   "aoe",    "control",   "pet",       "builder", "spender", "filler", "taunt",   "shed", "redirect"};

constexpr std::string_view KindWord(Kind kind) { return KIND_WORDS[static_cast<size_t>(kind)]; }

constexpr std::string_view ResourceWord(Resource resource)
{
    switch (resource)
    {
        case Resource::Mana:
            return "mana";
        case Resource::Rage:
            return "rage";
        case Resource::Energy:
            return "energy";
        case Resource::Runes:
            return "runes";
        case Resource::RunicPower:
            return "runic power";
        case Resource::Reagent:
            return "reagent";
        case Resource::Ammo:
            return "ammo";
        default:
            return "";
    }
}

// The Builder's rule (CF.78, INTERFACE §3.1; I-C2): what a builder's spell builds, read from its spell data once per
// spell id: combo points on its target, and a gain of the bot's power in the core's units (rage and runic power in
// tenths, as GetPower gives them)
struct BuilderGains
{
    uint32_t combo = 0;
    uint32_t power = 0;
};

constexpr uint32_t COMBO_FULL = 5;

// Held while every resource the spell builds is full: the combo points at 5, the power gain past the maximum. A
// builder of nothing the rule reads is never held
constexpr bool BuilderHeld(BuilderGains const& gains, uint32_t combo, uint32_t power, uint32_t maxPower)
{
    if (!gains.combo && !gains.power)
        return false;
    if (gains.combo && combo < COMBO_FULL)
        return false;
    return !gains.power || power + gains.power > maxPower;
}

// The Renewal rule's window (CF.79, INTERFACE §3.1): the lead is the cast time now plus one global cooldown (1.5 s
// with the bot's haste, at least 1 s). The haste factor is the core's cast speed (1 without haste, below 1 with it)
constexpr uint32_t RENEWAL_GCD_MS = 1500;
constexpr uint32_t RENEWAL_GCD_FLOOR_MS = 1000;

constexpr uint32_t RenewalLeadMs(uint32_t castMs, float hasteFactor)
{
    float const gcd = static_cast<float>(RENEWAL_GCD_MS) * hasteFactor;
    return castMs +
           (gcd > static_cast<float>(RENEWAL_GCD_FLOOR_MS) ? static_cast<uint32_t>(gcd) : RENEWAL_GCD_FLOOR_MS);
}

// The effect a Renewal row counts on its subject (CountsOwnOnly picks whose)
struct EffectState
{
    bool present = false;
    uint32_t stacks = 0;
    int32_t leftMs = -1;  // -1: no duration, it lasts until removed
};

// Due when the effect is missing, below the stack target or with at most the lead left. I-C4: never at the stack
// target with more than the lead left
constexpr bool RenewalDue(EffectState const& effect, uint32_t stackTarget, uint32_t leadMs)
{
    if (!effect.present || effect.stacks < stackTarget)
        return true;
    return effect.leftMs >= 0 && static_cast<uint32_t>(effect.leftMs) <= leadMs;
}

#ifdef SPEC_TABLE_MUTANTS
// The selftest's wrong rules, switched at run time; none of it exists outside the test's build
enum class Mutant : uint8_t
{
    None,
    ExtraNodeDirect,     // a state's node is not marked extra (its reach would outlive the state)
    PetStillReserved,    // the Pet kind is reserved again (a row without Instead is refused)
    PetFaultDropped,     // a Pet row with neither a use nor Instead passes
    DamageClauseDropped  // the row-life check passes only an action that asks the target's life
};

inline Mutant mutant = Mutant::None;
#endif

// A reserved kind or subject has no rule yet: its row carries Instead (a Control row without it holds, CF.162).
// Pet is no longer reserved (KC.19); a Pet row without a use or Instead is Fault::PetWithoutUse
constexpr bool IsReserved(Row const& row)
{
#ifdef SPEC_TABLE_MUTANTS
    if (!std::is_constant_evaluated() && mutant == Mutant::PetStillReserved && row.kind == Kind::Pet)
        return true;
#endif
    return row.kind == Kind::Renewal && row.subject == Subject::Totem;
}

constexpr uint32_t AOE_MIN = 2;
constexpr uint32_t AOE_MAX = 4;

// The compile-time checks; Table refuses a table with a fault
enum class Fault : uint8_t
{
    None,
    Empty,
    NoAction,
    EmptyName,
    EmptyMask,
    TooManyTerms,
    ReservedWithoutInstead,
    ProcWithoutEffect,
    AoeCount,
    MissingInput,
    BandOrder,
    OverCapacity,
    NoFinalFiller,
    FinalFillerConditional,
    ExtraRoleWithoutNode,
    FleeTriggerWithoutFlee,
    StateWithoutTrigger,
    FreeWithoutMask,
    PetWithoutUse
};

constexpr Fault CheckRow(Row const& row)
{
    if (row.action.empty())
        return Fault::NoAction;
    if (row.overflow)
        return Fault::TooManyTerms;
    for (uint8_t i = 0; i < row.whenCount; ++i)
    {
        if (row.when[i].atom == Atom::None || (TermNeedsName(row.when[i].atom) && row.when[i].name.empty()))
            return Fault::EmptyName;
        if (TermNeedsMask(row.when[i].atom) && !row.when[i].number)
            return Fault::EmptyMask;
    }
    for (uint8_t i = 0; i < row.needCount; ++i)
        if (row.needs[i].need == Need::None || (row.needs[i].need == Need::Wields && row.needs[i].gear == Gear::None) ||
            (row.needs[i].need != Need::Wields && row.needs[i].spell.empty()))
            return Fault::EmptyName;
    if (IsReserved(row) && row.instead.empty())
        return Fault::ReservedWithoutInstead;
    if (row.kind == Kind::Pet && row.petUse == PetUse::None && row.instead.empty())
    {
#ifdef SPEC_TABLE_MUTANTS
        if (std::is_constant_evaluated() || mutant != Mutant::PetFaultDropped)
#endif
            return Fault::PetWithoutUse;
    }
    if (row.kind == Kind::Proc && (row.effect.empty() || row.stacks == 0))
        return Fault::ProcWithoutEffect;
    if (row.kind == Kind::Aoe && (row.count < AOE_MIN || row.count > AOE_MAX))
        return Fault::AoeCount;
    if (row.kind == Kind::MoveTool && row.purpose == Purpose::Free && row.instead.empty() && !row.frees)
        return Fault::FreeWithoutMask;
    if (row.kind == Kind::Recover && row.instead.empty() &&
        (row.mana == ManaTier::None) == (row.resource == Resource::None || row.resource == Resource::Mana))
        return Fault::MissingInput;
    return Fault::None;
}

constexpr Fault Check(Row const* rows, size_t count)
{
    if (!count)
        return Fault::Empty;

    std::array<uint32_t, BAND_COUNT> perBand{};
    for (size_t i = 0; i < count; ++i)
    {
        if (Fault const fault = CheckRow(rows[i]); fault != Fault::None)
            return fault;

        Band const band = BandOf(rows[i].kind);
        if (i > 0 && band < BandOf(rows[i - 1].kind))
            return Fault::BandOrder;
        // Form rows head the Move band: none follows another Move row
        if (i > 0 && rows[i].kind == Kind::Form && rows[i - 1].kind != Kind::Form &&
            BandOf(rows[i - 1].kind) == Band::Move)
            return Fault::BandOrder;
        if (++perBand[static_cast<size_t>(band)] > BandCapacity(band))
            return Fault::OverCapacity;
    }

    Row const& last = rows[count - 1];
    if (last.kind != Kind::Filler)
        return Fault::NoFinalFiller;
    if (last.whenCount || last.needCount || !last.option.empty())
        return Fault::FinalFillerConditional;
    return Fault::None;
}

template <size_t N>
constexpr Fault Check(RowList<N> const& list)
{
    return Check(list.rows.data(), N);
}

// A role's positioning nodes (INTERFACE §6 item 2); their trigger, action and relevance are the engine's
enum class RoleNode : uint8_t
{
    ReachMelee,
    ReachHeal,
    Flee
};

// The reach node of a role (INTERFACE §15.11 item 4): the one node another role adds to a table; a tank's is the
// melee's (15.12); false for none
constexpr bool ReachNodeOf(Role role, RoleNode& node)
{
    if (role == Role::Melee || role == Role::Tank)
        node = RoleNode::ReachMelee;
    else if (role == Role::Healer)
        node = RoleNode::ReachHeal;
    else
        return false;
    return true;
}

// Another role whose reach node a table adds: a second role of the table (option empty), one an option adds while it
// is on (the cat's `offheal`, the hunter's `trap weave`), or a state: one its own trigger names (Demonology's walk-in
// while Immolation Aura is up, CF.119)
struct ExtraRole
{
    Role role = Role::Melee;
    std::string_view option;
    std::string_view trigger;  // the trigger of the role's node; empty = the role's own
    bool state = false;        // a state: its trigger alone makes the node due
};

constexpr ExtraRole SecondRole(Role role) { return ExtraRole{role, {}, {}}; }
constexpr ExtraRole OptionRole(Role role, std::string_view option, std::string_view trigger = {})
{
    return ExtraRole{role, option, trigger};
}
constexpr ExtraRole StateRole(Role role, std::string_view trigger) { return ExtraRole{role, {}, trigger, true}; }

constexpr size_t MAX_EXTRA_ROLES = 2;

struct ExtraRoles
{
    std::array<ExtraRole, MAX_EXTRA_ROLES> roles{};
    size_t count = 0;
};

template <typename... Extra>
constexpr ExtraRoles Also(Extra const&... extra)
{
    static_assert(sizeof...(Extra) <= MAX_EXTRA_ROLES, "a table adds at most MAX_EXTRA_ROLES roles");
    ExtraRoles out;
    ((out.roles[out.count++] = extra), ...);
    return out;
}

constexpr Fault CheckExtra(ExtraRoles const& extra)
{
    for (size_t e = 0; e < extra.count; ++e)
    {
        RoleNode node{};
        if (!ReachNodeOf(extra.roles[e].role, node))
            return Fault::ExtraRoleWithoutNode;
        if (extra.roles[e].state && extra.roles[e].trigger.empty())
            return Fault::StateWithoutTrigger;
    }
    return Fault::None;
}

// What the engine side reads; the rows and extra roles live in the table's static storage
struct TableView
{
    std::string_view name;
    Role role = Role::Melee;
    uint32_t type = 0;
    Row const* rows = nullptr;
    size_t count = 0;
    ExtraRole const* extra = nullptr;
    size_t extraCount = 0;
    std::string_view fleeTrigger = {};  // the trigger of the role's flee node; empty = the role's own
};

// Never defined: a fault makes the consteval Table call it, which does not compile
void TableFailsItsStaticCheck(Fault fault);

template <size_t N>
struct Table
{
    std::string_view name;  // the strategy name it is registered under
    Role role;
    uint32_t type;  // the GetType() value of the strategy it replaces
    RowList<N> rows;
    ExtraRoles extra;
    std::string_view fleeTrigger;  // empty = the role's own flee trigger (a role with a flee node only)

    consteval Table(std::string_view tableName, Role tableRole, uint32_t tableType, RowList<N> const& tableRows,
                    ExtraRoles const& tableExtra = {}, std::string_view tableFlee = {})
        : name(tableName), role(tableRole), type(tableType), rows(tableRows), extra(tableExtra), fleeTrigger(tableFlee)
    {
        if (!fleeTrigger.empty() && role != Role::Healer && role != Role::Ranged)
            TableFailsItsStaticCheck(Fault::FleeTriggerWithoutFlee);
        if (Fault const fault = Check(rows); fault != Fault::None)
            TableFailsItsStaticCheck(fault);
        if (Fault const fault = CheckExtra(extra); fault != Fault::None)
            TableFailsItsStaticCheck(fault);
    }

    constexpr TableView View() const
    {
        return TableView{name, role, type, rows.rows.data(), N, extra.roles.data(), extra.count, fleeTrigger};
    }
};

// A role node a table emits; option empty: due by its trigger alone, else only while the option is on the combat
// engine. `extra`: an extra role's node (second role, option, state); it goes through "spec role", and a reach it
// grants lasts while the node is due (CF.120)
struct RoleNodeEntry
{
    RoleNode node = RoleNode::ReachMelee;
    std::string_view option;
    std::string_view trigger;  // an extra role's own trigger; empty = the role's
    bool extra = false;
};

// The table's role nodes in emit order: its own role's (melee, tank: reach; healer: reach, flee; ranged: flee),
// then each extra role's reach node that a node due by the role's trigger does not already give
inline std::vector<RoleNodeEntry> RoleNodes(TableView const& table)
{
    std::vector<RoleNodeEntry> nodes;
    if (RoleNode own{}; ReachNodeOf(table.role, own))
        nodes.push_back({own, {}, {}, false});
    if (table.role == Role::Healer || table.role == Role::Ranged)
        nodes.push_back({RoleNode::Flee, {}, {}, false});
    for (size_t e = 0; e < table.extraCount; ++e)
    {
        RoleNode node{};
        if (!ReachNodeOf(table.extra[e].role, node))
            continue;
        bool always = false;
        for (RoleNodeEntry const& entry : nodes)
            always |= entry.node == node && entry.option.empty() && entry.trigger.empty();
        bool extra = true;
#ifdef SPEC_TABLE_MUTANTS
        if (mutant == Mutant::ExtraNodeDirect && table.extra[e].state)
            extra = false;
#endif
        if (!always)
            nodes.push_back({node, table.extra[e].option, table.extra[e].trigger, extra});
    }
    return nodes;
}

// optionOn: the entry's option is on the combat engine (asked only for an entry with one)
constexpr bool RoleNodeDue(RoleNodeEntry const& entry, bool optionOn) { return entry.option.empty() || optionOn; }

// What a row's rule asks at tick time besides its kind's trigger or Instead, outside any check interval (INTERFACE
// §15.4, §15.11): a Form row, Instead or not, waits while an action pushed again after its prerequisites is queued,
// so the action that left the form is cast before the bot shifts back; an Opener row without Instead is due only
// while the bot is stealthed; a Heal row (one patient or a group) yields while it is a long heal, a relieve row of the
// bot's table is live and the patient can wait (CF.153, ControlRules::HealYields)
enum class Gate : uint8_t
{
    None,
    NoAgainQueued,
    Stealthed,
    HealYield
};

constexpr Gate GateOf(Row const& row)
{
    if (row.kind == Kind::Form)
        return Gate::NoAgainQueued;
    if (row.kind == Kind::Opener && row.instead.empty())
        return Gate::Stealthed;
    if (row.kind == Kind::Heal)
        return Gate::HealYield;
    return Gate::None;
}

// The engine asks a fact only for the gate that needs it; the kind's trigger only when the gate is open, except the
// heal's yield, asked only once the heal is due (its facts cost more than the heal's own trigger)
constexpr bool GateOpen(Gate gate, bool againQueued, bool stealthed, bool yields = false)
{
    switch (gate)
    {
        case Gate::NoAgainQueued:
            return !againQueued;
        case Gate::Stealthed:
            return stealthed;
        case Gate::HealYield:
            return !yields;
        default:
            return true;
    }
}

// The engine queue's count of baskets pushed again after their prerequisites (skip-prerequisite baskets): a new such
// basket adds one, a push merged into an existing basket nothing (the basket keeps its flag), the basket's pop or
// removal (end of tick, expiry) takes one back. A count left above zero would hold every Form row for good
struct AgainCount
{
    uint32_t count = 0;

    constexpr void Added(bool again) { count += again ? 1u : 0u; }
    constexpr void Removed(bool again)
    {
        if (again && count)
            --count;
    }
    constexpr bool Queued() const { return count != 0; }
};

// The nodes the generator emits: one per row, whatever the bot knows, at the row's relevance
inline constexpr std::string_view ROW_TRIGGER = "spec row";
// "spec role::<strategy>#<k>": the table's k-th role node (RoleNodes), one an option adds
inline constexpr std::string_view ROLE_TRIGGER = "spec role";

struct Node
{
    std::string trigger;  // "spec row::<strategy>#<index>"
    std::string_view action;
    uint32_t hundredths = 0;
    float relevance = 0.0f;
};

inline std::string RowQualifier(std::string_view strategy, size_t index)
{
    std::string text(strategy);
    text.push_back('#');
    text += std::to_string(index);
    return text;
}

// "<strategy>#<index>" back into its parts; false for anything else
inline bool ParseRowQualifier(std::string_view qualifier, std::string_view& strategy, size_t& index)
{
    size_t const hash = qualifier.rfind('#');
    if (hash == std::string_view::npos || !hash || hash + 1 == qualifier.size())
        return false;

    size_t value = 0;
    for (char const digit : qualifier.substr(hash + 1))
    {
        if (digit < '0' || digit > '9')
            return false;
        value = value * 10 + static_cast<size_t>(digit - '0');
    }

    strategy = qualifier.substr(0, hash);
    index = value;
    return true;
}

// The source of a row's event ("<strategy>#<index> <action>", SpecRowTrigger::getName) back into the row's strategy and
// index; false for any other source
inline bool ParseRowSource(std::string_view source, std::string_view& strategy, size_t& index)
{
    size_t const hash = source.rfind('#');
    return hash != std::string_view::npos &&
           ParseRowQualifier(source.substr(0, source.find(' ', hash)), strategy, index);
}

// A Defensive row that stands in arenas only: a short-cooldown protection asked beside the class's old rows, whose tune
// key `def.sees` takes it out (pvp-2 VZ10; Survival::SmallDefences). Who reads the rows without their terms asks this
inline constexpr std::string_view SMALL_DEFENCE = "small defence";
constexpr bool IsSmallDefence(Row const& row)
{
    for (std::uint8_t i = 0; i < row.whenCount; ++i)
        if (row.when[i].atom == Atom::Trigger && row.when[i].name == SMALL_DEFENCE)
            return true;
    return false;
}

// The kinds the reaction engine asks while the bot casts or channels (CF.81): the generator also emits their rows from
// InitReactionTriggers; the combat engine keeps them for every other moment
constexpr bool IsCastReaction(Kind kind) { return kind == Kind::Defensive || kind == Kind::Interrupt; }

inline std::vector<Node> Nodes(TableView const& table)
{
    std::vector<Node> nodes;
    nodes.reserve(table.count);
    std::array<uint32_t, BAND_COUNT> above{};
    for (size_t i = 0; i < table.count; ++i)
    {
        Band const band = BandOf(table.rows[i].kind);
        uint32_t const k = above[static_cast<size_t>(band)]++;
        Node node;
        node.trigger = std::string(ROW_TRIGGER) + "::" + RowQualifier(table.name, i);
        node.action = table.rows[i].action;
        node.hundredths = RowHundredths(band, k);
        node.relevance = RowRelevance(band, k);
        nodes.push_back(std::move(node));
    }
    return nodes;
}

// The startup checks of a table (CF4's name check runs them once per class): every name a row gives resolves, the
// table is in a sibling group, and no hand-written node of the class sits on a row's relevance. The resolvers are
// callbacks, so the selftest runs them on fakes
enum class SpellName : uint8_t
{
    Unknown,  // no spell of the spell store has the name
    Passive,  // only passive spells have it
    Active
};

// The core's spell effects that deal damage on the cast (SharedDefines.h; no core header here): school damage 2,
// weapon damage without school 17, weapon percent damage 31, weapon damage 58, normalized weapon damage 121 (KC.30)
constexpr bool IsDamageEffect(uint32_t effect)
{
    return effect == 2 || effect == 17 || effect == 31 || effect == 58 || effect == 121;
}

// A spell whose effects (its three effect numbers) include one that pays at once; a pure over-time effect does not
constexpr bool DealsDamageOnCast(std::array<uint32_t, 3> const& effects)
{
    return IsDamageEffect(effects[0]) || IsDamageEffect(effects[1]) || IsDamageEffect(effects[2]);
}

// The row-life answer for an action: it asks the target's life (a debuff action) or any rank of its spell deals
// damage on the cast; `ranks` are the effect numbers of the spells the resolver gathered (KC.30)
inline bool LifeKeptBy(bool asksLife, std::vector<std::array<uint32_t, 3>> const& ranks)
{
    if (asksLife)
        return true;
#ifdef SPEC_TABLE_MUTANTS
    if (mutant == Mutant::DamageClauseDropped)
        return false;
#endif
    for (std::array<uint32_t, 3> const& effects : ranks)
        if (DealsDamageOnCast(effects))
            return true;
    return false;
}

struct RowResolvers
{
    std::function<bool(std::string_view)> hasTrigger;
    std::function<bool(std::string_view)> hasStrategy;
    std::function<SpellName(std::string_view)> spell;
    std::function<std::string(std::string_view)> actionSpell;  // a CastSpellAction's spell, "" for another action
    std::function<bool(std::string_view)> inSiblingGroup;      // the table's strategy name
    std::function<bool(std::string_view)> lifeKept;            // a CastDebuffSpellAction, or a cast that deals damage
    std::set<uint32_t> handWritten;                            // the class's hand-written relevances, in hundredths
};

struct RowFinding
{
    std::string_view kind;  // the known file's entry kind: row-trigger, row-option, row-spell, row-clash, row-group,
                            // row-life
    std::string name;
};

inline std::vector<RowFinding> RowChecks(TableView const& table, RowResolvers const& resolve)
{
    std::vector<RowFinding> findings;
    auto const spellNamed = [&](std::string_view name, bool castable)
    {
        SpellName const found = resolve.spell(name);
        if (found == SpellName::Unknown || (castable && found == SpellName::Passive))
            findings.push_back({"row-spell", std::string(name)});
    };

    if (!resolve.inSiblingGroup(table.name))
        findings.push_back({"row-group", std::string(table.name)});
    for (size_t e = 0; e < table.extraCount; ++e)
        if (!table.extra[e].option.empty() && !resolve.hasStrategy(table.extra[e].option))
            findings.push_back({"row-option", std::string(table.extra[e].option)});
    for (size_t e = 0; e < table.extraCount; ++e)
        if (!table.extra[e].trigger.empty() && !resolve.hasTrigger(table.extra[e].trigger))
            findings.push_back({"row-trigger", std::string(table.extra[e].trigger)});
    if (!table.fleeTrigger.empty() && !resolve.hasTrigger(table.fleeTrigger))
        findings.push_back({"row-trigger", std::string(table.fleeTrigger)});

    std::vector<Node> const nodes = Nodes(table);
    for (size_t i = 0; i < table.count; ++i)
    {
        Row const& row = table.rows[i];
        if (!row.instead.empty() && !resolve.hasTrigger(row.instead))
            findings.push_back({"row-trigger", std::string(row.instead)});
        if (!row.option.empty() && !resolve.hasStrategy(row.option))
            findings.push_back({"row-option", std::string(row.option)});
        if (!row.effect.empty())
            spellNamed(row.effect, false);
        for (uint8_t t = 0; t < row.whenCount; ++t)
        {
            Term const& term = row.when[t];
            if (term.atom == Atom::Trigger && !resolve.hasTrigger(term.name))
                findings.push_back({"row-trigger", std::string(term.name)});
            else if (term.atom != Atom::Trigger && TermNeedsName(term.atom))
                spellNamed(term.name, false);
        }
        for (uint8_t n = 0; n < row.needCount; ++n)
            if (row.needs[n].need == Need::Knows || row.needs[n].need == Need::NotKnows)
                spellNamed(row.needs[n].spell, true);
        if (std::string const spell = resolve.actionSpell(row.action); !spell.empty())
            spellNamed(spell, false);
        // a target renewal asks no life time itself: its action must (CF.18)
        if (row.kind == Kind::Renewal && row.instead.empty() &&
            (row.subject == Subject::Target || row.subject == Subject::TargetMine ||
             row.subject == Subject::Attacker) &&
            !resolve.lifeKept(row.action))
            findings.push_back({"row-life", RowQualifier(table.name, i)});
        if (resolve.handWritten.count(nodes[i].hundredths))
            findings.push_back({"row-clash", RowQualifier(table.name, i)});
    }
    return findings;
}

// The standing state of a row (refreshed on an engine rebuild and every SPELL_ID_REFRESH_MS, one flag per tick)
enum class Standing : uint8_t
{
    Known,
    NoAction,
    UnknownSpell,
    Requirement,
    OptionOff
};

constexpr std::array<std::string_view, 5> STANDING_WORDS = {"known", "no action", "unknown spell", "requirement",
                                                            "option off"};

constexpr std::string_view StandingWord(Standing standing) { return STANDING_WORDS[static_cast<size_t>(standing)]; }

constexpr uint32_t SPELL_ID_REFRESH_MS = 20000;

struct StandingFacts
{
    bool actionExists = true;
    bool castsSpell = false;  // the action is a CastSpellAction
    bool spellKnown = true;   // the cached "spell id" value is not 0
    bool requirementsHold = true;
    bool optionOn = true;  // the option, if any, is on the combat engine
};

constexpr Standing StandingOf(StandingFacts const& facts)
{
    if (!facts.actionExists)
        return Standing::NoAction;
    if (facts.castsSpell && !facts.spellKnown)
        return Standing::UnknownSpell;
    if (!facts.requirementsHold)
        return Standing::Requirement;
    if (!facts.optionOn)
        return Standing::OptionOff;
    return Standing::Known;
}

// fact: the bot knows the requirement's spell (Knows, NotKnows) or wields its gear (Wields)
constexpr bool Holds(Requirement const& requirement, bool fact)
{
    return requirement.need == Need::NotKnows ? !fact : (requirement.need == Need::None || fact);
}

template <typename Fact>
constexpr bool RequirementsHold(Row const& row, Fact&& fact)
{
    for (uint8_t i = 0; i < row.needCount; ++i)
        if (!Holds(row.needs[i], fact(row.needs[i])))
            return false;
    return true;
}

// A row is live in a tick: standing, then the kind's rule (or Instead), then every `when` term; each later check
// runs only when the earlier ones hold
template <typename Rule, typename TermCheck>
constexpr bool IsLive(Row const& row, Standing standing, Rule&& rule, TermCheck&& term)
{
    if (standing != Standing::Known)
        return false;
    if (!rule())
        return false;
    for (uint8_t i = 0; i < row.whenCount; ++i)
        if (!term(row.when[i]))
            return false;
    return true;
}

// One registered trigger shared by rows: one answer, asked again when its interval has passed (interval 0: once
// per tick, i.e. when the tick's time differs)
struct SharedAnswer
{
    bool answer = false;
    bool valid = false;
    uint32_t atMs = 0;

    template <typename Ask>
    bool Read(uint32_t nowMs, uint32_t intervalMs, Ask&& ask)
    {
        if (!valid || (intervalMs ? nowMs - atMs >= intervalMs : nowMs != atMs))
        {
            answer = ask();
            atMs = nowMs;
            valid = true;
        }
        return answer;
    }
};

// Fresh pushes. A basket holds its relevance and kept, the highest relevance a persistent push gave it (0 for
// none). A persistent push raises both, a fresh one only the relevance; at the end of every tick a basket without
// kept goes and any other falls back to kept. With persistent pushes only, kept == relevance always.
struct BasketRelevance
{
    float relevance = 0.0f;
    float kept = 0.0f;
    int16_t row = -1;      // the table row whose push gave `relevance`, -1 for none
    int16_t keptRow = -1;  // and the one that gave `kept`
};

constexpr BasketRelevance PushOf(float relevance, bool fresh, int16_t row = -1)
{
    return {relevance, fresh ? 0.0f : relevance, row, static_cast<int16_t>(fresh ? -1 : row)};
}

constexpr void Merge(BasketRelevance& basket, BasketRelevance const& push)
{
    if (basket.kept < push.kept)
    {
        basket.kept = push.kept;
        basket.keptRow = push.keptRow;
    }
    if (basket.relevance < push.relevance)
    {
        basket.relevance = push.relevance;
        basket.row = push.row;
    }
}

// false: the basket goes
constexpr bool EndOfTick(BasketRelevance& basket)
{
    if (basket.kept <= 0.0f)
        return false;
    basket.relevance = basket.kept;
    basket.row = basket.keptRow;
    return true;
}
}  // namespace spec

#endif
