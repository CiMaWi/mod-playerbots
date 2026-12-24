/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CurrentCcTargetValue.h"

#include "AiObjectContext.h"
#include "ControlRules.h"
#include "PlayerbotAI.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"

// The unit that carries the bot's own aura of the tool, while that aura is not yet due for its renewal
class FindCurrentCcTargetStrategy : public FindTargetStrategy
{
public:
    FindCurrentCcTargetStrategy(PlayerbotAI* botAI, std::string const spell, uint32 castMs)
        : FindTargetStrategy(botAI), spell(spell), castMs(castMs)
    {
    }

    void CheckAttacker(Unit* attacker, ThreatManager* /*threatMgr*/) override
    {
        Aura const* const aura = botAI->GetAura(spell, attacker, true);
        if (aura && ControlRules::OwnControlBlocks(aura->GetDuration(), aura->GetMaxDuration(), castMs,
                                                   attacker->IsControlledByPlayer()))
            result = attacker;
    }

private:
    std::string const spell;
    uint32 const castMs;
};

Unit* CurrentCcTargetValue::Calculate()
{
    uint32 const spellId = botAI->GetAiObjectContext()->GetValue<uint32>("spell id", qualifier)->Get();
    SpellInfo const* const tool = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    FindCurrentCcTargetStrategy strategy(botAI, qualifier, tool ? tool->CalcCastTime(bot) : 0);
    return FindTarget(&strategy);
}
