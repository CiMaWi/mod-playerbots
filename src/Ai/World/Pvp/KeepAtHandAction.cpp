/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "KeepAtHandAction.h"

#include "CombatManager.h"
#include "Event.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Timer.h"
#include "Tune.h"
#include "WorldLog.h"
#include "WorldPvp.h"

namespace
{
// The player the bot fights, seen by it, who would rather not have it at hand
Player* KeepsAway(Player* bot)
{
    Unit* const victim = bot->GetVictim();
    Player* const foe = victim ? victim->ToPlayer() : nullptr;
    if (!foe || !foe->IsAlive() || foe->HasUnitState(UNIT_STATE_CONTROLLED) || !bot->CanSeeOrDetect(foe) ||
        HinderRules::PursuerOf(foe->getClass(), foe->IsInFeralForm(), foe->HasUnitState(UNIT_STATE_CASTING)) ==
            HinderRules::Pursuer::Contact)
        return nullptr;
    return foe;
}

// The first of the class's closers that fits and is ready; its spell in `spell`
HinderRules::Closer const* Ready(PlayerbotAI* botAI, Player* bot, Player* foe, uint32& spell)
{
    float const yards = bot->GetDistance(foe);
    bool const slowed = foe->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED);
    bool const rested = WorldPvp::SinceHeldOff(botAI, getMSTime()) >= HinderRules::AGAIN_MS;
    for (HinderRules::Closer const& closer : HinderRules::CLOSERS)
    {
        if (!HinderRules::Fits(closer, bot->getClass(), yards, slowed, rested))
            continue;
        spell = botAI->GetAiObjectContext()->GetValue<uint32>("spell id", closer.spell)->Get();
        if (spell && bot->HasSpell(spell) &&
            botAI->CanCastSpell(spell, closer.around ? static_cast<Unit*>(bot) : foe))
            return &closer;
    }
    return nullptr;
}
}  // namespace

bool EnemyKeepsAwayTrigger::IsActive()
{
    if (!bot->GetCombatManager().HasPvPCombat() ||
        !Tune::Value(botAI, Tune::Key::KeepNear, !bot->InBattleground()))
        return false;
    Player* const foe = KeepsAway(bot);
    uint32 spell = 0;
    return foe && !PlayerbotAI::IsRanged(bot, true) && Ready(botAI, bot, foe, spell);
}

bool KeepAtHandAction::Execute(Event /*event*/)
{
    Player* const foe = KeepsAway(bot);
    uint32 spell = 0;
    HinderRules::Closer const* const closer = foe ? Ready(botAI, bot, foe, spell) : nullptr;
    if (!closer || !botAI->CastSpell(spell, closer->around ? static_cast<Unit*>(bot) : foe))
        return false;
    uint32 const nowMs = getMSTime();
    if (WorldLog::Active())
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::FightAnswer, "make", closer->slows ? "snare" : "jump",
                           static_cast<float>(WorldPvp::SinceOpened(botAI, nowMs)),
                           {{"class", static_cast<float>(foe->getClass())}, {"yards", bot->GetDistance(foe)}},
                           foe->GetGUID().GetCounter());
    if (closer->slows)
        WorldPvp::NoteHeldOff(botAI, nowMs);
    WorldPvp::NoteAnswered(botAI);
    return true;
}
