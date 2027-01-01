/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GenericSpellActions.h"

#include <ctime>
#include <unordered_set>

#include "AreaRules.h"
#include "Awareness.h"
#include "Chat.h"
#include "DispelFacts.h"
#include "EstimatedLifetimeValue.h"
#include "Event.h"
#include "FoodActions.h"
#include "GenericBuffUtils.h"
#include "Group.h"
#include "ItemTemplate.h"
#include "ItemUsable.h"
#include "ObjectDefines.h"
#include "Opcodes.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ServerFacade.h"
#include "SpellMgr.h"
#include "Steering.h"
#include "SurvivalPick.h"
#include "TacticHooks.h"
#include "Timer.h"
#include "WorldPacket.h"

using ai::buff::BuffBelowRefreshTarget;
using ai::buff::MakeAuraQualifierForBuff;

CastSpellAction::CastSpellAction(PlayerbotAI* botAI, std::string const spell)
    : Action(botAI, spell), spell(spell), range(botAI->GetRange("spell")) {}

bool CastSpellAction::Execute(Event /*event*/) { return botAI->CastSpell(spell, GetTarget()); }

bool CastKnockbackSpellAction::IsBlocked(Player* bot, uint32 noKnockbackGlyph)
{
    return bot->GetMap()->IsDungeon() && !bot->HasAura(noKnockbackGlyph);
}

bool CastKnockbackSpellAction::isUseful()
{
    return !IsBlocked(bot, _noKnockbackGlyph) && CastSpellAction::isUseful();
}

bool CastSpellAction::isUseful()
{
    if (botAI->IsInVehicle() && !botAI->IsInVehicle(false, false, true))
        return false;

    if (spell == "mount" && !bot->IsMounted() && !bot->IsInCombat())
        return true;

    if (spell == "mount" && bot->IsInCombat())
    {
        bot->Dismount();
        return false;
    }

    Unit* spellTarget = GetTarget();
    if (!spellTarget || !spellTarget->IsInWorld() || spellTarget->GetMapId() != bot->GetMapId())
        return false;

    // PT8: a meal-seated bot's cast that can wait is not useful, so the engine goes on to the rest, which keeps it
    // seated (PlayerbotAI::CastSpell refuses the same for the actions that do not ask this)
    if (bot->IsSitState())
    {
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(AI_VALUE2(uint32, "spell id", spell));
        if (RestToFullAction::CastKeepsMeal(bot, spellInfo, spellTarget))
            return false;
    }

    // float combatReach = bot->GetCombatReach() + target->GetCombatReach();
    // if (!PlayerbotAI::IsRanged(bot))
    //     combatReach += 4.0f / 3.0f;

    return AI_VALUE2(bool, "spell cast useful", spell);
           // && ServerFacade::instance().GetDistance2d(bot, target) <= (range + combatReach);
}

bool CastSpellAction::AutoRepeatsAt(Player* bot, Unit* target)
{
    Spell* const autoRepeat = bot->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL);
    return target && autoRepeat && autoRepeat->m_targets.GetUnitTargetGUID() == target->GetGUID();
}

bool ManaToolAction::Runs() { return Holds() && botAI->HasAura(spell, bot); }

bool ManaToolAction::Ready()
{
    uint32 const spellId = AI_VALUE2(uint32, "spell id", spell);
    return spellId && !bot->GetSpellHistory()->HasCooldown(spellId);
}

bool CastSpellAction::isPossible()
{
    if (botAI->IsInVehicle() && !botAI->IsInVehicle(false, false, true))
    {
        if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && botAI->HasGameClientMaster()))
            LOG_DEBUG("playerbots", "Can cast spell failed. Vehicle. - bot name: {}", bot->GetName());

        return false;
    }

    if (spell == "mount" && !bot->IsMounted() && !bot->IsInCombat())
        return true;

    if (spell == "mount" && bot->IsInCombat())
    {
        if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && botAI->HasGameClientMaster()))
            LOG_DEBUG("playerbots", "Can cast spell failed. Mount. - bot name: {}", bot->GetName());

        bot->Dismount();
        return false;
    }

    // Spell* currentSpell = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL); //not used, line marked for removal.
    if (Steering::StopsForCast(botAI))
        return false;

    if (botAI->CanCastSpell(spell, GetTarget()))
        return true;

    if (bot->isMoving())
        Steering::CastWishRefused(botAI, AI_VALUE2(uint32, "spell id", spell), GetTarget());

    return false;
}

bool CastSpellAction::AreaCounted()
{
    uint32 const spellId = AI_VALUE2(uint32, "spell id", spell);
    if (!spellId)
        return false;

    uint32 const at = context->GetValue<uint32>("area counted", static_cast<int32>(spellId))->Get();
    return at && getMSTimeDiff(at, getMSTime()) < AreaRules::COUNTED_MS;
}

CastMeleeSpellAction::CastMeleeSpellAction(
    PlayerbotAI* botAI, std::string const spell) : CastSpellAction(botAI, spell)
{
    range = ATTACK_DISTANCE;
}

bool CastMeleeSpellAction::isUseful()
{
    Unit* target = GetTarget();
    if (!target || (!bot->IsWithinMeleeRange(target) && !AreaCounted()))
        return false;

    return CastSpellAction::isUseful();
}

CastMeleeDebuffSpellAction::CastMeleeDebuffSpellAction(
    PlayerbotAI* botAI, std::string const spell, bool isOwner, float needLifeTime) :
    CastDebuffSpellAction(botAI, spell, isOwner, needLifeTime)
{
    range = ATTACK_DISTANCE;
}

bool CastMeleeDebuffSpellAction::isUseful()
{
    Unit* target = GetTarget();
    if (!target || (!bot->IsWithinMeleeRange(target) && !AreaCounted()))
        return false;

    return CastDebuffSpellAction::isUseful();
}

bool CastAuraSpellAction::isUseful()
{
    if (!GetTarget() || !CastSpellAction::isUseful())
        return false;

    // A Renewal row asks within its lead (CF.79): the action does not refuse what the rule made due
    Unit* const target = GetTarget();
    Aura* aura = botAI->GetAura(spell, target, isOwner, checkDuration);
    // PvP targets VG23: a mark that would not stay on an enemy player
    if (!aura && target && DispelFacts::MarkWaits(botAI, AI_VALUE2(uint32, "spell id", spell), target))
        return false;
    return BuffBelowRefreshTarget(botAI, aura, beforeDuration) ||
           ai::buff::WithinRenewalLead(bot, aura, AI_VALUE2(uint32, "spell id", spell));
}

bool CastBuffSpellAction::isUseful()
{
    Unit* target = GetTarget();
    if (!target || !CastSpellAction::isUseful())
        return false;

    Aura* aura = botAI->GetAura(spell, target, isOwner, checkDuration);
    return BuffBelowRefreshTarget(botAI, aura, beforeDuration) ||
           ai::buff::WithinRenewalLead(bot, aura, AI_VALUE2(uint32, "spell id", spell));
}

bool CastBuffSpellAction::Execute(Event /*event*/)
{
    botAI->forceRebuff.NoteBuffWork();

    return botAI->CastSpell(spell, GetTarget());
}

bool GroupBuffSpellAction::isUseful()
{
    Unit* target = GetTarget();
    if (!target || !CastSpellAction::isUseful())
        return false;

    if (ai::buff::IsGroupVariantEnabled(bot, spell))
    {
        std::string const groupVariant = ai::buff::GroupVariantFor(spell);
        if (!groupVariant.empty() && !BuffBelowRefreshTarget(
                botAI, botAI->GetAura(groupVariant, target, isOwner, checkDuration), beforeDuration))
            return false;
    }

    Aura* aura = botAI->GetAura(spell, target, isOwner, checkDuration);
    return BuffBelowRefreshTarget(botAI, aura, beforeDuration);
}

bool GroupBuffSpellAction::Execute(Event /*event*/)
{
    botAI->forceRebuff.NoteBuffWork();

    std::string missingReagentGroupName;
    std::string const castName = ai::buff::UpgradeToGroupIfAppropriate(
        bot, botAI, spell, &missingReagentGroupName);

    if (!botAI->CastSpell(castName, GetTarget()))
        return false;

    if (!missingReagentGroupName.empty())
        ai::buff::TryAnnounceMissingBuffReagents(botAI, spell, missingReagentGroupName);

    return true;
}

CastEnchantItemMainHandAction::CastEnchantItemMainHandAction(
    PlayerbotAI* botAI, std::string const spell) : CastSpellAction(botAI, spell) {}

bool CastEnchantItemMainHandAction::Execute(Event /*event*/)
{
    Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
    return item && botAI->CastSpell(spell, bot, item);
}

bool CastEnchantItemMainHandAction::isPossible()
{
    Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
    if (!item || item->GetTemplate()->SubClass == ITEM_SUBCLASS_WEAPON_MISC ||
        item->GetTemplate()->SubClass == ITEM_SUBCLASS_WEAPON_FISHING_POLE ||
        item->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT))
    {
        return false;
    }

    return botAI->CanCastSpell(spell, bot, item);
}

CastEnchantItemOffHandAction::CastEnchantItemOffHandAction(
    PlayerbotAI* botAI, std::string const spell) : CastSpellAction(botAI, spell) {}

bool CastEnchantItemOffHandAction::Execute(Event /*event*/)
{
    Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
    return item && botAI->CastSpell(spell, bot, item);
}

bool CastEnchantItemOffHandAction::isPossible()
{
    Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
    if (!item || item->GetTemplate()->SubClass == ITEM_SUBCLASS_WEAPON_MISC ||
        item->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT))
    {
        return false;
    }

    return botAI->CanCastSpell(spell, bot, item);
}

CastHealingSpellAction::CastHealingSpellAction(PlayerbotAI* botAI, std::string const spell, uint8 estAmount,
                                               HealingManaEfficiency manaEfficiency, bool isOwner)
    : CastAuraSpellAction(botAI, spell, isOwner), manaEfficiency(manaEfficiency), estAmount(estAmount)
{
    range = botAI->GetRange("heal");
}

bool CastHealingSpellAction::isUseful()
{
    // The aura test is for what a heal leaves on the patient. One that only heals (Flash of Light) asks no such test:
    // another effect may bear its name (Sacred Shield's heal over time after a Flash of Light, 66922). Prayer of
    // Mending has no heal of its own and keeps the test: its mark is another spell's
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(AI_VALUE2(uint32, "spell id", spell));
    if (info && info->HasEffect(SPELL_EFFECT_HEAL) && !info->HasEffect(SPELL_EFFECT_APPLY_AURA))
        return CastSpellAction::isUseful();
    return CastAuraSpellAction::isUseful();
}

bool CastAoeHealSpellAction::isUseful() { return CastSpellAction::isUseful(); }

CastCureSpellAction::CastCureSpellAction(
    PlayerbotAI* botAI, std::string const spell) : CastSpellAction(botAI, spell)
{
    range = botAI->GetRange("heal");
}

Value<Unit*>* CurePartyMemberAction::GetTargetValue()
{
    std::string const qualifier = std::to_string(dispelType) + " " + spell;
    return context->GetValue<Unit*>("party member to dispel", qualifier);
}

Value<Unit*>* BuffOnPartyAction::GetTargetValue()
{
    return context->GetValue<Unit*>("party member without aura", spell);
}

Value<Unit*>* GroupBuffOnPartyAction::GetTargetValue()
{
    return context->GetValue<Unit*>("party member without aura", MakeAuraQualifierForBuff(spell));
}

CastShootAction::CastShootAction(
    PlayerbotAI* botAI) : CastSpellAction(botAI, "shoot"), shootSpellId(0)
{
    PickSpell();
}

// The weapon can change while the action lives (until the logout)
void CastShootAction::PickSpell()
{
    spell = "shoot";
    shootSpellId = 0;
    if (Item* const pItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_RANGED))
    {
        switch (pItem->GetTemplate()->SubClass)
        {
            case ITEM_SUBCLASS_WEAPON_GUN:
                spell += " gun";
                shootSpellId = 3018;
                break;
            case ITEM_SUBCLASS_WEAPON_BOW:
                spell += " bow";
                shootSpellId = 3018;
                break;
            case ITEM_SUBCLASS_WEAPON_CROSSBOW:
                spell += " crossbow";
                shootSpellId = 3018;
                break;
            case ITEM_SUBCLASS_WEAPON_THROWN:
                spell = "throw";
                shootSpellId = 2764;
                break;
        }
    }
}

bool CastShootAction::isUseful()
{
    PickSpell();

    // The filler is useless while the weapon already shoots at the target (CF.80)
    if (AutoRepeatsAt(bot, GetTarget()))
        return false;

    return CastSpellAction::isUseful();
}

bool CastShootAction::isPossible()
{
    PickSpell();

    if (shootSpellId)
        return botAI->CanCastSpell(shootSpellId, GetTarget(), false);

    return CastSpellAction::isPossible();
}

bool CastShootAction::Execute(Event /*event*/)
{
    PickSpell();

    if (shootSpellId)
        return botAI->CastSpell(shootSpellId, GetTarget());

    return botAI->CastSpell(spell, GetTarget());
}

Value<Unit*>* CastDebuffSpellOnAttackerAction::GetTargetValue()
{
    return context->GetValue<Unit*>("attacker without aura", spell);
}

Value<Unit*>* CastDebuffSpellOnMeleeAttackerAction::GetTargetValue()
{
    return context->GetValue<Unit*>("melee attacker without aura", spell);
}

CastBuffSpellAction::CastBuffSpellAction(
    PlayerbotAI* botAI, std::string const spell, bool checkIsOwner, uint32 beforeDuration)
    : CastAuraSpellAction(botAI, spell, checkIsOwner, false, beforeDuration)
{
    range = botAI->GetRange("spell");
}

Value<Unit*>* CastSpellOnEnemyHealerAction::GetTargetValue()
{
    return context->GetValue<Unit*>("enemy healer target", spell);
}

Value<Unit*>* CastSnareSpellAction::GetTargetValue() { return context->GetValue<Unit*>("snare target", spell); }

Value<Unit*>* CastRelieveSpellAction::GetTargetValue() { return context->GetValue<Unit*>("relieve target", spell); }

Value<Unit*>* CastCrowdControlSpellAction::GetTargetValue() { return context->GetValue<Unit*>("cc target", getName()); }

bool CastCrowdControlSpellAction::Execute(Event /*event*/) { return botAI->CastSpell(getName(), GetTarget()); }

bool CastCrowdControlSpellAction::isPossible() { return botAI->CanCastSpell(getName(), GetTarget()); }

bool CastCrowdControlSpellAction::isUseful() { return true; }

std::string const CastProtectSpellAction::GetTargetName() { return "party member to protect"; }

Value<Unit*>* CastProtectSpellAction::GetTargetValue()
{
    return context->GetValue<Unit*>("party member to protect", spell);
}

bool CastProtectSpellAction::Execute(Event event)
{
    Unit* const mate = GetTarget();
    if (!CastSpellAction::Execute(event))
        return false;
    Survival::NoteProtects(botAI, mate, getName(), spell);
    return true;
}

bool CastProtectSpellAction::isUseful() { return GetTarget() && !botAI->HasAura(spell, GetTarget()); }

bool CastVehicleSpellAction::isPossible()
{
    uint32 spellId = AI_VALUE2(uint32, "vehicle spell id", spell);
    return botAI->CanCastVehicleSpell(spellId, GetTarget());
}

bool CastVehicleSpellAction::isUseful() { return botAI->IsInVehicle(false, true); }

bool CastVehicleSpellAction::Execute(Event /*event*/)
{
    uint32 spellId = AI_VALUE2(uint32, "vehicle spell id", spell);
    return botAI->CastVehicleSpell(spellId, GetTarget());
}

Value<Unit*>* BuffOnMainTankAction::GetTargetValue() { return context->GetValue<Unit*>("main tank", spell); }

bool LivesForLastingSpell(PlayerbotAI* botAI, Unit* target, std::string const& spell, float needLifeTime)
{
    // The life time holds against creatures only (KC.85, KC.268): the expected damage says little about a player's
    // life, who heals and gets out of reach
    if (target->IsPlayer())
        return true;

    // AS12b (AS.36, tentative): in a flight only the gate's hinders run, whose worth is the slow, root or stun on the
    // chaser, not the debuff's damage, so the life time does not apply
    if (Awareness::Fleeing(botAI))
        return true;

    return EstimatedLifeSeconds(botAI, target) >= needLifeTime;
}

bool CastDebuffSpellAction::isUseful()
{
    Unit* target = GetTarget();
    if (!target || !target->IsAlive() || !target->IsInWorld())
        return false;

    if (AreaCounted())
        return CastSpellAction::isUseful();

    return CastAuraSpellAction::isUseful() && LivesForLastingSpell(botAI, target, spell, needLifeTime);
}
