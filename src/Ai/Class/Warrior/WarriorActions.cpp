/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "WarriorActions.h"

#include <algorithm>
#include <iterator>

#include "AiFactory.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"

namespace
{
constexpr uint32 SPELL_RETALIATION = 20230;
// Divine Shield, Ice Block, the Blessing of Protection of creatures and the paladin's three ranks
constexpr uint32 SHATTERED_IMMUNITIES[] = {642, 45438, 41450, 1022, 5599, 10278};
constexpr float SHATTERING_THROW_YARDS = 25.0f;
constexpr uint32 SPELL_VIGILANCE = 50720;
constexpr uint32 SPELL_SHATTERING_THROW = 64382;
constexpr uint32 SPELL_STANCE_MASTERY = 12678;
}  // namespace

// The hold is the caller's: the table's Free row (CF.191) or the non-combat "fear sleep sap" line
bool CastBerserkerRageAction::isUseful()
{
    return !botAI->HasAura("berserker rage", bot) && CastSpellAction::isUseful();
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

            if (member->getClass() == CLASS_WARRIOR && PlayerbotAI::IsTank(member, false))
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

    for (Player* member : ReachRule::MembersInReach(bot))
    {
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
    if (!bot->HasSpell(SPELL_RETALIATION) || bot->GetSpellHistory()->HasCooldown(SPELL_RETALIATION) ||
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
            if (creature && (creature->IsClass(CLASS_WARRIOR) || creature->IsClass(CLASS_ROGUE) ||
                             creature->IsClass(CLASS_PALADIN)))
            {
                ++meleeAttackers;
            }
        }
        else if (attacker->IsPlayer())
        {
            Player* playerAttacker = attacker->ToPlayer();
            if (playerAttacker && PlayerbotAI::IsMelee(playerAttacker))  // Reuse existing Player melee check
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

// Read from the bot's own fights: the target lists leave an enemy out while it is immune
Unit* CastShatteringThrowAction::ImmuneEnemy(Player* bot)
{
    auto const immune = [bot](Unit* enemy)
    {
        return enemy && enemy->IsAlive() && !enemy->IsFriendlyTo(bot) &&
               bot->IsWithinDistInMap(enemy, SHATTERING_THROW_YARDS) &&
               std::any_of(std::begin(SHATTERED_IMMUNITIES), std::end(SHATTERED_IMMUNITIES),
                           [enemy](uint32 spellId) { return enemy->HasAura(spellId); });
    };

    for (auto const& [guid, ref] : bot->GetCombatManager().GetPvPCombatRefs())
        if (Unit* const enemy = ref->GetOther(bot); immune(enemy))
            return enemy;
    for (auto const& [guid, ref] : bot->GetCombatManager().GetPvECombatRefs())
        if (Unit* const enemy = ref->GetOther(bot); immune(enemy))
            return enemy;
    return nullptr;
}

Unit* CastShatteringThrowAction::GetTarget() { return ImmuneEnemy(bot); }

bool CastShatteringThrowAction::Execute(Event /*event*/)
{
    Unit* target = GetTarget();
    if (!target)
        return false;

    return botAI->CastSpell("shattering throw", target);
}

bool CastShatteringThrowAction::isUseful()
{
    return bot->HasSpell(SPELL_SHATTERING_THROW) && !bot->GetSpellHistory()->HasCooldown(SPELL_SHATTERING_THROW) &&
           GetTarget();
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
// No swap into Berserker stance within this many seconds after the battle stance row swapped back: every swap
// sheds the rage above the share a change keeps, so a kick target that keeps starting casts must not flip the stance
constexpr time_t PUMMEL_RESWAP_GUARD_SECONDS = 5;

// Rage a stance change keeps, as the core's shapeshift handler computes it: Stance Mastery's share (a trainer spell,
// 10) and Tactical Mastery's (talent spells of the warrior family with icon 139, 15 at most). The talent map is small
// and this runs only while an interrupt is due outside Berserker stance.
uint32 RageKeptThroughStanceChange(Player* bot)
{
    uint32 kept = 0;
    if (bot->HasSpell(SPELL_STANCE_MASTERY))
        if (SpellInfo const* const info = sSpellMgr->GetSpellInfo(SPELL_STANCE_MASTERY))
            kept += bot->CalculateSpellDamage(bot, info, 0) * 10;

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
// (min(rage, the share the change keeps)), and no swap-back within the re-swap guard
bool PummelSwapPossible(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    AiObjectContext* const context = botAI->GetAiObjectContext();
    uint32 const pummel = context->GetValue<uint32>("spell id", "pummel")->Get();
    SpellInfo const* const info = pummel ? sSpellMgr->GetSpellInfo(pummel) : nullptr;
    if (!info || bot->GetSpellHistory()->HasCooldown(pummel))
        return false;

    if (std::min(bot->GetPower(POWER_RAGE), RageKeptThroughStanceChange(bot)) < info->ManaCost)
        return false;

    // Both stance casts go through PlayerbotAI::CastSpell(name), which stamps "last spell cast time" (seconds)
    time_t const swappedIn = context->GetValue<time_t>("last spell cast time", "berserker stance")->Get();
    time_t const swappedBack = context->GetValue<time_t>("last spell cast time", "battle stance")->Get();
    if (swappedIn && swappedBack >= swappedIn && GetEpochTime().count() - swappedBack < PUMMEL_RESWAP_GUARD_SECONDS)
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
