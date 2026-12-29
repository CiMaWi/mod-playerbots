/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DiveActions.h"

#include <algorithm>

#include "BotMotion.h"
#include "CheckMountStateAction.h"
#include "Playerbots.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "Steering.h"
#include "WorldLog.h"

namespace
{
// A mount that swims raises the swim speed (a sea turtle): its rider stays on it
bool MountSwims(Player const& bot)
{
    Unit::AuraEffectList const& mounts = bot.GetAuraEffectsByType(SPELL_AURA_MOUNTED);
    return std::any_of(mounts.begin(), mounts.end(), [](AuraEffect const* mount)
                       { return mount->GetSpellInfo()->HasAura(SPELL_AURA_MOD_INCREASE_SWIM_SPEED); });
}

bool LeavesMount(PlayerbotAI const& botAI, Player const& bot, bool under)
{
    return bot.IsMounted() && !bot.IsInFlight() && (under || BotMotion::NearDive(botAI, bot)) && !MountSwims(bot);
}
}  // namespace

bool DiveTrigger::IsActive()
{
    if (!botAI->motion || !bot->IsAlive())
        return false;

    bool const under = Steering::UnderSurface(bot);
    DiveRules::Dive look = botAI->motion->dive;
    return DiveRules::NextRow(look, under) != DiveRules::Row::None || LeavesMount(*botAI, *bot, under);
}

bool DiveAction::Execute(Event /*event*/)
{
    bool const under = Steering::UnderSurface(bot);
    DiveRules::Row const row = DiveRules::NextRow(BotMotion::StoreOf(*botAI).dive, under);
    if (row != DiveRules::Row::None)
    {
        char const* const word = row == DiveRules::Row::Down ? "down" : row == DiveRules::Row::There ? "there" : "up";
        uint32 const left = bot->GetBreathLeft().value_or(bot->GetFullBreath().value_or(0));
        float const depth = under ? std::max(bot->GetLiquidData().Level - bot->GetPositionZ(), 0.0f) : 0.0f;
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "dive", word,
                           left / static_cast<float>(IN_MILLISECONDS), {{"depth", depth}});
    }

    if (!LeavesMount(*botAI, *bot, under))
        return false;

    CheckMountStateAction::Dismount(bot, MountRules::How::Plain);
    return true;
}
