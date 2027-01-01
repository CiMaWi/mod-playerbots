/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>

#include "Battleground.h"
#include "BotSkill.h"
#include "BotTactics.h"
#include "BotTacticsInternal.h"
#include "NaturalReaction.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "Unit.h"

// The GCD a spell starts (Spell::TriggerGlobalCooldown without the spell mods)
uint32 NaturalGcdMs(Player* bot, SpellInfo const* info)
{
    int32 gcd = static_cast<int32>(info->StartRecoveryTime);
    if (gcd < 1000 || gcd > 1500)
        return static_cast<uint32>(std::max(0, gcd));

    if (info->StartRecoveryCategory == 133 && gcd == 1500 && info->DmgClass != SPELL_DAMAGE_CLASS_MELEE &&
        info->DmgClass != SPELL_DAMAGE_CLASS_RANGED && !info->HasAttribute(SPELL_ATTR0_USES_RANGED_SLOT) &&
        !info->HasAttribute(SPELL_ATTR0_IS_ABILITY))
        gcd = static_cast<int32>(gcd * bot->GetFloatValue(UNIT_MOD_CAST_SPEED));

    return static_cast<uint32>(std::clamp(gcd, 1000, 1500));
}

namespace
{
// The enemy still casts what it was seen to begin (damage moves the end)
bool StillCasts(Unit const* unit, SeenBar const& slot)
{
    Spell const* const spell = unit->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    return spell && spell->getState() == SPELL_STATE_PREPARING && spell->GetSpellInfo()->Id == slot.SpellId;
}
}  // namespace

// The bars the bot saw (G0h3-b, DT.12): CastWatch notes in a started match what its enemies begin and break off; at the
// bot's own checks the bars that ran out go. Cleared when the match changes or ends.
void ObserveOpponents(PlayerbotAI* botAI, Player* bot, bool observe, uint32 nowMs)
{
    SeenBars& bars = botAI->GetTactics().GetSeenBars();
    Battleground* const battleground = bot->GetBattleground();
    uint32 const matchId =
        battleground && battleground->GetStatus() == STATUS_IN_PROGRESS ? battleground->GetInstanceID() : 0;
    if (matchId != bars.MatchId)
        bars.Clear(matchId);

    if (!observe || matchId == 0)
        return;

    for (SeenBar const& slot : bars.Slots)
    {
        if (slot.Guid == 0 || slot.ViewEndMs == 0 || SkillReaction::Before(nowMs, slot.ViewEndMs))
            continue;

        Unit const* const unit = ObjectAccessor::GetPlayer(*bot, ObjectGuid::Create<HighGuid::Player>(slot.Guid));
        if (!unit || !StillCasts(unit, slot))
            bars.NoteGone(slot.Guid, slot.CastId, nowMs);
    }
}
