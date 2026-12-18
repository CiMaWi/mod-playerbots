/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PALADINROWS_H
#define PLAYERBOTS_PALADINROWS_H

#include "RaceRows.h"
#include "SpecTable.h"

// Paladin row groups (combat-foundation INTERFACE §9): the old generic list, which every spec played, and its options,
// joined in place by the paladin tables at their old numbers

namespace paladin
{
using spec::DispelOn;
using spec::DispelType;
using spec::HealthTier;
using spec::Subject;

// Survive: the heals while bubbled, Lay on Hands, then Divine Shield and its fall-back Divine Protection while no
// bubble is up (INTERFACE 15.22, 15.25)
inline constexpr auto SurviveRows = spec::Rows(
    spec::Defensive("flash of light", HealthTier::Critical).Instead("divine shield low health"),
    spec::Defensive("holy light", HealthTier::Critical).Instead("divine shield low health"),
    spec::Defensive("lay on hands", HealthTier::Critical), spec::Defensive("divine shield", HealthTier::Critical),
    spec::Defensive("divine protection", HealthTier::Critical).When(spec::Lacks("divine shield")));

// Option "cure": Cleanse, Purify below it where Cleanse is not known yet; the bot first, then the party
inline constexpr auto CureRows =
    spec::Rows(spec::Dispel("cleanse disease", DispelOn::Self, DispelType::Disease).Option("cure"),
               spec::Dispel("purify disease", DispelOn::Self, DispelType::Disease).Option("cure"),
               spec::Dispel("cleanse poison", DispelOn::Self, DispelType::Poison).Option("cure"),
               spec::Dispel("purify poison", DispelOn::Self, DispelType::Poison).Option("cure"),
               spec::Dispel("cleanse magic", DispelOn::Self, DispelType::Magic).Option("cure"),
               spec::Dispel("cleanse disease on party", DispelOn::Party, DispelType::Disease).Option("cure"),
               spec::Dispel("purify disease on party", DispelOn::Party, DispelType::Disease).Option("cure"),
               spec::Dispel("cleanse poison on party", DispelOn::Party, DispelType::Poison).Option("cure"),
               spec::Dispel("purify poison on party", DispelOn::Party, DispelType::Poison).Option("cure"),
               spec::Dispel("cleanse magic on party", DispelOn::Party, DispelType::Magic).Option("cure"));

// Dispel, after the cures: Hand of Freedom on the bot or a party member whose movement is impaired; the trigger picks
// the target (combat-foundation CF.59 Q4)
inline constexpr auto FreedomRows = spec::Rows(
    spec::Dispel("hand of freedom on party", DispelOn::Party, DispelType::Magic).Instead("hand of freedom on party"));

// Interrupt: Hammer of Justice on a cast and on an enemy healer
inline constexpr auto InterruptRows = spec::Rows(
    spec::Interrupt("hammer of justice"), spec::Interrupt("hammer of justice on enemy healer", spec::Who::EnemyHealer));

// Heal, at its head: Hand of Protection and Lay on Hands on a party member (INTERFACE 15.16)
inline constexpr auto ProtectRows =
    spec::Rows(spec::Heal("hand of protection on party", HealthTier::Critical).Instead("protect party member"),
               spec::Heal("lay on hands on party", HealthTier::Critical));

// Rotation, at its head: Hammer of Justice on a fleeing or chasing enemy
inline constexpr auto SnareRows =
    spec::Rows(spec::Control("hammer of justice on snare target").Instead("hammer of justice on snare target"));

// Option "bthreat": Righteous Fury
inline constexpr auto ThreatRows = spec::Rows(spec::Renewal("righteous fury", Subject::Self).Option("bthreat"));

// The hold: Turn Evil on the hold's target; then Divine Plea while mana is not high. Holy places its own
// mana row between the two, the others take them together
inline constexpr auto CcRows = spec::Rows(spec::Control("turn undead"));
inline constexpr auto PleaRows = spec::Rows(spec::Recover("divine plea", spec::ManaTier::High));
inline constexpr auto UtilityRows = spec::Rows(CcRows, PleaRows);

// The seal while none is up, in the generic order: Corruption, Vengeance, Command, Righteousness (INTERFACE 15.7)
inline constexpr auto SealRows = spec::Rows(spec::Renewal("seal of corruption", Subject::Self).Instead("seal"),
                                            spec::Renewal("seal of vengeance", Subject::Self).Instead("seal"),
                                            spec::Renewal("seal of command", Subject::Self).Instead("seal"),
                                            spec::Renewal("seal of righteousness", Subject::Self).Instead("seal"));

// Low mana: Seal of Wisdom; where it cannot be cast, the seal chain while no seal of any kind is up (below 70 % mana
// the "seal" trigger reads exactly that; INTERFACE 15.27, CF.59 Q1)
inline constexpr auto WisdomSwapRows =
    spec::Rows(spec::Renewal("seal of wisdom", Subject::Self).Instead("low mana"),
               spec::Renewal("seal of corruption", Subject::Self).Instead("low mana").When(spec::Trigger("seal")),
               spec::Renewal("seal of vengeance", Subject::Self).Instead("low mana").When(spec::Trigger("seal")),
               spec::Renewal("seal of command", Subject::Self).Instead("low mana").When(spec::Trigger("seal")),
               spec::Renewal("seal of righteousness", Subject::Self).Instead("low mana").When(spec::Trigger("seal")));

// Protection's seal while none is up, in its own order: Corruption, Vengeance, Righteousness
inline constexpr auto ProtSealRows = spec::Rows(spec::Renewal("seal of corruption", Subject::Self).Instead("seal"),
                                                spec::Renewal("seal of vengeance", Subject::Self).Instead("seal"),
                                                spec::Renewal("seal of righteousness", Subject::Self).Instead("seal"));

// Protection's low mana: Seal of Wisdom, then its own seal chain while no seal of any kind is up (as WisdomSwapRows)
inline constexpr auto ProtWisdomSwapRows =
    spec::Rows(spec::Renewal("seal of wisdom", Subject::Self).Instead("low mana"),
               spec::Renewal("seal of corruption", Subject::Self).Instead("low mana").When(spec::Trigger("seal")),
               spec::Renewal("seal of vengeance", Subject::Self).Instead("low mana").When(spec::Trigger("seal")),
               spec::Renewal("seal of righteousness", Subject::Self).Instead("low mana").When(spec::Trigger("seal")));

// Holy's seal while none is up: Seal of Wisdom; the generic chain stands in only while Wisdom is missing (the "seal"
// trigger also holds with Wisdom up above 70 % mana, where the old engine pushed nothing; INTERFACE 15.25)
inline constexpr auto HolySealRows = spec::Rows(
    spec::Renewal("seal of wisdom", Subject::Self).Instead("seal"),
    spec::Renewal("seal of corruption", Subject::Self).Instead("seal").When(spec::Lacks("seal of wisdom")),
    spec::Renewal("seal of vengeance", Subject::Self).Instead("seal").When(spec::Lacks("seal of wisdom")),
    spec::Renewal("seal of command", Subject::Self).Instead("seal").When(spec::Lacks("seal of wisdom")),
    spec::Renewal("seal of righteousness", Subject::Self).Instead("seal").When(spec::Lacks("seal of wisdom")));

// The auras, one switch group of options (one on at a time, INTERFACE 15.7, 15.25): Devotion stands in for
// Retribution Aura while that is not learned; Crusader Aura only while mounted
inline constexpr auto AuraRows =
    spec::Rows(spec::Renewal("retribution aura", Subject::Self).Option("baoe"),
               spec::Renewal("devotion aura", Subject::Self).When(spec::Lacks("retribution aura")).Option("baoe"),
               spec::Renewal("devotion aura", Subject::Self).Option("barmor"),
               spec::Renewal("concentration aura", Subject::Self).Option("bcast"),
               spec::Renewal("crusader aura", Subject::Self).Instead("crusader aura").Option("bspeed"),
               spec::Renewal("fire resistance aura", Subject::Self).Option("rfire"),
               spec::Renewal("frost resistance aura", Subject::Self).Option("rfrost"),
               spec::Renewal("shadow resistance aura", Subject::Self).Option("rshadow"));

// Option "healer dps", which the factory gives a paladin whose talents heal: damage while nobody needs a heal, six
// rows the tables place one by one (INTERFACE 15.27, CF.59 Q3)
inline constexpr spec::Row HealerDpsHammerOfWrath =
    spec::Spender("hammer of wrath").When(spec::Trigger("healer should attack")).Option("healer dps");
inline constexpr spec::Row HealerDpsHolyShock =
    spec::Spender("holy shock").When(spec::Trigger("healer should attack")).Option("healer dps");
inline constexpr spec::Row HealerDpsShieldOfRighteousness =
    spec::Spender("shield of righteousness").When(spec::Trigger("healer should attack")).Option("healer dps");
inline constexpr spec::Row HealerDpsJudgementOfLight =
    spec::Spender("judgement of light").When(spec::Trigger("healer should attack")).Option("healer dps");
inline constexpr spec::Row HealerDpsConsecration =
    spec::Spender("consecration").When(spec::Trigger("healer should attack")).Option("healer dps");
inline constexpr spec::Row HealerDpsExorcism =
    spec::Spender("exorcism").When(spec::Trigger("healer should attack")).Option("healer dps");

// Flight (awareness AS12b, AS.28): Hand of Freedom frees the bot itself from a root or slow (CF.192); Hammer of Justice
// on a chaser
inline constexpr auto FleeMoveRows =
    spec::Rows(spec::MoveTool("hand of freedom", spec::Purpose::Free)
                   .Frees(spec::MechanicMask(spec::Mechanic::Root, spec::Mechanic::Snare)));
inline constexpr auto FleeHinderRows =
    spec::Rows(spec::Control("hammer of justice on snare target").Instead("fleeing in reach"));
}  // namespace paladin

#endif
