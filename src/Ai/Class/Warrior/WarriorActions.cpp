/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "WarriorActions.h"
#include "AiFactory.h"
#include "Playerbots.h"
#include "SpellInfo.h"
#include "SpellMgr.h"

namespace
{
constexpr uint32 SPELL_RETALIATION = 20230;
constexpr uint32 SPELL_DIVINE_SHIELD = 642;
constexpr uint32 SPELL_ICE_BLOCK = 45438;
constexpr uint32 SPELL_BLESSING_OF_PROTECTION = 41450;
constexpr uint32 SPELL_VIGILANCE = 50720;
constexpr uint32 SPELL_SHATTERING_THROW = 64382;
}

bool CastBerserkerRageAction::isPossible()
{
    if (botAI->IsInVehicle() && !botAI->IsInVehicle(false, false, true))
        return false;

    uint32 spellId = AI_VALUE2(uint32, "spell id", spell);
    if (!spellId)
        return false;

    if (!bot->HasSpell(spellId))
        return false;

    if (bot->HasSpellCooldown(spellId))
        return false;

    return true;
}

bool CastBerserkerRageAction::isUseful()
{
    return (bot->HasAuraType(SPELL_AURA_MOD_FEAR) ||
           bot->HasAuraWithMechanic(1 << MECHANIC_SLEEP) ||
           bot->HasAuraWithMechanic(1 << MECHANIC_SAPPED))
        && !botAI->HasAura("berserker rage", bot)
        && CastSpellAction::isUseful();
}

bool CastSunderArmorAction::isUseful()
{
    Group* group = bot->GetGroup();
    if (!group)
        return false;

    if (!PlayerbotAI::IsTank(bot, false))
    {
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (!member || member == bot || !member->IsAlive() || !member->IsInWorld() ||
                member->GetMapId() != bot->GetMapId())
            {
                continue;
            }

            if (member->getClass() == CLASS_WARRIOR &&
                PlayerbotAI::IsTank(member, false))
                return false;
        }
    }

    Aura* aura = botAI->GetAura("sunder armor", GetTarget(), false, true);
    return !aura || aura->GetStackAmount() < 5 || aura->GetDuration() <= 6000;
}

Unit* CastVigilanceAction::GetTarget()
{
    Group* group = bot->GetGroup();
    if (!group)
        return nullptr;

    Player* vigilanceTarget = nullptr;
    uint32 highestGearScore = 0;

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!member || member == bot || !member->IsAlive())
            continue;

        // Same as trigger: early return if the bot's own Vigilance is already applied to a member.
        if (member->HasAura(SPELL_VIGILANCE, bot->GetGUID()))
            return nullptr;

        // A valid target must not have Vigilance from any source, not just the bot...
        if (member->HasAura(SPELL_VIGILANCE))
            continue;

        // And it must be in range and be a dps.
        if (member->GetMapId() != bot->GetMapId() || !PlayerbotAI::IsDps(member) ||
            bot->GetDistance(member) > sPlayerbotAIConfig.SpellDistance)
        {
            continue;
        }

        uint32 gearScore = botAI->GetEquipGearScore(member);
        if (gearScore > highestGearScore)
        {
            highestGearScore = gearScore;
            vigilanceTarget = member;
        }
    }

    return vigilanceTarget;
}

bool CastRetaliationAction::isUseful()
{
    if (!bot->HasSpell(SPELL_RETALIATION) || bot->HasSpellCooldown(SPELL_RETALIATION) ||
        bot->HasAura(SPELL_RETALIATION))
    {
        return false;
    }

    uint8 meleeAttackers = 0;
    GuidVector attackers = AI_VALUE(GuidVector, "attackers");

    for (ObjectGuid const& guid : attackers)
    {
        Unit* attacker = botAI->GetUnit(guid);
        if (!attacker || !attacker->IsAlive() || attacker->GetVictim() != bot)
            continue;

        // Check if the attacker is melee-based using unit_class
        if (attacker->IsCreature())
        {
            Creature* creature = attacker->ToCreature();
            if (creature && (creature->IsClass(CLASS_WARRIOR)
                || creature->IsClass(CLASS_ROGUE)
                || creature->IsClass(CLASS_PALADIN)))
            {
                ++meleeAttackers;
            }
        }
        else if (attacker->IsPlayer())
        {
            Player* playerAttacker = attacker->ToPlayer();
            if (playerAttacker && PlayerbotAI::IsMelee(playerAttacker)) // Reuse existing Player melee check
            {
                ++meleeAttackers;
            }
        }

        // Early exit if we already have enough melee attackers
        if (meleeAttackers >= 2)
            break;
    }

    // Only cast Retaliation if there are at least 2 melee attackers
    return meleeAttackers >= 2;
}

Unit* CastShatteringThrowAction::GetTarget()
{
    GuidVector enemies = AI_VALUE(GuidVector, "possible targets");

    for (ObjectGuid const& guid : enemies)
    {
        Unit* enemy = botAI->GetUnit(guid);
        if (!enemy || !enemy->IsAlive() || enemy->IsFriendlyTo(bot))
            continue;

        if (bot->IsWithinDistInMap(enemy, 25.0f) &&
            (enemy->HasAura(SPELL_DIVINE_SHIELD) ||
             enemy->HasAura(SPELL_ICE_BLOCK) ||
             enemy->HasAura(SPELL_BLESSING_OF_PROTECTION)))
        {
            return enemy;
        }
    }

    return nullptr;
}

bool CastShatteringThrowAction::Execute(Event /*event*/)
{
    Unit* target = GetTarget();
    if (!target)
        return false;

    return botAI->CastSpell("shattering throw", target);
}

bool CastShatteringThrowAction::isUseful()
{
    if (!bot->HasSpell(SPELL_SHATTERING_THROW) || bot->HasSpellCooldown(SPELL_SHATTERING_THROW))
        return false;

    GuidVector enemies = AI_VALUE(GuidVector, "possible targets");

    for (ObjectGuid const& guid : enemies)
    {
        Unit* enemy = botAI->GetUnit(guid);
        if (!enemy || !enemy->IsAlive() || enemy->IsFriendlyTo(bot))
            continue;

        if (bot->IsWithinDistInMap(enemy, 25.0f) &&
            (enemy->HasAura(SPELL_DIVINE_SHIELD) ||
             enemy->HasAura(SPELL_ICE_BLOCK) ||
             enemy->HasAura(SPELL_BLESSING_OF_PROTECTION)))
        {
            return true;
        }
    }

    return false;
}

bool CastShatteringThrowAction::isPossible()
{
    Unit* target = GetTarget();
    if (!target)
        return false;

    // Range check: Shattering Throw is 30 yards
    if (!bot->IsWithinDistInMap(target, 30.0f))
        return false;

    // Check line of sight
    if (!bot->IsWithinLOSInMap(target))
        return false;

    // CanCastSpell lets Shattering Throw through the target's immunity (it breaks it); the cast gate asks its rage
    // (CF9: an always-true answer here cast it without, a no_power of I-C1)
    return CastSpellAction::isPossible();
}

namespace
{
// No swap into Berserker stance within this many seconds after the battle stance trigger swapped back: every swap
// sheds the rage above Tactical Mastery's share, so a kick target that keeps starting casts must not flip the stance
constexpr time_t PUMMEL_RESWAP_GUARD_SECONDS = 5;

// Rage a stance change keeps, as the core's shapeshift handler computes it: Tactical Mastery's share (talent spells of
// the warrior family with icon 139), 0 without the talent. The talent map is small and this runs only while a kick
// trigger fires outside Berserker stance.
uint32 RageKeptThroughStanceChange(Player* bot)
{
    uint32 kept = 0;
    for (auto const& [spellId, talent] : bot->GetTalentMap())
    {
        if (talent->State == PLAYERSPELL_REMOVED || !talent->IsInSpec(bot->GetActiveSpec()))
            continue;

        SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellId);
        if (info && info->SpellFamilyName == SPELLFAMILY_WARRIOR && info->SpellIconID == 139)
            kept += bot->CalculateSpellDamage(bot, info, 0) * 10;
    }

    return kept;
}

// The kick can follow the swap: pummel known and ready, the rage it costs still there after the stance change
// (min(rage, Tactical Mastery's share)), and no swap-back within the re-swap guard
bool PummelSwapPossible(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    AiObjectContext* const context = botAI->GetAiObjectContext();
    uint32 const pummel = context->GetValue<uint32>("spell id", "pummel")->Get();
    SpellInfo const* const info = pummel ? sSpellMgr->GetSpellInfo(pummel) : nullptr;
    if (!info || bot->HasSpellCooldown(pummel))
        return false;

    if (std::min(bot->GetPower(POWER_RAGE), RageKeptThroughStanceChange(bot)) < info->ManaCost)
        return false;

    // Both stance casts go through PlayerbotAI::CastSpell(name), which stamps "last spell cast time" (seconds)
    time_t const swappedIn = context->GetValue<time_t>("last spell cast time", "berserker stance")->Get();
    time_t const swappedBack = context->GetValue<time_t>("last spell cast time", "battle stance")->Get();
    if (swappedIn && swappedBack >= swappedIn && time(nullptr) - swappedBack < PUMMEL_RESWAP_GUARD_SECONDS)
        return false;

    return botAI->CanCastSpell("berserker stance", bot);
}

bool InBerserkerStance(Player* bot) { return bot->GetShapeshiftForm() == FORM_BERSERKERSTANCE; }
}  // namespace

bool CastPummelSwapAction::isPossible()
{
    return InBerserkerStance(bot) ? CastPummelAction::isPossible() : PummelSwapPossible(botAI);
}

bool CastPummelSwapAction::Execute(Event event)
{
    return InBerserkerStance(bot) ? CastPummelAction::Execute(event) : botAI->CastSpell("berserker stance", bot);
}

bool CastPummelSwapOnEnemyHealerAction::isUseful()
{
    Unit* const target = GetTarget();
    return target && bot->IsWithinMeleeRange(target) && CastPummelOnEnemyHealerAction::isUseful();
}

bool CastPummelSwapOnEnemyHealerAction::isPossible()
{
    return InBerserkerStance(bot) ? CastPummelOnEnemyHealerAction::isPossible() : PummelSwapPossible(botAI);
}

bool CastPummelSwapOnEnemyHealerAction::Execute(Event event)
{
    return InBerserkerStance(bot) ? CastPummelOnEnemyHealerAction::Execute(event)
                                  : botAI->CastSpell("berserker stance", bot);
}
