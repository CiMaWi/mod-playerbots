/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PriestActions.h"

#include "EnemyPicture.h"
#include "Event.h"
#include "GroupIntentsBot.h"
#include "Live.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "SurvivalPick.h"

bool CastRemoveShadowformAction::Execute(Event /*event*/)
{
    botAI->RemoveAura("shadowform");
    return true;
}

bool CastDesperatePrayerAction::Execute(Event event)
{
    if (Live::FightsPlayers(bot) && botAI->HasAura("shadowform", bot))
    {
        // The form comes back at the cost of a global cooldown: leave it only for a prayer that starts now
        SpellInfo const* const info = sSpellMgr->GetSpellInfo(AI_VALUE2(uint32, "spell id", getSpell()));
        if (!info || bot->GetSpellHistory()->HasGlobalCooldown(info) || bot->HasUnitState(UNIT_STATE_CONTROLLED) ||
            bot->HasAuraType(SPELL_AURA_MOD_SILENCE) || bot->HasAuraType(SPELL_AURA_MOD_PACIFY_SILENCE))
            return false;
        botAI->RemoveAura("shadowform");
    }
    return CastHealingSpellAction::Execute(event);
}

bool CastFadeAction::isUseful()
{
    Unit* target = AI_VALUE(Unit*, "current target");
    return bot->GetGroup() && !(target && target->IsPlayer());  // players have no threat
}

// Against players: attackers at range count for its rows, and it would reach none of them
bool CastPsychicScreamAction::isUseful()
{
    return CastSpellAction::isUseful() && EnemyPicture::FearReaches(botAI, AI_VALUE2(uint32, "spell id", getSpell()));
}

bool CastRemoveShadowformAction::isUseful() { return botAI->HasAura("shadowform", AI_VALUE(Unit*, "self target")); }

bool CastBindingHealAction::isUseful()
{
    Unit* const target = GetTarget();
    return target && target != bot && HealPartyMemberAction::isUseful();
}

bool CastPowerWordShieldOnMainTankAction::isUseful()
{
    Unit* const target = GetTarget();
    return target && !botAI->HasAura("weakened soul", target) && BuffOnWardAction::isUseful();
}

bool CastPowerWordShieldOnPartyAction::isUseful()
{
    Unit* const target = GetTarget();
    return target && !botAI->HasAura("weakened soul", target) && HealPartyMemberAction::isUseful();
}

Unit* CastPowerWordShieldOnNotFullAction::GetTarget()
{
    MinValueCalculator calc(100);
    for (Player* player : ReachRule::MembersInReach(bot))
    {
        if (!player || player->isDead() || player->IsFullHealth())
            continue;

        if (player->GetDistance2d(bot) > sPlayerbotAIConfig.SpellDistance)
            continue;

        if (botAI->HasAnyAuraOf(player, "weakened soul", "power word: shield", nullptr))
            continue;

        calc.probe(player->GetHealthPct(), player);
    }

    return static_cast<Unit*>(calc.param);
}

bool CastPowerWordShieldOnNotFullAction::isUseful() { return GetTarget(); }

bool CastGuardianSpiritOnPartyAction::isUseful()
{
    Unit* const target = GetTarget();
    if (target && Live::FightsPlayers(target) && GroupIntents::ProtectedByMate(botAI, target))
        return false;
    return HealPartyMemberAction::isUseful();
}

bool CastGuardianSpiritOnPartyAction::Execute(Event event)
{
    Unit* const target = GetTarget();
    if (!HealPartyMemberAction::Execute(event))
        return false;
    Survival::NoteProtects(botAI, target, getName(), spell);
    return true;
}

Unit* CastFearWardAction::GetTarget()
{
    Group* const group = PlayerbotAI::IsHeal(bot) ? nullptr : bot->GetGroup();
    if (group)
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* const mate = ref->GetSource();
            if (mate && mate != bot && ReachRule::InReach(bot, mate) && mate->IsInMap(bot) && mate->IsAlive() &&
                PlayerbotAI::IsHeal(mate) && bot->IsWithinDistInMap(mate, sPlayerbotAIConfig.SpellDistance) &&
                !botAI->HasAura(spell, mate))
                return mate;
        }
    return bot;
}
