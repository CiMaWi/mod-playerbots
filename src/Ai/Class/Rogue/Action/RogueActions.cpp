/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RogueActions.h"

#include "Event.h"
#include "ObjectGuid.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "RogueFinishingActions.h"

namespace
{
constexpr uint32 BG_WS_SPELL_WARSONG_FLAG = 23333;
constexpr uint32 BG_WS_SPELL_SILVERWING_FLAG = 23335;
constexpr uint32 BG_EY_NETHERSTORM_FLAG_SPELL = 34976;
}  // namespace

bool CastStealthAction::isUseful()
{
    // In an arena the enemies are always near enough to come upon (VM11)
    if (bot->InArena())
        return true;
    Unit* target = AI_VALUE(Unit*, "current target");
    if (target && bot->GetDistance(target) >= sPlayerbotAIConfig.SpellDistance)
        return false;
    return true;
}

bool CastStealthAction::isPossible()
{
    // do not use with WSG flag or EYE flag
    return !bot->HasAura(BG_WS_SPELL_WARSONG_FLAG) && !bot->HasAura(BG_WS_SPELL_SILVERWING_FLAG) &&
           !bot->HasAura(BG_EY_NETHERSTORM_FLAG_SPELL);
}

bool UnstealthAction::Execute(Event /*event*/)
{
    if (bot->InArena())
        return false;
    // Nothing to end: no turn taken from the bot's work (questing WQ55)
    if (!botAI->HasAura("stealth", bot))
        return false;

    botAI->RemoveAura("stealth");

    return true;
}

bool CastFeintAction::isUseful()
{
    Unit* const target = AI_VALUE(Unit*, "current target");
    return CastMeleeSpellAction::isUseful() && !(target && target->IsPlayer());  // players have no threat
}

bool CastVanishAction::isUseful()
{
    // do not use with WSG flag or EYE flag
    return !bot->HasAura(BG_WS_SPELL_WARSONG_FLAG) && !bot->HasAura(BG_WS_SPELL_SILVERWING_FLAG) &&
           !bot->HasAura(BG_EY_NETHERSTORM_FLAG_SPELL);
}

// Envenom only while the bot's own Deadly Poison is on the target, read as the core reads it for Envenom's damage
// (SpellEffects.cpp, any rank; KC.205, B-D094): no talent gate. The energy is the cast gate's (CF9)
bool CastEnvenomAction::isUseful()
{
    Unit* const target = GetTarget();
    return target &&
           target->GetAuraEffect(SPELL_AURA_PERIODIC_DAMAGE, SPELLFAMILY_ROGUE, 0x00010000, 0, 0, bot->GetGUID()) &&
           CastMeleeSpellAction::isUseful();
}

// Hunger for Blood needs a bleeding target (KC.205; the port of upstream #3082): the Rupture of `rupture for hunger`
// supplies the bleed
bool CastHungerForBloodAction::isUseful()
{
    Unit* const target = GetTarget();
    return target && target->HasAuraState(AURA_STATE_BLEEDING) && CastBuffSpellAction::isUseful();
}

// KC16f review: the base's relieve pick has no health term (no relieve tool breaks by damage), so a stun is due on
// every attacker of a non-tank; Kidney Shot spends combo points, which a healthy victim needs for the finishers
bool CastKidneyShotReliefAction::isUseful()
{
    Unit* const target = GetTarget();
    Unit* const victim = target ? target->GetVictim() : nullptr;
    return victim && victim->GetHealthPct() < static_cast<float>(sPlayerbotAIConfig.MediumHealth) &&
           CastRelieveSpellAction::isUseful();
}

bool CastTricksOfTheTradeOnMainTankAction::isUseful()
{
    return CastSpellAction::isUseful() && AI_VALUE2(float, "distance", GetTargetName()) < 20.0f;
}

bool CastDismantleAction::isUseful()
{
    Unit* const target = GetTarget();
    if (!target || target->HasUnitFlag(UNIT_FLAG_DISARMED))
        return false;
    bool const armed = target->IsPlayer() ? target->ToPlayer()->GetWeaponForAttack(BASE_ATTACK, true) != nullptr
                                          : target->GetUInt32Value(UNIT_VIRTUAL_ITEM_SLOT_ID + BASE_ATTACK) != 0;
    return armed && CastSpellAction::isUseful();
}

Unit* TricksDpsTargetValue::Calculate()
{
    Group* const group = bot->GetGroup();
    if (!group)
        return nullptr;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* const member = ref->GetSource();
        if (!member || member == bot || !member->IsAlive() || !member->IsInWorld() ||
            member->GetMapId() != bot->GetMapId() || !PlayerbotAI::IsDps(member) || bot->GetDistance(member) >= 20.0f ||
            !bot->IsWithinLOSInMap(member))
            continue;
        return member;
    }
    return nullptr;
}

Value<Unit*>* CastTricksOfTheTradeOnDpsAction::GetTargetValue()
{
    return context->GetValue<Unit*>("tricks dps target");
}

bool CastTricksOfTheTradeOnDpsAction::isUseful() { return GetTarget() && CastBuffSpellAction::isUseful(); }

bool CastPremeditationAction::isUseful() { return bot->GetComboPoints() == 0 && CastSpellAction::isUseful(); }

bool CastPreparationAction::isUseful()
{
    // Evasion (5277, 26669) and Vanish (1856, 1857, 26889) by rank: the cooldown sits on the rank that was cast
    for (uint32 const spellId : {5277u, 26669u, 1856u, 1857u, 26889u})
        if (bot->GetSpellHistory()->HasCooldown(spellId))
            return CastBuffSpellAction::isUseful();
    return false;
}
