/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ArenaInterrupt.h"

#include "AiObjectContext.h"
#include "BotTactics.h"
#include "BotTacticsInternal.h"
#include "NaturalReaction.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PvpTestCounters.h"
#include "SpellInfo.h"
#include "SpellMgr.h"

bool SeenHealing(PlayerbotAI* botAI, Unit* unit)
{
    InterruptBar bar;
    if (ReadInterruptBar(unit, bar) &&
        ArenaInterrupt::Classify(InterruptSpellFactsOf(bar.Info)) == ArenaInterrupt::Kind::Heal)
        return true;

    auto const healSpell = [](uint32 spellId)
    {
        return spellId != 0 && ArenaInterrupt::Classify(InterruptSpellFactsOf(sSpellMgr->GetSpellInfo(spellId))) ==
                                   ArenaInterrupt::Kind::Heal;
    };
    OpponentMemorySlot const* const slot = botAI->GetTactics().GetOpponentMemory().Find(unit->GetGUID().GetCounter());
    return slot && (healSpell(slot->SpellId) || healSpell(slot->PrevSpellId));
}

InterruptHit ReadInterruptHit(Player* bot, SpellInfo const* spellInfo, Unit* target)
{
    InterruptHit hit;
    if (target == bot || !bot->IsHostileTo(target))
        return hit;

    hit.Use = InterruptUseOf(spellInfo);
    if (hit.Use == InterruptUse::None)
        return hit;

    InterruptBar bar;
    hit.Bar = ReadInterruptBar(target, bar);
    if (!hit.Bar)
        return hit;

    hit.CastKind = ArenaInterrupt::Classify(InterruptSpellFactsOf(bar.Info));
    hit.SpellId = bar.Info->Id;
    hit.CastMs = bar.CastMs;
    hit.ElapsedMs = bar.ElapsedMs;
    return hit;
}

namespace
{
// Another enemy of the fight in view (spell range and line of sight) casting a heal (at most TACTIC_FIGHT_ENEMIES_MAX
// units; at a damage interrupt only)
bool OtherEnemyHealing(PlayerbotAI* botAI, Unit* target)
{
    Player* const bot = botAI->GetBot();
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("fight enemies")->Get())
    {
        Unit* const unit = botAI->GetUnit(guid);
        InterruptBar bar;
        if (unit && unit != target && unit->IsAlive() && ReadInterruptBar(unit, bar) &&
            ArenaInterrupt::Classify(InterruptSpellFactsOf(bar.Info)) == ArenaInterrupt::Kind::Heal &&
            bot->IsWithinDistInMap(unit, sPlayerbotAIConfig.SpellDistance) && bot->IsWithinLOSInMap(unit))
            return true;
    }

    return false;
}
}  // namespace

// tactics.intHeal/intCc/intDamage/intLate/intWasted/switchKick (harness matches only): a kick at no bar is wasted (the
// cast was faked or ended), a stun at none is ordinary CC; a damage interrupt while another enemy heals is wasted too
void CountInterruptHit(PlayerbotAI* botAI, Unit* target, InterruptHit const& hit, ObjectGuid ownBefore)
{
    if (hit.Use == InterruptUse::None)
        return;

    if (hit.Use == InterruptUse::Kick && target->GetGUID() != ownBefore)
        botAI->CountTactic(TacticCounter::SwitchKick);

    if (!hit.Bar)
    {
        if (hit.Use == InterruptUse::Kick)
            botAI->CountTactic(TacticCounter::IntWasted);

        return;
    }

    switch (hit.CastKind)
    {
        case ArenaInterrupt::Kind::Heal:
            botAI->CountTactic(TacticCounter::IntHeal);
            if (hit.ElapsedMs * 100 >= hit.CastMs * ArenaInterrupt::LATE_SHARE_PCT)
                botAI->CountTactic(TacticCounter::IntLate);

            break;
        case ArenaInterrupt::Kind::Cc:
            botAI->CountTactic(TacticCounter::IntCc);
            break;
        case ArenaInterrupt::Kind::Damage:
            botAI->CountTactic(TacticCounter::IntDamage);
            if (OtherEnemyHealing(botAI, target))
                botAI->CountTactic(TacticCounter::IntWasted);

            break;
        default:
            break;
    }
}
