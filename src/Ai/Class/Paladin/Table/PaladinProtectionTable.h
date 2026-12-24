/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PALADINPROTECTIONTABLE_H
#define PLAYERBOTS_PALADINPROTECTIONTABLE_H

#include "PaladinRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Protection paladin's combat (combat-foundation CFK7), one table at every level: rows in band order, the
// rotation in the old list's order at level 80; a spell not learned yet stands unknown and the next row plays. The
// file name differs from the warrior's ProtectionTable.h: headers are included by bare name

namespace paladin
{
inline constexpr auto ProtectionRows = spec::Rows(
    // Survive, Dispel
    ProtSurviveRows, CureRows, FreedomRows,
    // Interrupt: the interrupts, then Hand of Reckoning and the old chain behind it
    InterruptRows, spec::Taunt("hand of reckoning"), spec::Taunt("righteous defense"), spec::Taunt("avenger's shield"),
    spec::Taunt("judgement of wisdom"), spec::Taunt("judgement of light"),
    // Flight (awareness AS12b): the move tools and the racials
    FleeMoveRows, race::RaceRows,
    // Heal: the bot's own heal while solo; Divine Sacrifice for the group, cancelled right after it is up
    ProtectRows, SoloSelfHealRows, spec::Heal("divine sacrifice", HealthTier::Low, spec::HealScope::GroupHard).AtOnce(),
    spec::Heal("cancel divine sacrifice", HealthTier::Low, spec::HealScope::GroupHard)
        .AtOnce()
        .When(spec::Has("divine sacrifice")),
    // Flight (awareness AS12b): the hinders
    FleeHinderRows,
    // Rotation: the heals under the shield first; Holy Shield's trigger renews it early: it keeps the rule
    BubbleHealRows, SnareRows, spec::Renewal("holy shield", Subject::Self),
    spec::Spender("hammer of wrath").When(spec::Trigger("target critical health")), ProtSealRows, ThreatRows,
    // Holy Wrath's action asks for an undead or a demon in its reach (KC.236)
    spec::Aoe("consecration", spec::Centre::Self, 3), spec::Aoe("holy wrath", spec::Centre::Self, 2),
    spec::Aoe("avenger's shield", spec::Centre::Target, 3), spec::Aoe("judgement of wisdom", spec::Centre::Target, 3),
    spec::Aoe("judgement of light", spec::Centre::Target, 3), spec::Aoe("avenger's shield", spec::Centre::Target, 2),
    spec::Aoe("judgement of wisdom", spec::Centre::Target, 2), spec::Aoe("judgement of light", spec::Centre::Target, 2),
    spec::Spender("consecration").When(DamageManaLine), race::RaceCooldownRows,
    spec::Cooldown("avenging wrath", spec::CooldownUse::Damage), UtilityRows, AuraRows,
    // the old defaults; Judgement of Light stands in for Judgement of Wisdom; Avenger's Shield on one target (KC.232)
    // after Hammer of the Righteous; then Exorcism on the mana line (KC.227)
    spec::Spender("shield of righteousness"), spec::Spender("hammer of the righteous"),
    spec::Spender("avenger's shield"), spec::Spender("judgement of wisdom"), spec::Spender("judgement of light"),
    spec::Spender("exorcism").When(DamageManaLine),
    // Filler
    spec::Filler("melee"));

inline constexpr spec::Table ProtectionTable{"prot", spec::Role::Tank, STRATEGY_TYPE_TANK | STRATEGY_TYPE_MELEE,
                                             ProtectionRows};
}  // namespace paladin

#endif
