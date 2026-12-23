/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EnemyHealerTargetValue.h"

#include <algorithm>

#include "ArenaFocusConfig.h"
#include "ArenaInterrupt.h"
#include "ArenaInterruptSpells.h"
#include "CastWatch.h"
#include "FocusTargetState.h"
#include "GroupClaimsBot.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ServerFacade.h"
#include "TacticHooks.h"
#include "Timer.h"
#include "Tune.h"

Unit* InterruptPickValue::Calculate()
{
    return GroupClaims::PickCast(botAI, botAI->GetAiObjectContext()->GetValue<uint32>("spell id", qualifier)->Get());
}

// CF.125 (4): the tool's one pick when it is another unit than the bot's target; the Interrupt tactic's decision still
// gates it where the tactic is on (CF.97). Without one the unit whose cast is gone and whose press still goes out
Unit* EnemyHealerTargetValue::Calculate()
{
    // CF.129: a bot that knows the Interrupt tactic here takes the tactic's own choice (G5b), as before CF.125
    if (TacticHooks::OwnsInterruptTarget(botAI))
        return BestInterruptTarget(qualifier);

    AiObjectContext* const context = botAI->GetAiObjectContext();
    Unit* const target = context->GetValue<Unit*>("current target")->Get();
    if (Unit* const late = CastWatch::LatePress(botAI, qualifier); late && late != target)
        return late;

    Unit* const pick = context->GetValue<Unit*>("interrupt pick", qualifier)->Get();
    if (!pick || pick == target)
        return nullptr;

    // Trial x4: 0, without the rows of the hunter and the felhunter
    if (uint8 const cls = botAI->GetBot()->getClass();
        (cls == CLASS_HUNTER || cls == CLASS_WARLOCK) && Tune::Value(botAI, Tune::Key::Try4, 1.0f) <= 0.0f)
        return nullptr;
    if (!TacticHooks::AllowsInterrupt(botAI, pick))
        return nullptr;

    return pick;
}

// The Interrupt tactic's own choice (G5b), switchable by its key (CF.97, CF.129): the fight's casts by the tactic's
// score; a cast counts only where the tool stops it and no other bot of the group has claimed it (CF.125 (1), I-FP9)
Unit* EnemyHealerTargetValue::BestInterruptTarget(std::string const& spell)
{
    Unit* const target = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    uint32 const toolId = botAI->GetAiObjectContext()->GetValue<uint32>("spell id", spell)->Get();
    uint32 const nowMs = getMSTime();
    InterruptConfig const& config = sPlayerbotAIConfig.TacticInterrupt;
    if (static_cast<int32>(nowMs - bestUntilMs) >= 0)
    {
        // At most TACTIC_FIGHT_ENEMIES_MAX units, every HealerCacheMs; the target's casts are the plain trigger's
        bestUntilMs = nowMs + std::max<uint32>(1, config.HealerCacheMs);
        bestGuid = ObjectGuid::Empty;
        uint32 bestScore = 0;
        float const range = botAI->GetRange("spell");
        // G4e: a cast on the bot's focus target scores FocusTargetKickBonus over the others of its kind
        FocusTargetState const& focus = TacticHooks::FocusPick(botAI);
        uint32 const focusBonus = sPlayerbotAIConfig.TacticFocus.FocusTargetKickBonus;
        for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("fight enemies")->Get())
        {
            Unit* const unit = botAI->GetUnit(guid);
            if (!unit || unit == target || ServerFacade::instance().GetDistance2d(bot, unit) > range)
                continue;

            InterruptBar bar;
            if (!ReadInterruptBar(unit, bar) || !GroupClaims::StopsUnclaimed(botAI, toolId, unit))
                continue;

            uint32 const score = FocusKickScore(
                ArenaInterrupt::Score(ArenaInterrupt::Classify(InterruptSpellFactsOf(bar.Info)),
                                      InterruptBarTargetHpPct(unit, bar), static_cast<uint8>(config.UrgentHpPct)),
                focus.Is(guid), focusBonus);
            if (score > bestScore)
            {
                bestScore = score;
                bestGuid = guid;
            }
        }
    }

    if (bestGuid.IsEmpty())
        return nullptr;

    Unit* const unit = botAI->GetUnit(bestGuid);
    if (!unit || unit == target || !GroupClaims::StopsUnclaimed(botAI, toolId, unit))
        return nullptr;

    return TacticHooks::DecidesToKick(botAI, unit) ? unit : nullptr;
}

Unit* FocusTargetValue::Calculate()
{
    uint64 const guid = TacticHooks::FocusPickGuid(botAI->GetTactics());
    if (!guid)
        return nullptr;

    Unit* const unit = botAI->GetUnit(ObjectGuid(guid));
    return unit && unit->IsInWorld() && unit->IsAlive() ? unit : nullptr;
}
