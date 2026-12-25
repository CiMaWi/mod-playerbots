/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DruidActions.h"
#include "DruidTriggers.h"
#include "AoeValues.h"
#include "DruidShapeshiftActions.h"
#include "Event.h"
#include "Playerbots.h"
#include "ServerFacade.h"
#include "TargetValue.h"
#include "ReachRule.h"
#include "WorldLog.h"

namespace
{
    bool PrepareThornsTarget(PlayerbotAI* botAI, Unit* target)
    {
        if (!target)
            return false;

        Aura* existingThorns = botAI->GetAura("thorns", target, true);
        if (!existingThorns)
            return true;

        target->RemoveOwnedAura(existingThorns, AURA_REMOVE_BY_CANCEL);
        return true;
    }
}

std::vector<NextAction> CastAbolishPoisonAction::getAlternatives()
{
    return NextAction::merge({ NextAction("cure poison") },
                             CastSpellAction::getPrerequisites());
}

std::vector<NextAction> CastAbolishPoisonOnPartyAction::getAlternatives()
{
    return NextAction::merge({ NextAction("cure poison on party") },
                             CastSpellAction::getPrerequisites());
}

bool CastLifebloomOnMainTankAction::isUseful()
{
    Unit* target = GetTarget();
    if (!target || !target->IsAlive() || !CastSpellAction::isUseful())
        return false;

    Aura* lifebloom = botAI->GetAura("lifebloom", target, true, true);
    return !lifebloom || lifebloom->GetStackAmount() < 3 || lifebloom->GetDuration() < 2000;
}

bool CastThornsAction::Execute(Event event)
{
    return PrepareThornsTarget(botAI, GetTarget()) && CastBuffSpellAction::Execute(event);
}

bool CastThornsOnPartyAction::Execute(Event event)
{
    return PrepareThornsTarget(botAI, GetTarget()) && BuffOnPartyAction::Execute(event);
}

bool CastThornsOnMainTankAction::Execute(Event event)
{
    return PrepareThornsTarget(botAI, GetTarget()) && BuffOnMainTankAction::Execute(event);
}

// Tree of Life refuses Moonfire, Wrath and Starfire: the healer dps rows step out of it (INTERFACE 15.4)
std::vector<NextAction> CastWrathAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell, GetTarget()), CastSpellAction::getPrerequisites());
}

std::vector<NextAction> CastStarfireAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell, GetTarget()), CastSpellAction::getPrerequisites());
}

std::vector<NextAction> CastMoonfireAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell, GetTarget()), CastDebuffSpellAction::getPrerequisites());
}

std::vector<NextAction> CastEntanglingRootsCcAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell, GetTarget()),
                             CastCrowdControlSpellAction::getPrerequisites());
}

std::vector<NextAction> CastHibernateCcAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell, GetTarget()),
                             CastCrowdControlSpellAction::getPrerequisites());
}

std::vector<NextAction> CastCycloneCcAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell, GetTarget()),
                             CastCrowdControlSpellAction::getPrerequisites());
}

// The self heals and the cures step out of the bot's form as the party heals do, once the mana covers the spell and
// the form's return (KC.219)
bool CastRejuvenationAction::isUseful()
{
    return CastHealingSpellAction::isUseful() && druid::CoversFormReturn(botAI, spell);
}

std::vector<NextAction> CastRejuvenationAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell, GetTarget()),
                             CastHealingSpellAction::getPrerequisites());
}

bool CastRegrowthAction::isUseful()
{
    return CastHealingSpellAction::isUseful() && druid::CoversFormReturn(botAI, spell);
}

std::vector<NextAction> CastRegrowthAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell, GetTarget()),
                             CastHealingSpellAction::getPrerequisites());
}

bool CastHealingTouchAction::isUseful()
{
    return CastHealingSpellAction::isUseful() && druid::CoversFormReturn(botAI, spell);
}

std::vector<NextAction> CastHealingTouchAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell, GetTarget()),
                             CastHealingSpellAction::getPrerequisites());
}

bool CastCurePoisonOnPartyAction::isUseful()
{
    return CurePartyMemberAction::isUseful() && druid::CoversFormReturn(botAI, spell);
}

bool CastAbolishPoisonOnPartyAction::isUseful()
{
    return CurePartyMemberAction::isUseful() && druid::CoversFormReturn(botAI, spell);
}

bool CastDruidRemoveCurseOnPartyAction::isUseful()
{
    return CurePartyMemberAction::isUseful() && druid::CoversFormReturn(botAI, spell);
}

std::vector<NextAction> CastCurePoisonOnPartyAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell, GetTarget()), CurePartyMemberAction::getPrerequisites());
}

std::vector<NextAction> CastAbolishPoisonOnPartyAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell, GetTarget()), CurePartyMemberAction::getPrerequisites());
}

std::vector<NextAction> CastDruidRemoveCurseOnPartyAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell, GetTarget()), CurePartyMemberAction::getPrerequisites());
}

bool CastTyphoonAction::isUseful()
{
    if (!CastKnockbackSpellAction::isUseful())
        return false;

    bool facingTarget = AI_VALUE2(bool, "facing", "current target");
    bool targetClose  = ServerFacade::instance().IsDistanceLessOrEqualThan(
        AI_VALUE2(float, "distance", GetTargetName()), 15.f);
    return facingTarget && targetClose;
}

bool CastStarfallAction::isUseful()
{
    if (!CastSpellAction::isUseful())
        return false;

    // Suppress if any unengaged hostile unit is within 40 yards — Starfall's 36-yard radius would pull them.
    Unit* currentTarget = AI_VALUE(Unit*, "current target");
    GuidVector const& nearbyNpcs = AI_VALUE(GuidVector, "possible targets");
    for (ObjectGuid const& guid : nearbyNpcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        // Standard null/world-state guard before touching the unit.
        if (!unit || !unit->IsAlive() || !unit->IsInWorld())
            continue;
        // Already our target — its in-combat flag covers it.
        if (unit == currentTarget)
            continue;
        // Safety net for any hostile-faction trigger creature that carries NON_ATTACKABLE flags.
        if (!bot->IsValidAttackTarget(unit))
            continue;
        // Outside Starfall's actual radius; no pull risk.
        if (ServerFacade::instance().GetDistance2d(bot, unit) > 40.0f)
            continue;
        // Unengaged mob within range — casting would pull it.
        if (!unit->IsInCombat())
            return false;
    }

    return true;
}

std::vector<NextAction> CastReviveAction::getPrerequisites()
{
    return NextAction::merge({ NextAction("caster form") },
                             ResurrectPartyMemberAction::getPrerequisites());
}

std::vector<NextAction> CastRebirthAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell, GetTarget()),
                             ResurrectPartyMemberAction::getPrerequisites());
}

bool CastRebirthAction::isUseful()
{
    return CastSpellAction::isUseful() &&
           AI_VALUE2(float, "distance", GetTargetName()) <= sPlayerbotAIConfig.SpellDistance;
}

// Dungeons WJ20a: the `rebirth` row names the raised one's role (nights: rebirth_by_role)
bool CastRebirthAction::Execute(Event event)
{
    Unit* const target = GetTarget();
    Player* const dead = target ? target->ToPlayer() : nullptr;
    if (!ResurrectPartyMemberAction::Execute(event))
        return false;

    if (dead)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Death, "rebirth",
                           PlayerbotAI::IsTank(dead)   ? "tank"
                           : PlayerbotAI::IsHeal(dead) ? "healer"
                                                       : "damage",
                           bot->IsInCombat() ? 1.0f : 0.0f);
    return true;
}

namespace
{
// Its own check: CanCastSpell refuses a cat or bear the spell its prerequisite or Execute leaves the form for
bool InnervateReady(PlayerbotAI* botAI, Unit* target)
{
    if (!target || !target->IsInWorld() || botAI->HasAura("innervate", target))
        return false;

    uint32 const spellId = botAI->GetAiObjectContext()->GetValue<uint32>("spell id", "innervate")->Get();
    return spellId && !botAI->GetBot()->GetSpellHistory()->HasCooldown(spellId);
}
}  // namespace

bool CastInnervateAction::isPossible() { return InnervateReady(botAI, GetTarget()); }

std::vector<NextAction> CastInnervateAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell, GetTarget()), CastSpellAction::getPrerequisites());
}

bool DruidManaToolAction::isPossible() { return InnervateReady(botAI, bot); }

bool DruidManaToolAction::HealerFirst()
{
    std::vector<Player*> healers;
    return InnervateRules::HealerLower(InnervateHealers(botAI, healers), bot->GetPowerPct(POWER_MANA),
                                       static_cast<float>(sPlayerbotAIConfig.MediumMana));
}

bool DruidManaToolAction::Execute(Event event)
{
    if (!druid::LeaveFormFor(botAI, spell, bot).empty())
        bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
    return CastSpellAction::Execute(event);
}

std::vector<NextAction> CastRejuvenationOnPartyAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell, GetTarget()), HealPartyMemberAction::getPrerequisites());
}

std::vector<NextAction> CastRegrowthOnPartyAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell, GetTarget()), HealPartyMemberAction::getPrerequisites());
}

std::vector<NextAction> CastHealingTouchOnPartyAction::getPrerequisites()
{
    return NextAction::merge(druid::LeaveFormFor(botAI, spell, GetTarget()), HealPartyMemberAction::getPrerequisites());
}

Unit* CastRejuvenationOnNotFullAction::GetTarget()
{
    MinValueCalculator calc(100);
    for (Player* player : ReachRule::MembersInReach(bot))
    {
        if (!player)
            continue;
        if (player->isDead() || player->IsFullHealth())
        {
            continue;
        }
        if (player->GetDistance2d(bot) > sPlayerbotAIConfig.SpellDistance)
        {
            continue;
        }
        if (botAI->HasAura("rejuvenation", player))
        {
            continue;
        }
        calc.probe(player->GetHealthPct(), player);
    }
    return (Unit*)calc.param;
}

bool CastRejuvenationOnNotFullAction::isUseful()
{
    return GetTarget();
}

// KC.221: the patient where it carries the bot's Rejuvenation or Regrowth, else the member in reach at Low health or
// below that carries one and has the least health; none makes the cast impossible
Unit* CastPartySwiftmendAction::GetTarget()
{
    auto const carriesOwnHot = [this](Unit* unit)
    { return botAI->GetAura("rejuvenation", unit, true) || botAI->GetAura("regrowth", unit, true); };

    Unit* const patient = HealPartyMemberAction::GetTarget();
    if (patient && patient->IsAlive() && carriesOwnHot(patient))
        return patient;

    Player* best = nullptr;
    for (Player* member : ReachRule::MembersInReach(bot))
    {
        if (!member || member == patient || !member->IsAlive() ||
            member->GetHealthPct() > sPlayerbotAIConfig.LowHealth ||
            bot->GetDistance(member) > sPlayerbotAIConfig.SpellDistance || !carriesOwnHot(member))
            continue;
        if (!best || member->GetHealthPct() < best->GetHealthPct())
            best = member;
    }
    return best;
}

// --- Blanket HoT actions ---

ObjectGuid BlanketHotTargetValue::Calculate()
{
    Group* group = bot->GetGroup();
    if (!group)
        return ObjectGuid::Empty;

    auto eligible = [&](Player* member) -> bool
    {
        return member && member->IsAlive() &&
               !member->IsGameMaster() &&
               bot->GetDistance2d(member) <= sPlayerbotAIConfig.SpellDistance &&
               !botAI->HasAura(qualifier, member, false, true) &&
               bot->IsWithinLOSInMap(member);
    };

    Player* firstMelee  = nullptr;
    Player* firstRanged = nullptr;

    for (Player* member : ReachRule::MembersInReach(bot))
    {
        if (!eligible(member))
            continue;

        if (PlayerbotAI::IsTank(member))
            return member->GetGUID();
        else if (!firstMelee && PlayerbotAI::IsMelee(member) && !PlayerbotAI::IsTank(member))
            firstMelee = member;
        else if (!firstRanged && PlayerbotAI::IsRanged(member))
            firstRanged = member;

        if (firstMelee && firstRanged)
            break;
    }

    if (firstMelee)
        return firstMelee->GetGUID();

    if (firstRanged)
        return firstRanged->GetGUID();

    return ObjectGuid::Empty;
}

Unit* CastBlanketHotAction::GetTarget() { return botAI->GetUnit(AI_VALUE2(ObjectGuid, "blanket hot target", spell)); }

bool CastBlanketHotAction::isUseful() { return GetTarget() != nullptr; }
