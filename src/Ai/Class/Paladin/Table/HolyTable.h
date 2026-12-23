/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_HOLYTABLE_H
#define PLAYERBOTS_HOLYTABLE_H

#include "PaladinRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Holy paladin's combat (combat-foundation CFK7), one table at every level: rows in band order, the heals in the
// old list's order; a spell not learned yet stands unknown and the next row plays. A solo Holy paladin plays "ret"
// (INTERFACE 15.2)

namespace paladin
{
using spec::HealScope;

inline constexpr auto HolyRows = spec::Rows(
    // Survive, Dispel, Interrupt
    SurviveRows, CureRows, FreedomRows, InterruptRows,
    // Flight (awareness AS12b): the move tools and the racials
    FleeMoveRows, race::RaceRows,
    // Heal: against players, while a member is in danger, Aura Mastery under Concentration Aura: nothing stops the
    // heals (PvP survival VR17)
    spec::Heal("aura mastery", HealthTier::Low)
        .When(spec::Trigger("heals at risk"), spec::Has("concentration aura")),
    // Heal: Hand of Protection and Lay on Hands, then Holy Shock; Divine Sacrifice for the group and for a member at
    // critical health, cancelled right after it is up; Divine Favor (its crit on the next heal, part of the cost back
    // by Illumination) just before Holy Light on a critical member
    ProtectRows, spec::Heal("holy shock on party", HealthTier::Critical),
    spec::Heal("divine sacrifice", HealthTier::Low, HealScope::GroupHard),
    spec::Heal("cancel divine sacrifice", HealthTier::Low, HealScope::GroupHard).When(spec::Has("divine sacrifice")),
    spec::Heal("divine sacrifice", HealthTier::Critical),
    spec::Heal("cancel divine sacrifice", HealthTier::Critical).When(spec::Has("divine sacrifice")),
    spec::Heal("divine favor", HealthTier::Critical), spec::Heal("holy light on party", HealthTier::Critical),
    spec::Heal("holy light on party", HealthTier::Low), spec::Heal("holy light on party", HealthTier::Medium),
    spec::Heal("flash of light on party", HealthTier::Medium),
    // near full health Flash of Light, Holy Light standing in for it
    spec::Heal("flash of light on party", HealthTier::AlmostFull),
    spec::Heal("holy light on party", HealthTier::AlmostFull),
    // Flight (awareness AS12b): the hinders
    FleeHinderRows,
    // Rotation: the heals under the shield, Beacon of Light and Sacred Shield on the main tank, then the cooldowns
    BubbleHealRows, SnareRows, spec::Renewal("beacon of light on main tank", Subject::Tank),
    spec::Renewal("sacred shield on main tank", Subject::Tank), ThreatRows, race::RaceCooldownRows,
    spec::Cooldown("avenging wrath", spec::CooldownUse::Damage).When(spec::Trigger("medium group heal setting")),
    spec::Recover("divine illumination", spec::ManaTier::Medium), HoldRows,
    // Divine Plea halves the heals for 15 s: below the medium line only, and it sits after the heals
    spec::Recover("divine plea", spec::ManaTier::Medium), HolySealRows, AuraRows,
    // option "healer dps", the ranged spells only (Shield of Righteousness and Consecration need melee), then the old
    // default on the mana line: a drained healer regains the Judgement's 5 % of base mana before a heal's 7 %, so
    // without the line the Judgement took the mana of the next heal
    HealerDpsHammerOfWrath, HealerDpsHolyShock, HealerDpsJudgementOfLight, HealerDpsExorcism,
    spec::Spender("judgement of light").When(DamageManaLine),
    // Filler
    spec::Filler("melee"));

inline constexpr spec::Table HolyTable{"holy", spec::Role::Healer, STRATEGY_TYPE_HEAL | STRATEGY_TYPE_RANGED, HolyRows};
}  // namespace paladin

#endif
