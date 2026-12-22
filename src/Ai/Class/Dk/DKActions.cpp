/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DKActions.h"

#include "GenericSpellActions.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "SpecTableStrategy.h"

namespace
{
// Strangulate as an interrupt (G5c): the target is out of mind freeze's melee range, or mind freeze cannot be cast now
bool StrangulateIsWorthIt(PlayerbotAI* botAI, Unit* target)
{
    Player* const bot = botAI->GetBot();
    return target && (!bot->IsWithinMeleeRange(target) || !botAI->CanCastSpell("mind freeze", target));
}
}  // namespace

bool CastStrangulateAction::isUseful()
{
    return StrangulateIsWorthIt(botAI, GetTarget()) && CastSpellAction::isUseful();
}

bool CastStrangulateOnEnemyHealerAction::isUseful()
{
    return StrangulateIsWorthIt(botAI, GetTarget()) && CastSpellOnEnemyHealerAction::isUseful();
}

// Unbreakable Armor taps a blood rune first (the old Frost list's prerequisite, INTERFACE 15.22)
std::vector<NextAction> CastUnbreakableArmorAction::getPrerequisites()
{
    return NextAction::merge({NextAction("blood tap")}, CastBuffSpellAction::getPrerequisites());
}

char const* CastPresenceAtRestAction::PresenceOf(PlayerbotAI* botAI)
{
    SpecTableStrategy* const table = SpecTableStrategy::Of(botAI);
    if (!table)
        return nullptr;
    bool const tank = table->Table().role == spec::Role::Tank;
    return tank && botAI->GetAiObjectContext()->GetValue<uint32>("spell id", "frost presence")->Get()
               ? "frost presence"
               : "blood presence";
}

bool CastPresenceAtRestAction::isUseful()
{
    char const* const presence = PresenceOf(botAI);
    if (!presence)
        return false;
    spell = presence;
    return CastBuffSpellAction::isUseful();
}

Unit* CastHysteriaAction::GetTarget()
{
    Group* group = bot->GetGroup();
    if (!group)
    {
        if (!bot->HasAura(49016))
            return bot;
        return nullptr;
    }

    Unit* rangedDps = nullptr;
    Unit* tank = nullptr;

    for (Player* member : ReachRule::MembersInReach(bot))
    {
        if (!member || !member->IsAlive())
            continue;

        if (member->GetMap() != bot->GetMap() || bot->GetDistance(member) > sPlayerbotAIConfig.SpellDistance)
            continue;

        // Skip if already has hysteria
        if (member->HasAura(49016))
            continue;

        // Priority 1: Melee DPS
        if (PlayerbotAI::IsMelee(member) && PlayerbotAI::IsDps(member))
            return member;

        // Priority 2: Ranged DPS (physical, not casters)
        if (!rangedDps && PlayerbotAI::IsRanged(member) && PlayerbotAI::IsDps(member) && !PlayerbotAI::IsCaster(member))
            rangedDps = member;

        // Priority 3: Tank
        if (!tank && PlayerbotAI::IsTank(member))
            tank = member;
    }

    if (rangedDps)
        return rangedDps;

    if (tank)
        return tank;

    // Fallback to self if no hysteria
    if (!bot->HasAura(49016))
        return bot;

    return nullptr;
}
