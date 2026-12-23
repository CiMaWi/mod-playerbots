/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "HinderPress.h"

#include <cmath>

#include "AiObjectContext.h"
#include "Pet.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "SpellInfo.h"
#include "SpellMgr.h"

namespace Hinder
{
Press PressAt(PlayerbotAI* botAI, Player* foe, bool press, bool waitsForTurn, HinderRules::Hold& hold)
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
        // Some are instant by a talent only
        SpellInfo const* const info = sSpellMgr->GetSpellInfo(spell);
        if (!info || info->CalcCastTime(bot))
            continue;
        if (tool.byPet && (!bot->GetPet() || bot->GetPet()->GetVictim() != foe))
            continue;
        Unit* const target = tool.around ? static_cast<Unit*>(bot) : foe;
        if (!press || !botAI->CanCastSpell(spell, target))
            continue;
        ObjectGuid const selected = bot->GetTarget();
        if (botAI->CastSpell(spell, target))
        {
            // A cast keeps its target selected where nothing was, and whoever has a player selected counts as its
            // attacker (Threatens): a bot that ran would seem to fight on until its flight is over
            bot->SetSelection(selected);
            hold = tool.hold;
            return Press::Pressed;
        }
        if (waitsForTurn && !tool.around && !bot->HasInArc(static_cast<float>(M_PI), foe))
            return Press::Turns;
    }
    return result;
}
}  // namespace Hinder
