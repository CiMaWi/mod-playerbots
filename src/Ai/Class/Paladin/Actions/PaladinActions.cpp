/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PaladinActions.h"
#include "AiFactory.h"
#include "Event.h"
#include "Live.h"
#include "PaladinHelper.h"
#include "Pet.h"
#include "Playerbots.h"
#include "SharedDefines.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "SurvivalPick.h"
#include <algorithm>

CastHolyShieldAction::CastHolyShieldAction(PlayerbotAI* botAI)
    : CastBuffSpellAction(botAI, "holy shield", false, ai::paladin::HOLY_SHIELD_REFRESH_MS)
{
}

bool CastSealSpellAction::isUseful()
{
    return AI_VALUE2(bool, "combat", "self target");
}

Value<Unit*>* CastTurnUndeadAction::GetTargetValue()
{
    return context->GetValue<Unit*>("cc target", getName());
}

bool CastLayOnHandsAction::isUseful()
{
    return !ai::paladin::OwnLayOnHandsRefused(bot) && CastHealingSpellAction::isUseful();
}

bool CastDivineProtectionAction::isUseful()
{
    return !ai::paladin::ShieldRefused(bot) && CastBuffSpellAction::isUseful();
}

bool CastDivineShieldAction::isUseful() { return !ai::paladin::ShieldRefused(bot) && CastBuffSpellAction::isUseful(); }

bool CastHandOfSacrificeOnPartyAction::isUseful()
{
    Unit* target = GetTarget();
    return target && target != bot && bot->GetHealthPct() >= sPlayerbotAIConfig.LowHealth &&
           !ai::paladin::HasAnyPaladinHandFromCaster(target, bot) && HealPartyMemberAction::isUseful();
}

// The row counts any enemies in the area; the spell damages and stuns undead and demons only (its creature types)
bool CastHolyWrathAction::isUseful()
{
    if (!CastSpellAction::isUseful())
        return false;

    SpellInfo const* const info = sSpellMgr->GetSpellInfo(AI_VALUE2(uint32, "spell id", spell));
    if (!info)
        return false;

    GuidVector const attackers = AI_VALUE(GuidVector, "attackers");
    return std::any_of(attackers.begin(), attackers.end(),
                       [&](ObjectGuid const guid)
                       {
                           Unit* const unit = botAI->GetUnit(guid);
                           return unit && unit->IsAlive() && info->CheckTargetCreatureType(unit) &&
                                  bot->IsWithinDistInMap(unit, ai::paladin::HOLY_WRATH_RADIUS);
                       });
}

Value<Unit*>* CastHandOfFreedomOnPartyAction::GetTargetValue()
{
    return context->GetValue<Unit*>("party member snared target");
}

bool CastHandOfFreedomOnPartyAction::isUseful()
{
    Unit* target = GetTarget();
    if (!target)
        return false;

    return CastBuffSpellAction::isUseful() &&
           !ai::paladin::HasAnyPaladinHandFromCaster(target, bot);
}

Unit* CastRighteousDefenseAction::GetTarget()
{
    Unit* current_target = AI_VALUE(Unit*, "current target");
    if (!current_target)
        return nullptr;

    return current_target->GetVictim();
}

bool CastDivineSacrificeAction::isUseful()
{
    return GetTarget() && (GetTarget() != nullptr) && CastSpellAction::isUseful() &&
           !botAI->HasAura("divine guardian", GetTarget(), false, false, -1, true);
}

bool CastCancelDivineSacrificeAction::Execute(Event /*event*/)
{
    botAI->RemoveAura("divine sacrifice");
    return true;
}

bool CastCancelDivineSacrificeAction::isUseful()
{
    return botAI->HasAura("divine sacrifice", GetTarget(), false, true, -1, true);
}

// For 30 s after Avenging Wrath the core refuses Divine Shield, Divine Protection and Hand of Protection: against
// players it waits while Divine Shield is ready and enemies aim at the bot or have hurt it (PvP survival VR18)
bool CastAvengingWrathAction::isUseful()
{
    constexpr float HEALTHY = 80.0f;
    if (Live::FightsPlayers(bot) && (Survival::PlayersOn(bot) || bot->GetHealthPct() < HEALTHY) &&
        Survival::Ready(bot, AI_VALUE2(uint32, "spell id", "divine shield")) && !botAI->HasAura("forbearance", bot))
        return false;
    return CastBuffSpellAction::isUseful();
}
