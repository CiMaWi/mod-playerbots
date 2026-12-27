/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DRUIDTRIGGERS_H
#define PLAYERBOTS_DRUIDTRIGGERS_H

#include <set>

#include "CureTriggers.h"
#include "GenericTriggers.h"
#include "InnervateRules.h"
#include "PartyMemberValue.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "PvpTriggers.h"
#include "RtiTriggers.h"
#include "SharedDefines.h"
#include "Trigger.h"

inline constexpr uint32 SPELL_TREE_OF_LIFE = 33891;

class PlayerbotAI;

class MarkOfTheWildOnPartyTrigger : public BuffOnPartyTrigger
{
public:
    MarkOfTheWildOnPartyTrigger(PlayerbotAI* botAI)
        : BuffOnPartyTrigger(botAI, "mark of the wild", 8 * IN_MILLISECONDS) {}
};

class MarkOfTheWildTrigger : public BuffTrigger
{
public:
    MarkOfTheWildTrigger(PlayerbotAI* botAI) : BuffTrigger(botAI, "mark of the wild", 8 * IN_MILLISECONDS) {}

    bool IsActive() override;
};

class ThornsOnMainTankTrigger : public BuffOnMainTankTrigger
{
public:
    ThornsOnMainTankTrigger(PlayerbotAI* botAI) : BuffOnMainTankTrigger(botAI, "thorns", false, 4 * IN_MILLISECONDS) {}
};

class ThornsTrigger : public BuffTrigger
{
public:
    ThornsTrigger(PlayerbotAI* botAI) : BuffTrigger(botAI, "thorns", 4 * IN_MILLISECONDS) {}

    bool IsActive() override;
};

class NaturesSwiftnessActiveTrigger : public HasAuraTrigger
{
public:
    NaturesSwiftnessActiveTrigger(PlayerbotAI* botAI) : HasAuraTrigger(botAI, "nature's swiftness") {}
    bool IsActive() override { return botAI->HasAura("nature's swiftness", bot); }
};

class PartyMemberCurePoisonTrigger : public PartyMemberNeedCureTrigger
{
public:
    PartyMemberCurePoisonTrigger(PlayerbotAI* botAI) : PartyMemberNeedCureTrigger(botAI, "cure poison", DISPEL_POISON)
    {
    }
};

class TreeFormTrigger : public BuffTrigger
{
public:
    TreeFormTrigger(PlayerbotAI* botAI) : BuffTrigger(botAI, "tree of life") {}

    bool IsActive() override;
};

class AquaticFormTrigger : public Trigger
{
public:
    AquaticFormTrigger(PlayerbotAI* botAI) : Trigger(botAI, "aquatic form") {}

    bool IsActive() override;
};

class DruidPartyMemberRemoveCurseTrigger : public PartyMemberNeedCureTrigger
{
public:
    DruidPartyMemberRemoveCurseTrigger(PlayerbotAI* botAI)
        : PartyMemberNeedCureTrigger(botAI, "druid remove curse", DISPEL_CURSE)
    {
    }
};

class StarfallTrigger : public SpellNoCooldownTrigger
{
public:
    StarfallTrigger(PlayerbotAI* botAI) : SpellNoCooldownTrigger(botAI, "starfall") {}
};

class LacerateTrigger : public DebuffTrigger
{
public:
    LacerateTrigger(PlayerbotAI* botAI) : DebuffTrigger(botAI, "lacerate") {}

    bool IsActive() override
    {
        if (!bot->IsInCombat() || !botAI->HasAnyAuraOf(bot, "bear form", "dire bear form", nullptr))
            return false;

        Unit* target = GetTarget();
        if (!target || !target->IsAlive() || !target->IsInWorld())
            return false;

        Aura* lacerate = botAI->GetAura("lacerate", target, false, false);
        if (!lacerate)
            return true;

        if (lacerate->GetStackAmount() < 5)
            return true;

        return lacerate->GetDuration() <= 6000;
    }
};

class FerociousBiteTimeTrigger : public Trigger
{
public:
    FerociousBiteTimeTrigger(PlayerbotAI* botAI) : Trigger(botAI, "ferocious bite time") {}
    bool IsActive() override
    {
        Unit* target = AI_VALUE(Unit*, "current target");
        if (!target)
            return false;

        uint8 cp = AI_VALUE2(uint8, "combo", "current target");
        if (cp < 5)
            return false;

        Aura* roar = botAI->GetAura("savage roar", bot);
        bool roarCheck = !roar || roar->GetDuration() > 10000;
        if (!roarCheck)
            return false;

        Aura* rip = botAI->GetAura("rip", target, true);
        bool ripCheck = !rip || rip->GetDuration() > 10000;
        if (!ripCheck)
            return false;

        return true;
    }
};

// KC.220: no healer dps for a grouped druid that knows Tree of Life (the name is the old one)
class HealerShouldAttackAndNotBlanketingTrigger : public HealerShouldAttackTrigger
{
public:
    HealerShouldAttackAndNotBlanketingTrigger(PlayerbotAI* botAI) : HealerShouldAttackTrigger(botAI) {}

    std::string const& getName() override
    {
        static std::string const value("healer should attack and not blanketing");
        return value;
    }
    bool IsActive() override;
};

// The healers of the group other than the bot, as InnervateRules reads them; `players` gets them in the same order. In
// reach: with a spell range only those within it and in sight, without one (0) every member on the map
std::vector<InnervateRules::Healer> InnervateHealers(PlayerbotAI* botAI, std::vector<Player*>& players,
                                                     float spellRange = 0.0f);

// KE5a: who the druid's Innervate goes to (InnervateRules::Receiver), nobody without the spell
class InnervateTargetValue : public PartyMemberValue
{
public:
    InnervateTargetValue(PlayerbotAI* botAI) : PartyMemberValue(botAI, "innervate target") {}

protected:
    Unit* Calculate() override;
};

class InnervateDueTrigger : public Trigger
{
public:
    InnervateDueTrigger(PlayerbotAI* botAI) : Trigger(botAI, "innervate due") {}

    std::string const GetTargetName() override { return "innervate target"; }
    bool IsActive() override { return GetTarget() != nullptr; }
};

// KC.225, Balance's Eclipse cycle by the last Eclipse seen: a Wrath crit procs Eclipse (Lunar), a Starfire crit Eclipse
// (Solar), each with its own 30 s cooldown (the core's spell_dru_eclipse). Wrath's turn runs until a Lunar has come,
// Starfire's after it until a Solar; every check records the Eclipse on the bot ("last eclipse"), so the Proc rows that
// read the auras record it too. A bot without the talent has no Wrath turn: Starfire stays its neutral cast
class EclipseTurnTrigger : public Trigger
{
public:
    EclipseTurnTrigger(PlayerbotAI* botAI, std::string const& name, bool starfireTurn)
        : Trigger(botAI, name), starfireTurn(starfireTurn)
    {
    }

    bool IsActive() override;

private:
    bool const starfireTurn;
};

// A cat's prowl before an arena's gates open
class CatGatesOpenSoonTrigger : public GatesOpenSoonTrigger
{
public:
    CatGatesOpenSoonTrigger(PlayerbotAI* botAI) : GatesOpenSoonTrigger(botAI, "cat gates open soon") {}
    bool IsActive() override;
};

#endif
