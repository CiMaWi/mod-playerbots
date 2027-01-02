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

// Survive (KC.228): Divine Shield first, Divine Protection in its place before it is learned, then Lay on Hands. The
// three exclude each other for 2 min (Forbearance), so the long-cooldown heal stays the reserve; the heals under the
// shield are BubbleHealRows
inline constexpr auto SurviveRows =
    spec::Rows(spec::Defensive("divine shield", HealthTier::Critical),
               spec::Defensive("divine protection", HealthTier::Critical).Requires(spec::NotKnows("divine shield")),
               spec::Defensive("lay on hands", HealthTier::Critical));

// Protection's survive (KC.228): Divine Protection at low health, Lay on Hands at critical, the shield only solo (a
// grouped tank's shield drops its enemies' aggro). Divine Protection's Forbearance holds the other two back for 2 min
inline constexpr auto ProtSurviveRows = spec::Rows(
    spec::Defensive("divine protection", HealthTier::Low), spec::Defensive("lay on hands", HealthTier::Critical),
    spec::Defensive("divine shield", HealthTier::Critical).When(spec::Solo()));

// Heal (KC.228, PAL-13): the bot's own heal at low health: the instant Flash of Light on The Art of War, Holy Light,
// Flash of Light where Holy Light cannot be paid. The trigger passes over the talent's passive aura of the same name
inline constexpr auto SelfHealRows = spec::Rows(
    spec::Heal("flash of light", HealthTier::Low, spec::HealScope::Self).When(spec::Trigger("the art of war")),
    spec::Heal("holy light", HealthTier::Low, spec::HealScope::Self),
    spec::Heal("flash of light", HealthTier::Low, spec::HealScope::Self));

// Protection's self-heal: the same, only solo (a grouped tank has a healer and does not stand in a 2.5 s cast)
inline constexpr auto SoloSelfHealRows =
    spec::Rows(spec::Heal("flash of light", HealthTier::Low, spec::HealScope::Self)
                   .When(spec::Trigger("the art of war"), spec::Solo()),
               spec::Heal("holy light", HealthTier::Low, spec::HealScope::Self).When(spec::Solo()),
               spec::Heal("flash of light", HealthTier::Low, spec::HealScope::Self).When(spec::Solo()));

// Rotation, at its head (KC.228): the heals under Divine Shield. The bot's danger is nil while it is immune, so the
// defensive rule cannot carry them; the old trigger's terms do
inline constexpr auto BubbleHealRows =
    spec::Rows(spec::Spender("holy light").When(spec::Has("divine shield"), spec::HealthBelow(80)),
               spec::Spender("flash of light").When(spec::Has("divine shield"), spec::HealthBelow(80)));

// Option "cure": Cleanse, Purify below it where Cleanse is not known yet; the party pick holds the bot itself (CF.278)
inline constexpr auto CureRows =
    spec::Rows(spec::Dispel("cleanse disease on party", DispelOn::Party, DispelType::Disease).Option("cure"),
               spec::Dispel("purify disease on party", DispelOn::Party, DispelType::Disease).Option("cure"),
               spec::Dispel("cleanse poison on party", DispelOn::Party, DispelType::Poison).Option("cure"),
               spec::Dispel("purify poison on party", DispelOn::Party, DispelType::Poison).Option("cure"),
               spec::Dispel("cleanse magic on party", DispelOn::Party, DispelType::Magic).Option("cure"));

// Dispel, after the cures: Hand of Freedom on a party member whose movement is impaired; the trigger picks the target,
// since the dispel pick reads Magic only and many roots are not magic (KC.235). The bot's own root is FleeMoveRows'
inline constexpr auto FreedomRows =
    spec::Rows(spec::Dispel("hand of freedom on party", DispelOn::Party, DispelType::Magic)
                   .Instead("hand of freedom on party")
                   .Frees(spec::MechanicMask(spec::Mechanic::Root, spec::Mechanic::Snare)));

// Interrupt: Hammer of Justice on a cast and on an enemy healer
inline constexpr auto InterruptRows = spec::Rows(
    spec::Interrupt("hammer of justice"), spec::Interrupt("hammer of justice on enemy healer", spec::Who::EnemyHealer));

// Heal, at its head: Hand of Protection and Lay on Hands on a party member (INTERFACE 15.16), then Hand of Sacrifice at
// low health on the heal pick (KC.235), a tank too: no immunity goes on a tank (ProtectRules.h)
inline constexpr auto ProtectRows =
    spec::Rows(spec::Heal("hand of protection on party", HealthTier::Critical, spec::HealScope::Protect),
               spec::Heal("lay on hands on party", HealthTier::Critical),
               spec::Heal("hand of sacrifice on party", HealthTier::Low));

// Rotation, at its head: Hammer of Justice on a fleeing or chasing enemy
inline constexpr auto SnareRows =
    spec::Rows(spec::Control("hammer of justice on snare target", spec::ControlUse::Relieve));

// Option "bthreat": Righteous Fury
inline constexpr auto ThreatRows = spec::Rows(spec::Renewal("righteous fury", Subject::Self).Option("bthreat"));

// Move, at its head: a neighbour of the target is held before the fight begins (awareness-5 AX7d2, AX7d3)
inline constexpr auto HoldFirstRows = spec::Rows(spec::ReachHold(), spec::HoldFirst("repentance"));

// The hold (KC.229): Repentance, then Turn Evil, on the hold's target (`cc target`); Repentance first, it holds
// without a flight, and a paladin without the talent plays Turn Evil. Then Divine Plea while mana is not high. Holy
// places its own mana row between the two, the others take them together
inline constexpr auto HoldRows = spec::Rows(spec::Control("repentance"), spec::Control("turn undead"));
inline constexpr auto PleaRows = spec::Rows(spec::Recover("divine plea", spec::ManaTier::High));
inline constexpr auto UtilityRows = spec::Rows(HoldRows, PleaRows);

// The seal, one family (KC.21): Seal of Wisdom under the low-mana line, held under 70 % mana once up, then the damage
// seals in the generic order: Corruption, Vengeance, Command, Righteousness (INTERFACE 15.7, 15.27). The first that
// stands and whose terms hold is the one due; casting it replaces the seal that was up
inline constexpr auto SealRows =
    spec::Rows(spec::Renewal("seal of wisdom", Subject::Self).When(spec::PowerBelow(30)),
               spec::Renewal("seal of wisdom", Subject::Self).When(spec::PowerBelow(70), spec::Has("seal of wisdom")),
               spec::Renewal("seal of corruption", Subject::Self), spec::Renewal("seal of vengeance", Subject::Self),
               spec::Renewal("seal of command", Subject::Self), spec::Renewal("seal of righteousness", Subject::Self));

// Protection's seal family: Wisdom as above, then its own order: Corruption, Vengeance, Righteousness
inline constexpr auto ProtSealRows =
    spec::Rows(spec::Renewal("seal of wisdom", Subject::Self).When(spec::PowerBelow(30)),
               spec::Renewal("seal of wisdom", Subject::Self).When(spec::PowerBelow(70), spec::Has("seal of wisdom")),
               spec::Renewal("seal of corruption", Subject::Self), spec::Renewal("seal of vengeance", Subject::Self),
               spec::Renewal("seal of righteousness", Subject::Self));

// Holy's seal family: Seal of Wisdom; the damage seals only while it is not learned (INTERFACE 15.25)
inline constexpr auto HolySealRows =
    spec::Rows(spec::Renewal("seal of wisdom", Subject::Self), spec::Renewal("seal of corruption", Subject::Self),
               spec::Renewal("seal of vengeance", Subject::Self), spec::Renewal("seal of command", Subject::Self),
               spec::Renewal("seal of righteousness", Subject::Self));

// The auras, one switch group of options (one on at a time, INTERFACE 15.7, 15.25): Devotion stands in for
// Retribution Aura and for Concentration Aura while that is not learned (KC.231). Crusader Aura is the non-combat
// rule's
inline constexpr auto AuraRows = spec::Rows(
    spec::Renewal("retribution aura", Subject::Self).Option("baoe"),
    spec::Renewal("devotion aura", Subject::Self).Option("baoe"),  // also under another's Retribution Aura
    spec::Renewal("devotion aura", Subject::Self).Option("barmor"),
    spec::Renewal("concentration aura", Subject::Self).Option("bcast"),
    spec::Renewal("devotion aura", Subject::Self).Requires(spec::NotKnows("concentration aura")).Option("bcast"),
    spec::Renewal("fire resistance aura", Subject::Self).Option("rfire"),
    spec::Renewal("frost resistance aura", Subject::Self).Option("rfrost"),
    spec::Renewal("shadow resistance aura", Subject::Self).Option("rshadow"));

// The mana line of the optional damage spells (KC.227): Exorcism and the single-target Consecration play while mana is
// at least 40 %; below it the pool stays for the Judgement, the seal and the bot's own heal. Retribution's Consecration
// emptied the pool (the heal refused for mana); Protection's, behind the 65 % line, did not play while its mana hung
// at 50-60 % in a long fight
inline constexpr spec::Term DamageManaLine = spec::PowerAtLeast(40);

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
    spec::Spender("consecration").When(spec::Trigger("healer should attack"), DamageManaLine).Option("healer dps");
inline constexpr spec::Row HealerDpsExorcism =
    spec::Spender("exorcism")
        .When(spec::Trigger("healer should attack"), DamageManaLine, spec::Trigger("mana to strike"))
        .Option("healer dps");

// Flight (awareness AS12b, AS.28): Hand of Freedom frees the bot itself from a root or slow (CF.192); Hammer of Justice
// on a chaser
inline constexpr auto FleeMoveRows =
    spec::Rows(spec::MoveTool("hand of freedom", spec::Purpose::Free)
                   .Frees(spec::MechanicMask(spec::Mechanic::Root, spec::Mechanic::Snare)));
inline constexpr auto FleeHinderRows =
    spec::Rows(spec::Control("hammer of justice on snare target").Instead("fleeing in reach"));
}  // namespace paladin

#endif
