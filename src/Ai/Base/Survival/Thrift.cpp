/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Thrift.h"

#include "Battleground.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "TeamRead.h"

ThriftRules::Facts Thrift::Of(Player* bot)
{
    ThriftRules::Facts facts;
    Battleground const* const match = bot->GetBattleground();
    facts.arena = match && match->isArena();
    if (!facts.arena)
        return facts;
    facts.gatesOpen = match->GetStatus() == STATUS_IN_PROGRESS;
    facts.perSide = match->GetArenaType();
    facts.healer = facts.gatesOpen && PlayerbotAI::IsHeal(bot);
    return facts;
}

bool ManaToSpareTrigger::IsActive() { return !ThriftRules::Spares(Thrift::Of(bot)); }

bool ManaToStrikeTrigger::IsActive() { return ManaToSpareTrigger::IsActive() || TeamRead::StrikesAlong(botAI); }
