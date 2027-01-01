/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "HinderPress.h"

#include <cmath>

#include "AiObjectContext.h"
#include "CastSource.h"
#include "Pet.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "SpellInfo.h"
#include "SpellMgr.h"

namespace Hinder
{
Press PressAt(PlayerbotAI* botAI, Player* foe, bool press, bool waitsForTurn, HinderRules::Hold& hold, bool slowsOnly)
{
    Player* const bot = botAI->GetBot();
    HinderRules::Foe seen{
        HinderRules::PursuerOf(foe->getClass(), foe->IsInFeralForm(), foe->HasUnitState(UNIT_STATE_CASTING)),
        bot->GetDistance(foe), !slowsOnly && foe->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED),
        foe->HasAuraType(SPELL_AURA_PERIODIC_DAMAGE)};
    if (slowsOnly)  // an immunity is a buff anyone sees; a tool around the bot is not checked against him
    {
        seen.onMate = foe->GetTarget() != bot->GetGUID();
        seen.proofSnare = foe->HasAuraTypeWithMiscvalue(SPELL_AURA_MECHANIC_IMMUNITY, MECHANIC_SNARE);
        seen.proofRoot = foe->HasAuraTypeWithMiscvalue(SPELL_AURA_MECHANIC_IMMUNITY, MECHANIC_ROOT);
    }
    Press result = Press::None;
    CastSourceScope const castSource(botAI, ESCAPE_PRESS_SOURCE);  // every tool holds or slows the foe
    uint32 tried = 0;
    for (int best = HinderRules::Best(bot->getClass(), seen, tried, slowsOnly); best != HinderRules::NONE;
         best = HinderRules::Best(bot->getClass(), seen, tried, slowsOnly))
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
        if (botAI->CastSpell(spell, target))
        {
            hold = tool.hold;
            return Press::Pressed;
        }
        if (waitsForTurn && !tool.around && !bot->HasInArc(static_cast<float>(M_PI), foe))
            return Press::Turns;
    }
    return result;
}
}  // namespace Hinder
