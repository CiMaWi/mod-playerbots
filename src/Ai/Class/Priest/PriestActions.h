/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PRIESTACTIONS_H
#define PLAYERBOTS_PRIESTACTIONS_H

#include "GenericSpellActions.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "Ward.h"

class PlayerbotAI;

// disc
class CastPowerWordFortitudeAction : public GroupBuffSpellAction
{
public:
    CastPowerWordFortitudeAction(PlayerbotAI* botAI)
        : GroupBuffSpellAction(botAI, "power word: fortitude") {}
};

class CastPowerWordFortitudeOnPartyAction : public GroupBuffOnPartyAction
{
public:
    CastPowerWordFortitudeOnPartyAction(PlayerbotAI* botAI)
        : GroupBuffOnPartyAction(botAI, "power word: fortitude") {}
};
BUFF_ACTION(CastPowerWordShieldAction, "power word: shield");

BUFF_ACTION(CastInnerFireAction, "inner fire");
// On the group's healer in reach without one, else on the bot itself (class matchups VM6)
class CastFearWardAction : public CastBuffSpellAction
{
public:
    CastFearWardAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "fear ward") {}
    Unit* GetTarget() override;
};
CURE_ACTION(CastDispelMagicAction, "dispel magic");
CURE_PARTY_ACTION(CastDispelMagicOnPartyAction, "dispel magic", DISPEL_MAGIC);
SPELL_ACTION(CastDispelMagicOnTargetAction, "dispel magic");
CC_ACTION(CastShackleUndeadAction, "shackle undead");
SPELL_ACTION_U(CastManaBurnAction, "mana burn",
               AI_VALUE2(uint8, "mana", "self target") < 50 && AI_VALUE2(uint8, "mana", "current target") >= 20);
BUFF_ACTION(CastLevitateAction, "levitate");
class CastDivineSpiritAction : public GroupBuffSpellAction
{
public:
    CastDivineSpiritAction(PlayerbotAI* botAI)
        : GroupBuffSpellAction(botAI, "divine spirit") {}
};

class CastDivineSpiritOnPartyAction : public GroupBuffOnPartyAction
{
public:
    CastDivineSpiritOnPartyAction(PlayerbotAI* botAI)
        : GroupBuffOnPartyAction(botAI, "divine spirit") {}
};
// disc 2.4.3
SPELL_ACTION(CastMassDispelAction, "mass dispel");

// disc talents
BUFF_ACTION(CastPowerInfusionAction, "power infusion");
BUFF_PARTY_ACTION(CastPowerInfusionOnPartyAction, "power infusion");
BUFF_ACTION(CastInnerFocusAction, "inner focus");
// disc 2.4.3 talents
BUFF_ACTION(CastPainSuppressionAction, "pain suppression");
class CastPainSuppressionOnPartyAction : public CastProtectSpellAction, public PartyMemberActionNameSupport
{
public:
    CastPainSuppressionOnPartyAction(PlayerbotAI* botAI)
        : CastProtectSpellAction(botAI, "pain suppression"), PartyMemberActionNameSupport("pain suppression") {}

    std::string const& getName() override { return PartyMemberActionNameSupport::getName(); }
};

// holy
HEAL_ACTION(CastLesserHealAction, "lesser heal");
HEAL_ACTION(CastHealAction, "heal");
HEAL_ACTION(CastGreaterHealAction, "greater heal");
HEAL_ACTION(CastFlashHealAction, "flash heal");
HEAL_ACTION(CastRenewAction, "renew");
HEAL_PARTY_ACTION(CastLesserHealOnPartyAction, "lesser heal", 50.0f, HealingManaEfficiency::MEDIUM);
HEAL_PARTY_ACTION(CastHealOnPartyAction, "heal", 50.0f, HealingManaEfficiency::MEDIUM);
HEAL_PARTY_ACTION(CastGreaterHealOnPartyAction, "greater heal", 50.0f, HealingManaEfficiency::MEDIUM);
// KC.58 (upstream #3106's check): no shield for a member with Weakened Soul, which the core refuses; the next row
// heals that member
class CastPowerWordShieldOnPartyAction : public HealPartyMemberAction
{
public:
    CastPowerWordShieldOnPartyAction(PlayerbotAI* botAI)
        : HealPartyMemberAction(botAI, "power word: shield", 15.0f, HealingManaEfficiency::VERY_HIGH)
    {
    }

    bool isUseful() override;
};
HEAL_PARTY_ACTION(CastFlashHealOnPartyAction, "flash heal", 15.0f, HealingManaEfficiency::LOW);
HEAL_PARTY_ACTION(CastRenewOnPartyAction, "renew", 15.0f, HealingManaEfficiency::VERY_HIGH);
// HEAL_PARTY_ACTION(CastPrayerOfMendingAction, "prayer of mending", 10.0f, HealingManaEfficiency::HIGH);
class CastPrayerOfMendingAction : public HealPartyMemberAction
{
public:
    CastPrayerOfMendingAction(PlayerbotAI* botAI)
        : HealPartyMemberAction(botAI, "prayer of mending", 10.0f, HealingManaEfficiency::HIGH, false)
    {
    }
};

// KC13e-1: Binding Heal heals the bot and the pick, and the core refuses it on the caster (spell 32546 cannot target
// its caster); the next row heals the bot
class CastBindingHealAction : public HealPartyMemberAction
{
public:
    CastBindingHealAction(PlayerbotAI* botAI)
        : HealPartyMemberAction(botAI, "binding heal", 15.0f, HealingManaEfficiency::MEDIUM)
    {
    }

    bool isUseful() override;
};
HEAL_PARTY_ACTION(CastPrayerOfHealingAction, "prayer of healing", 15.0f, HealingManaEfficiency::MEDIUM);
// AOE_HEAL_ACTION(CastCircleOfHealingAction, "circle of healing", 15.0f, HealingManaEfficiency::HIGH);
class CastCircleOfHealingAction : public HealPartyMemberAction
{
public:
    CastCircleOfHealingAction(PlayerbotAI* botAI)
        : HealPartyMemberAction(botAI, "circle of healing", 15.0f, HealingManaEfficiency::HIGH)
    {
    }
};
AOE_HEAL_ACTION(CastLightwellAction, "lightwell", 15.0f, HealingManaEfficiency::MEDIUM);

SPELL_ACTION(CastSmiteAction, "smite");
SPELL_ACTION(CastHolyNovaAction, "holy nova");

RESS_ACTION(CastResurrectionAction, "resurrection");

CURE_ACTION(CastCureDiseaseAction, "cure disease");
CURE_PARTY_ACTION(CastCureDiseaseOnPartyAction, "cure disease", DISPEL_DISEASE);
CURE_ACTION(CastAbolishDiseaseAction, "abolish disease");
CURE_PARTY_ACTION(CastAbolishDiseaseOnPartyAction, "abolish disease", DISPEL_DISEASE);

// DEBUFF_CHECKISOWNER_ACTION(CastHolyFireAction, "holy fire");
class CastHolyFireAction : public CastDebuffSpellAction
{
public:
    CastHolyFireAction(PlayerbotAI* botAI) : CastDebuffSpellAction(botAI, "holy fire", true, 0.0f) {}
};

// shadow 2.4.3
// BUFF_ACTION(CastShadowfiendAction, "shadowfiend");
SPELL_ACTION(CastShadowWordDeathAction, "shadow word: death");

// shadow
DEBUFF_CHECKISOWNER_ACTION(CastShadowWordPainAction, "shadow word: pain");
DEBUFF_ENEMY_ACTION(CastShadowWordPainOnAttackerAction, "shadow word: pain");
SPELL_ACTION(CastMindBlastAction, "mind blast");
class CastPsychicScreamAction : public CastSpellAction
{
public:
    CastPsychicScreamAction(PlayerbotAI* botAI) : CastSpellAction(botAI, "psychic scream") {}
    bool isUseful() override;
};

DEBUFF_ACTION(CastMindSootheAction, "mind soothe");
class CastFadeAction : public CastBuffSpellAction
{
public:
    CastFadeAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "fade") {}
    bool isUseful() override;
};
class CastShadowProtectionAction : public GroupBuffSpellAction
{
public:
    CastShadowProtectionAction(PlayerbotAI* botAI)
        : GroupBuffSpellAction(botAI, "shadow protection") {}
};

class CastShadowProtectionOnPartyAction : public GroupBuffOnPartyAction
{
public:
    CastShadowProtectionOnPartyAction(PlayerbotAI* botAI)
        : GroupBuffOnPartyAction(botAI, "shadow protection") {}
};

// shadow talents
SPELL_ACTION(CastMindFlayAction, "mind flay");
BUFF_ACTION(CastVampiricEmbraceAction, "vampiric embrace");
BUFF_ACTION(CastShadowformAction, "shadowform");
SPELL_ACTION(CastSilenceAction, "silence");
ENEMY_HEALER_ACTION(CastSilenceOnEnemyHealerAction, "silence");
// shadow talents 2.4.3
DEBUFF_CHECKISOWNER_ACTION(CastVampiricTouchAction, "vampiric touch");
DEBUFF_ENEMY_ACTION(CastVampiricTouchOnAttackerAction, "vampiric touch");
// racials
DEBUFF_CHECKISOWNER_ACTION(CastDevouringPlagueAction, "devouring plague");
DEBUFF_ACTION(CastHexOfWeaknessAction, "hex of weakness");
BUFF_ACTION(CastShadowguardAction, "shadowguard");
// Against players a priest in Shadowform, which refuses the prayer, leaves the form for it (PvP survival VR18)
class CastDesperatePrayerAction : public CastHealingSpellAction
{
public:
    CastDesperatePrayerAction(PlayerbotAI* botAI) : CastHealingSpellAction(botAI, "desperate prayer") {}
    bool Execute(Event event) override;
};
SPELL_ACTION_U(CastStarshardsAction, "starshards",
               (AI_VALUE2(uint8, "mana", "self target") > 50 && AI_VALUE(Unit*, "current target") &&
                AI_VALUE2(float, "distance", "current target") > 15.0f));
BUFF_ACTION(CastFeedbackAction, "feedback");
SNARE_ACTION(CastChastiseAction, "chastise");

class CastRemoveShadowformAction : public Action
{
public:
    CastRemoveShadowformAction(PlayerbotAI* botAI) : Action(botAI, "remove shadowform") {}

    bool Execute(Event event) override;
    bool isUseful() override;
};

class PriestManaToolAction : public ManaToolAction
{
public:
    PriestManaToolAction(PlayerbotAI* botAI) : ManaToolAction(botAI, "dispersion") {}
    // Dispersion: 36 % of the maximum
    uint32 Gain() const override { return CalculatePct(bot->GetMaxPower(POWER_MANA), 36); }
};

class CastDispersionAction : public CastSpellAction
{
public:
    CastDispersionAction(PlayerbotAI* botAI) : CastSpellAction(botAI, "dispersion") {}

    virtual std::string const GetTargetName() { return "self target"; }
};

class CastPenanceOnPartyAction : public HealPartyMemberAction
{
public:
    CastPenanceOnPartyAction(PlayerbotAI* botAI)
        : HealPartyMemberAction(botAI, "penance", 25.0f, HealingManaEfficiency::HIGH)
    {
    }
};

// KC13e-1: the channel at a hostile target (the heal on a friend stays CastPenanceOnPartyAction)
SPELL_ACTION(CastPenanceAction, "penance");

// KC13e-1: the shield on the main tank, against players on the ward (VR15); Weakened Soul stops it, the core refuses it
class CastPowerWordShieldOnMainTankAction : public BuffOnWardAction
{
public:
    CastPowerWordShieldOnMainTankAction(PlayerbotAI* botAI) : BuffOnWardAction(botAI, "power word: shield", false) {}

    bool isUseful() override;
};

class CastHymnOfHopeAction : public CastSpellAction
{
public:
    CastHymnOfHopeAction(PlayerbotAI* botAI) : CastSpellAction(botAI, "hymn of hope") {}

    virtual std::string const GetTargetName() { return "self target"; }
};

class CastDivineHymnAction : public CastSpellAction
{
public:
    CastDivineHymnAction(PlayerbotAI* botAI) : CastSpellAction(botAI, "divine hymn") {}

    virtual std::string const GetTargetName() { return "self target"; }
};

class CastShadowfiendAction : public CastSpellAction
{
public:
    CastShadowfiendAction(PlayerbotAI* botAI) : CastSpellAction(botAI, "shadowfiend") {}

    virtual std::string const GetTargetName() { return "current target"; }
};

class CastPowerWordShieldOnNotFullAction : public HealPartyMemberAction
{
public:
    CastPowerWordShieldOnNotFullAction(PlayerbotAI* botAI)
        : HealPartyMemberAction(botAI, "power word: shield", 5.0f, HealingManaEfficiency::HIGH)
    {
    }

    bool isUseful() override;
    Unit* GetTarget() override;
};

class CastFearWardOnMainTankAction : public BuffOnMainTankAction
{
public:
    CastFearWardOnMainTankAction(PlayerbotAI* botAI) : BuffOnMainTankAction(botAI, "fear ward") {}
};

class CastMindSearAction : public CastSpellAction
{
public:
    CastMindSearAction(PlayerbotAI* botAI) : CastSpellAction(botAI, "mind sear") {}

    ActionThreatType getThreatType() override { return ActionThreatType::Aoe; }
};

class CastGuardianSpiritOnPartyAction : public HealPartyMemberAction
{
public:
    CastGuardianSpiritOnPartyAction(PlayerbotAI* botAI)
        : HealPartyMemberAction(botAI, "guardian spirit", 40.0f, HealingManaEfficiency::MEDIUM)
    {
    }

    // VR6: in fights with players one bot answers a mate's danger
    bool isUseful() override;
    bool Execute(Event event) override;
};

#endif
