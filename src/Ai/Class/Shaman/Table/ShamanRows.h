/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SHAMANROWS_H
#define PLAYERBOTS_SHAMANROWS_H

#include "RaceRows.h"
#include "SpecTable.h"

// Shaman row groups (combat-foundation INTERFACE §9), joined in place by the shaman tables

namespace shaman
{
using spec::DispelOn;
using spec::DispelType;
using spec::NotKnows;
using spec::Subject;

// The pet's rows, at the head of every shaman table's Rotation: a new pet gets its stance and its spells toggled once
// (KC.19: no toggle again on a pet that stays, which only undid a player's choice)
inline constexpr auto PetRows =
    spec::Rows(spec::Pet("set pet stance", spec::PetUse::Order), spec::Pet("toggle pet spell", spec::PetUse::Order));

// The self-heal at the low tier (KC.65, as the druid's and the paladin's): Elemental, and the solo Restoration that
// plays its table, press Riptide (known only to Restoration), Lesser Healing Wave, and Healing Wave where Lesser
// Healing Wave is not learned. The group Restoration's party pick holds the bot (it has no Self row)
inline constexpr auto SelfHealRows = spec::Rows(
    spec::Heal("riptide", spec::HealthTier::Low, spec::HealScope::Self),
    spec::Heal("lesser healing wave", spec::HealthTier::Low, spec::HealScope::Self),
    spec::Heal("healing wave", spec::HealthTier::Low, spec::HealScope::Self).Requires(NotKnows("lesser healing wave")));

// Enhancement's: Healing Wave is instant under five Maelstrom Weapon stacks, so it comes first; then the same two
inline constexpr auto MaelstromHealRows = spec::Rows(
    spec::Heal("healing wave", spec::HealthTier::Low, spec::HealScope::Self).When(spec::Has("maelstrom weapon", 5)),
    spec::Heal("lesser healing wave", spec::HealthTier::Low, spec::HealScope::Self),
    spec::Heal("healing wave", spec::HealthTier::Low, spec::HealScope::Self).Requires(NotKnows("lesser healing wave")));

// Heroism and Bloodlust: the core refuses each on the bot's own Exhaustion or Sated (KC.70)
inline constexpr auto LustRows =
    spec::Rows(spec::Cooldown("heroism", spec::CooldownUse::Damage).When(spec::Lacks("exhaustion")).Option("boost"),
               spec::Cooldown("bloodlust", spec::CooldownUse::Damage).When(spec::Lacks("sated")).Option("boost"));

// Option "cure": Cleanse Spirit (a Restoration talent) for poison, disease and curse, Cure Toxins right under the
// poison and disease rows as its fall-back; the party pick holds the bot itself (CF.278)
inline constexpr auto CureRows =
    spec::Rows(spec::Dispel("cleanse spirit poison on party", DispelOn::Party, DispelType::Poison).Option("cure"),
               spec::Dispel("cure toxins poison on party", DispelOn::Party, DispelType::Poison).Option("cure"),
               spec::Dispel("cleanse spirit disease on party", DispelOn::Party, DispelType::Disease).Option("cure"),
               spec::Dispel("cure toxins disease on party", DispelOn::Party, DispelType::Disease).Option("cure"),
               spec::Dispel("cleanse spirit curse on party", DispelOn::Party, DispelType::Curse).Option("cure"));

// A totem row: its option is the totem strategy's name (one per element is on, its sibling group), its rule the old
// trigger until the totem phase step lands a Totem rule
constexpr spec::Row Totem(std::string_view action, std::string_view trigger, std::string_view option)
{
    return spec::Renewal(action, Subject::Totem).Instead(trigger).Option(option);
}

// A totem that helps the attack or the armour: a healer leaves it out in an arena once the gates are open
// (ThriftRules.h)
constexpr spec::Row DearTotem(std::string_view action, std::string_view trigger, std::string_view option)
{
    return Totem(action, trigger, option).When(spec::Trigger("mana to spare"));
}

// The caster's totems: every set row (the totem on the bar) above every drop row (the totem in the world), as the
// old strategies' 60 and 55. The rows right under a drop row are its old node's alternatives (INTERFACE 15.22); a set
// row's fall-back is the old build-time choice, for a totem not learned yet. Wrath of Air falls to Grounding, not to
// Windfury (a melee totem, SHAMAN-10)
inline constexpr auto CasterTotemRows = spec::Rows(
    // set: earth
    Totem("set strength of earth totem", "set strength of earth totem", "strength of earth"),
    Totem("set stoneskin totem", "set stoneskin totem", "stoneskin"),
    Totem("set tremor totem", "set tremor totem", "tremor"),
    Totem("set earthbind totem", "set earthbind totem", "earthbind"),
    // set: fire
    Totem("set searing totem", "set searing totem", "searing"), Totem("set magma totem", "set magma totem", "magma"),
    Totem("set flametongue totem", "set flametongue totem", "flametongue"),
    Totem("set totem of wrath", "set totem of wrath", "wrath"),
    Totem("set flametongue totem", "set flametongue totem", "wrath").Requires(NotKnows("totem of wrath")),
    Totem("set frost resistance totem", "set frost resistance totem", "frost resistance"),
    // set: water
    Totem("set healing stream totem", "set healing stream totem", "healing stream"),
    Totem("set mana spring totem", "set mana spring totem", "mana spring"),
    Totem("set cleansing totem", "set cleansing totem", "cleansing"),
    Totem("set mana spring totem", "set mana spring totem", "cleansing").Requires(NotKnows("cleansing totem")),
    Totem("set fire resistance totem", "set fire resistance totem", "fire resistance"),
    // set: air
    Totem("set wrath of air totem", "set wrath of air totem", "wrath of air"),
    Totem("set grounding totem", "set grounding totem", "wrath of air").Requires(NotKnows("wrath of air totem")),
    Totem("set windfury totem", "set windfury totem", "windfury"),
    Totem("set grounding totem", "set grounding totem", "windfury").Requires(NotKnows("windfury totem")),
    Totem("set nature resistance totem", "set nature resistance totem", "nature resistance"),
    Totem("set grounding totem", "set grounding totem", "grounding"),
    // drop: earth
    DearTotem("strength of earth totem", "no earth totem", "strength of earth"),
    DearTotem("stoneskin totem", "no earth totem", "strength of earth"),
    DearTotem("stoneskin totem", "no earth totem", "stoneskin"), Totem("tremor totem", "no earth totem", "tremor"),
    Totem("earthbind totem", "no earth totem", "earthbind"),
    // drop: fire; Magma Totem for three enemies in its pulse at the bot (KC.67), above the option's totem
    spec::Aoe("magma totem", spec::Centre::Self, 3).When(spec::Trigger("mana to spare")).Option("aoe"),
    DearTotem("searing totem", "no fire totem", "searing"), DearTotem("magma totem", "no fire totem", "magma"),
    DearTotem("searing totem", "no fire totem", "magma"),
    DearTotem("flametongue totem", "no fire totem", "flametongue"),
    DearTotem("searing totem", "no fire totem", "flametongue"), Totem("totem of wrath", "no fire totem", "wrath"),
    DearTotem("flametongue totem", "no fire totem", "wrath"), DearTotem("searing totem", "no fire totem", "wrath"),
    Totem("frost resistance totem", "no fire totem", "frost resistance"),
    // drop: water
    Totem("healing stream totem", "no water totem", "healing stream"),
    Totem("mana spring totem", "no water totem", "mana spring"),
    Totem("healing stream totem", "no water totem", "mana spring").Requires(NotKnows("mana spring totem")),
    Totem("cleansing totem", "no water totem", "cleansing"), Totem("mana spring totem", "no water totem", "cleansing"),
    Totem("fire resistance totem", "no water totem", "fire resistance"),
    // drop: air
    DearTotem("wrath of air totem", "no air totem", "wrath of air"),
    Totem("grounding totem", "no air totem", "wrath of air"), DearTotem("windfury totem", "no air totem", "windfury"),
    Totem("grounding totem", "no air totem", "windfury"),
    Totem("nature resistance totem", "no air totem", "nature resistance"),
    Totem("grounding totem", "no air totem", "grounding"));

// Survive, against players: Stoneclaw Totem with its glyph is a shield on the bot every 30 s, so at medium health
inline constexpr auto StoneclawShieldRow =
    spec::Rows(spec::Defensive("stoneclaw totem", spec::HealthTier::Medium).When(spec::Trigger("stoneclaw shield")));

// Rotation, above the set totems, against players (class matchups VM6, VM7): Tremor Totem while an enemy may have a
// fear, else Earthbind under a melee player that comes for the bot; Grounding Totem for a cast at the party it can
// take. "no earth totem" and "no air totem" leave them standing
inline constexpr auto AnswerTotemRows = spec::Rows(
    spec::Spender("grounding totem").When(spec::Trigger("cast to ground")),
    spec::Spender("tremor totem").When(spec::EnemyReady(EnemyPictureRules::Fear), spec::Trigger("earth slot free")),
    spec::Spender("earthbind totem")
        .When(spec::NoEnemyReady(EnemyPictureRules::Fear), spec::TargetToSnare(), spec::Trigger("earth slot free")));

// Rotation, right after them (VM7): Frost Shock keeps a melee player off a shaman who casts, and the melee shaman on
// who fights from afar
inline constexpr auto SnareRow = spec::Rows(spec::Spender("frost shock on enemy").When(spec::TargetToSnare()));
inline constexpr auto CatchRow = spec::Rows(spec::Spender("frost shock on enemy").When(spec::TargetToCatch()));

// Flight (awareness AS12b, AS.28): Thunderstorm while a chaser is in strike reach
inline constexpr auto FleeThunderstormRow =
    spec::Rows(spec::MoveTool("thunderstorm", spec::Purpose::Escape).Instead("fleeing in reach"));
}  // namespace shaman

#endif
