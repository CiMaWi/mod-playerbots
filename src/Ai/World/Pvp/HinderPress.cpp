/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "HinderPress.h"

#include <cmath>

#include "AiObjectContext.h"
#include "Player.h"
#include "PlayerbotAI.h"

namespace Hinder
{
Press PressAt(PlayerbotAI* botAI, Player* foe, bool press, HinderRules::Hold& hold)
{
    Player* const bot = botAI->GetBot();
    HinderRules::Foe const seen{
        HinderRules::PursuerOf(foe->getClass(), foe->IsInFeralForm(), foe->HasUnitState(UNIT_STATE_CASTING)),
        bot->GetDistance(foe), foe->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED),
        foe->HasAuraType(SPELL_AURA_PERIODIC_DAMAGE)};
    Press result = Press::None;
    uint32 tried = 0;
    for (int best = HinderRules::Best(bot->getClass(), seen, tried); best != HinderRules::NONE;
         best = HinderRules::Best(bot->getClass(), seen, tried))
    {
        HinderRules::Tool const& tool = HinderRules::TOOLS[best];
        tried |= 1u << best;
        uint32 const spell = botAI->GetAiObjectContext()->GetValue<uint32>("spell id", tool.spell)->Get();
        if (!spell || !bot->HasSpell(spell))
            continue;
        result = Press::NotReady;
        Unit* const target = tool.around ? static_cast<Unit*>(bot) : foe;
        if (!press || !botAI->CanCastSpell(spell, target))
            continue;
        if (botAI->CastSpell(spell, target))
        {
            hold = tool.hold;
            return Press::Pressed;
        }
        if (!tool.around && !bot->HasInArc(static_cast<float>(M_PI), foe))
            return Press::Turns;
    }
    return result;
}
}  // namespace Hinder
