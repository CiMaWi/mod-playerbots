/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "TrinketStrategy.h"

#include <vector>

#include "AiObjectContext.h"
#include "ArenaCc.h"
#include "BotTactics.h"
#include "BotTacticsInternal.h"
#include "CcState.h"
#include "ControlAuras.h"
#include "FocusBasics.h"
#include "Group.h"
#include "Item.h"
#include "ItemUse.h"
#include "Live.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PvpTestCounters.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "Without.h"

namespace
{
// The worn PvP trinket (either trinket slot), or nullptr
Item* CcWornPvpTrinket(Player* bot)
{
    for (uint8 const slot : {EQUIPMENT_SLOT_TRINKET1, EQUIPMENT_SLOT_TRINKET2})
    {
        Item* const item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        if (item && CcIsPvpTrinket(item->GetTemplate()))
            return item;
    }

    return nullptr;
}

}  // namespace

bool CcTrinketReady(Player* bot, CcBotState const& /*state*/)
{
    if (bot->GetSpellHistory()->HasCooldown(SPELL_PVP_TRINKET))
        return false;

    Item* const item = CcWornPvpTrinket(bot);
    return item && bot->CanUseItem(item) == EQUIP_ERR_OK;
}

bool CcIsPvpTrinket(ItemTemplate const* proto)
{
    if (!proto)
        return false;

    for (uint8 i = 0; i < MAX_ITEM_PROTO_SPELLS; ++i)
    {
        if (proto->Spells[i].SpellId == static_cast<int32>(SPELL_PVP_TRINKET))
            return true;
    }

    return false;
}

void CcNoteBreakCast(PlayerbotAI* botAI)
{
    // CF.340: breakMs at every break, whoever decided it, with the age noted before its cast (CcNoteCountedCast)
    CcBotState& state = botAI->GetTactics().GetCcState();
    botAI->CountTactic(TacticCounter::BreakMs, state.CountedBreakAgeMs);
    state.CountedBreakAgeMs = 0;
}

// The table row's rule has decided (VR5)
bool PvpTrinketAction::isUseful()
{
    // VT17: the trinket is used as an item, past the cast gate
    if (Without::Kinds(botAI) & Without::TRINKET)
        return false;
    return Live::FightsPlayers(bot) && CcTrinketReady(bot, botAI->GetTactics().GetCcState());
}

bool PvpTrinketAction::Execute(Event /*event*/)
{
    Item* const item = CcWornPvpTrinket(bot);
    if (!item)
        return false;

    // The worn trinket's use on the bot itself through the item-use framework (WI7), caller pvp. Check first: a
    // refused tick writes no row and fails as a refused send did. The states it breaks are allowed by its spell's
    // attributes (ItemUse::Detail::ControlAllowed)
    ItemUse::Request request = ItemUse::Worn(bot, item->GetSlot(), ItemUse::Caller::Pvp);
    request.spellId = SPELL_PVP_TRINKET;
    if (ItemUse::Check(bot, request) != ItemUse::Cause::None)
        return false;

    ItemUse::Use(bot, request);
    if (!bot->GetSpellHistory()->HasCooldown(SPELL_PVP_TRINKET) && !bot->HasAura(SPELL_PVP_TRINKET))
        return false;

    // cc.trinket while the harness counts; the item use is no PlayerbotAI::CastSpell
    if (botAI->IsPvpTestCounting())
        botAI->CountPvpTestCast(SPELL_PVP_TRINKET, 0, false);

    return true;
}
