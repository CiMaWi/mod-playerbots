/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RogueActions.h"
#include "Event.h"
#include "ObjectGuid.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"

namespace
{
constexpr uint32 BG_WS_SPELL_WARSONG_FLAG = 23333;
constexpr uint32 BG_WS_SPELL_SILVERWING_FLAG = 23335;
constexpr uint32 BG_EY_NETHERSTORM_FLAG_SPELL = 34976;
constexpr uint32 SPELL_MASTER_POISONER_RANK_3 = 58410;
}

bool CastStealthAction::isUseful()
{
    Unit* target = AI_VALUE(Unit*, "current target");
    if (target && bot->GetDistance(target) >= sPlayerbotAIConfig.SpellDistance)
        return false;
    return true;
}

bool CastStealthAction::isPossible()
{
    // do not use with WSG flag or EYE flag
    return !bot->HasAura(BG_WS_SPELL_WARSONG_FLAG) && !bot->HasAura(BG_WS_SPELL_SILVERWING_FLAG) &&
           !bot->HasAura(BG_EY_NETHERSTORM_FLAG_SPELL);
}

bool UnstealthAction::Execute(Event /*event*/)
{
    // Nothing to end: no turn taken from the bot's work (questing WQ55)
    if (!botAI->HasAura("stealth", bot))
        return false;

    botAI->RemoveAura("stealth");

    return true;
}

bool CastFeintAction::isUseful()
{
    Unit* const target = AI_VALUE(Unit*, "current target");
    return CastMeleeSpellAction::isUseful() && !(target && target->IsPlayer());  // players have no threat
}

bool CastVanishAction::isUseful()
{
    // do not use with WSG flag or EYE flag
    return !bot->HasAura(BG_WS_SPELL_WARSONG_FLAG) && !bot->HasAura(BG_WS_SPELL_SILVERWING_FLAG) &&
           !bot->HasAura(BG_EY_NETHERSTORM_FLAG_SPELL);
}

// The energy is the cast gate's (CF9): the former 35 restated the spell's cost and skipped the gate's evidence
bool CastEnvenomAction::isUseful() { return CastMeleeSpellAction::isUseful(); }

bool CastEnvenomAction::isPossible()
{
    // alternate to eviscerate if talents unlearned; CanCastSpell asks cooldown, cost and the test cast (CF9)
    return bot->HasAura(SPELL_MASTER_POISONER_RANK_3) && CastMeleeSpellAction::isPossible();
}

bool CastTricksOfTheTradeOnMainTankAction::isUseful()
{
    return CastSpellAction::isUseful() && AI_VALUE2(float, "distance", GetTargetName()) < 20.0f;
}
