/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Upkeep.h"

#include "AmmoFit.h"
#include "BotKind.h"
#include "EventLog.h"
#include "Item.h"
#include "NewRpgInfo.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"

bool Upkeep::Granted(Player* bot, UpkeepKind kind) { return Granted(bot, kind, BotKind::IsPersistentBot(bot)); }

bool Upkeep::Granted(Player* /*bot*/, UpkeepKind /*kind*/, bool persistentBot) { return Granted(persistentBot); }

void Upkeep::Note(Player* bot, UpkeepKind kind, char const* source, uint32 id, int64 amount)
{
    EventLog::Honesty(bot, HonestyKindOf(kind), source, id, amount);
}

bool Upkeep::FoodCheat(PlayerbotAI* botAI)
{
    return botAI && botAI->HasCheat(BotCheatMask::food) && Granted(botAI->GetBot(), UpkeepKind::Food);
}

bool Upkeep::LeavesLoot(PlayerbotAI* botAI)
{
    uint32 const status = botAI->rpgInfo.GetStatus();
    return StatusAllowed(status, true) &&
           SickLeavesLoot(status, botAI->GetBot()->HasAura(SPELL_RESURRECTION_SICKNESS), botAI->HasGameClientMaster());
}

uint32 Upkeep::EquippedAmmoId(Player const* bot)
{
    uint32 const ammo = bot->GetUInt32Value(PLAYER_AMMO_ID);
    if (!ammo || !bot->HasItemCount(ammo, 1))
        return 0;

    Item const* const weapon = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_RANGED);
    return !weapon || AmmoFit::Selected(bot, weapon->GetTemplate()) ? ammo : 0;
}
