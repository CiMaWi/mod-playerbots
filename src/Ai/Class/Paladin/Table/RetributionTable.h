/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_RETRIBUTIONTABLE_H
#define PLAYERBOTS_RETRIBUTIONTABLE_H

#include "PaladinRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Retribution paladin's combat (combat-foundation CFK7), one table at every level, also played by a solo Holy
// paladin (INTERFACE 15.2): rows in band order, the rotation in the old list's order at level 80; a spell not learned
// yet stands unknown and the next row plays

namespace paladin
{
// Retribution's seal family (class-combat-3 KE1b): Wisdom as in SealRows, then Command above the stacking seals while
// solo (a short fight never stacks them), then the generic order
inline constexpr auto RetributionSealRows =
    spec::Rows(spec::Renewal("seal of wisdom", Subject::Self).When(spec::PowerBelow(30)),
               spec::Renewal("seal of wisdom", Subject::Self).When(spec::PowerBelow(70), spec::Has("seal of wisdom")),
               spec::Renewal("seal of command", Subject::Self).When(spec::Solo()),
               spec::Renewal("seal of corruption", Subject::Self), spec::Renewal("seal of vengeance", Subject::Self),
               spec::Renewal("seal of command", Subject::Self), spec::Renewal("seal of righteousness", Subject::Self));

inline constexpr auto RetributionRows = spec::Rows(
    // Survive, Dispel, Interrupt
    SurviveRows, CureRows, FreedomRows, InterruptRows, HoldFirstRows,
    // Flight (awareness AS12b): the move tools and the racials
    FleeMoveRows, race::RaceRows,
    // Heal: the party's protection, then the bot's own heal
    ProtectRows, SelfHealRows,
    // Flight (awareness AS12b): the hinders
    FleeHinderRows,
    // Rotation: the heals under the shield first
    BubbleHealRows, SnareRows, ThreatRows, RetributionSealRows, spec::Aoe("divine storm", spec::Centre::Self, 3),
    // Holy Wrath's action asks for an undead or a demon in its reach (KC.236)
    spec::Aoe("consecration", spec::Centre::Self, 3), spec::Aoe("holy wrath", spec::Centre::Self, 2),
    race::RaceCooldownRows, spec::Cooldown("avenging wrath", spec::CooldownUse::Damage), UtilityRows, AuraRows,
    // the old defaults, each "healer dps" row right above the default of its old number; Judgement of Light stands
    // in for Judgement of Wisdom. Exorcism is instant on The Art of War; as a cast from 20 (KC.227) it damages any
    // enemy out of melee reach, or at any reach without the talent. That row and the tail's Consecration keep the mana
    // line
    HealerDpsHammerOfWrath, spec::Spender("hammer of wrath"), HealerDpsHolyShock, spec::Spender("judgement of wisdom"),
    spec::Spender("judgement of light"), HealerDpsShieldOfRighteousness, spec::Spender("crusader strike"),
    HealerDpsJudgementOfLight, spec::Spender("divine storm"),
    spec::Proc("exorcism", "the art of war", spec::Subject::Target),
    spec::Spender("exorcism").When(DamageManaLine, spec::Trigger("exorcism by hand")), HealerDpsConsecration,
    HealerDpsExorcism, spec::Spender("consecration").When(DamageManaLine),
    // Filler
    spec::Filler("melee"));

inline constexpr spec::Table RetributionTable{"ret", spec::Role::Melee, STRATEGY_TYPE_DPS | STRATEGY_TYPE_MELEE,
                                              RetributionRows};
}  // namespace paladin

#endif
