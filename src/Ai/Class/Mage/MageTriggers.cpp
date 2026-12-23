/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "MageTriggers.h"
#include "DynamicObject.h"
#include "MageActions.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ServerFacade.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SurvivalPick.h"
#include "TargetValue.h"
#include "Value.h"
#include "ReachRule.h"

// Firestarter walks a mage to melee for Blast Wave and gives up Frost Nova and Blink Back for it.
static bool CanFirestarterUseBlastWave(PlayerbotAI* botAI)
{
    AiObjectContext* context = botAI->GetAiObjectContext();
    return !CastKnockbackSpellAction::IsBlocked(botAI->GetBot(), SPELL_GLYPH_OF_BLAST_WAVE) &&
           AI_VALUE2(uint32, "spell id", "blast wave") && AI_VALUE2(bool, "spell cast useful", "blast wave");
}

bool BlastWaveOffCdTrigger::IsActive()
{
    return CanFirestarterUseBlastWave(botAI) && SpellNoCooldownTrigger::IsActive();
}

bool NoFirestarterStrategyTrigger::IsActive()
{
    return !botAI->HasStrategy("firestarter", BOT_STATE_COMBAT) || !CanFirestarterUseBlastWave(botAI);
}

bool ImprovedScorchTalentTrigger::IsActive()
{
    constexpr uint32 SPELL_IMPROVED_SCORCH_R1 = 11095;
    constexpr uint32 SPELL_IMPROVED_SCORCH_R2 = 12872;
    constexpr uint32 SPELL_IMPROVED_SCORCH_R3 = 12873;
    return bot->HasAura(SPELL_IMPROVED_SCORCH_R3) || bot->HasAura(SPELL_IMPROVED_SCORCH_R2) ||
           bot->HasAura(SPELL_IMPROVED_SCORCH_R1);
}

bool ManaForIceBlockTrigger::IsActive()
{
    return Survival::KeepsManaForIceBlock(bot) && botAI->HasAura("mana shield", bot);
}

bool NoManaGemTrigger::IsActive()
{
    static const std::vector<uint32> gemIds = {
        33312,  // Mana Sapphire
        22044,  // Mana Emerald
        8008,   // Mana Ruby
        8007,   // Mana Citrine
        5513,   // Mana Jade
        5514    // Mana Agate
    };

    for (uint32 gemId : gemIds)
    {
        if (bot->GetItemCount(gemId, false) > 0)  // false = only in bags
            return false;
    }
    return true;
}

bool ArcaneIntellectTrigger::IsActive()
{
    return BuffTrigger::IsActive() && !botAI->HasAura("arcane brilliance", GetTarget());
}

bool MageArmorTrigger::IsActive()
{
    Unit* target = GetTarget();
    return botAI->HasSpell("mage armor") && !botAI->HasAura("mage armor", target) &&
           !botAI->HasAura("ice armor", target) && !botAI->HasAura("frost armor", target) &&
           !botAI->HasAura("molten armor", target);
}

bool MoltenArmorTrigger::IsActive()
{
    Unit* target = GetTarget();
    return botAI->HasSpell("molten armor") && !botAI->HasAura("molten armor", target) &&
           !botAI->HasAura("ice armor", target) && !botAI->HasAura("frost armor", target) &&
           !botAI->HasAura("mage armor", target);
}

bool NoFocusMagicTrigger::IsActive()
{
    constexpr uint32 SPELL_FOCUS_MAGIC = 54646;
    if (!bot->HasSpell(SPELL_FOCUS_MAGIC))
        return false;

    Group* group = bot->GetGroup();
    if (!group)
        return false;

    for (Player* member : ReachRule::MembersInReach(bot))
    {
        if (!member || member == bot || !member->IsAlive())
            continue;

        if (member->HasAura(SPELL_FOCUS_MAGIC, bot->GetGUID()))
            return false;
    }
    return true;
}

bool DeepFreezeCooldownTrigger::IsActive()
{
    constexpr uint32 SPELL_DEEP_FREEZE = 44572;
    return !bot->HasSpell(SPELL_DEEP_FREEZE) ||
           SpellCooldownTrigger::IsActive();
}

const std::unordered_set<uint32> FlamestrikeNearbyTrigger::FLAMESTRIKE_SPELL_IDS = {
    2120, 2121, 8422, 8423, 10215, 10216, 27086, 42925, 42926
};

bool FlamestrikeNearbyTrigger::IsActive()
{
    for (uint32 spellId : FLAMESTRIKE_SPELL_IDS)
    {
        Aura* aura = bot->GetAura(spellId, bot->GetGUID());
        if (!aura)
            continue;

        DynamicObject* dynObj = aura->GetDynobjOwner();
        if (!dynObj)
            continue;

        float dist = bot->GetDistance2d(dynObj->GetPositionX(), dynObj->GetPositionY());
        if (dist <= radius)
            return true;
    }
    return false;
}

bool TargetFrozenTrigger::IsActive()
{
    constexpr uint32 HUNGERING_COLD = 51209;
    Unit* const target = AI_VALUE(Unit*, "current target");
    if (!target || target->HasAuraState(AURA_STATE_FROZEN) != frozen)
        return false;
    // A root is there to be used up; a stun or a sheep that damage ends is a mate's control, and so is Hungering Cold,
    // which ends at the first hit without the flag that says so
    return !frozen ||
           (!target->HasBreakableByDamageAuraType(SPELL_AURA_MOD_STUN, 0) &&
            !target->HasBreakableByDamageAuraType(SPELL_AURA_MOD_CONFUSE, 0) && !target->HasAura(HUNGERING_COLD));
}
