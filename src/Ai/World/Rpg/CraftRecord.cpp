/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CraftRecord.h"

#include <vector>

#include "BankMailState.h"
#include "InventorySlots.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "RecipeIndex.h"

namespace BankMail
{
CraftRules::FailedCraft CraftStateOf(Player* bot, uint32 spell, uint32 source, Recipes::Recipe const* recipe)
{
    CraftRules::FailedCraft state;
    state.spell = spell;
    state.source = source;
    state.freeSlots = WorldTravel::FreeGeneralSlots(bot);
    if (source)
        state.held.push_back({source, bot->GetItemCount(source, false)});
    else if (recipe)
    {
        state.skill = bot->GetSkillValue(recipe->skill);
        for (Recipes::ItemCount const& reagent : recipe->reagents)
            state.held.push_back({reagent.item, bot->GetItemCount(reagent.item, false)});
        for (uint32 const tool : recipe->tools)
            state.held.push_back({tool, bot->GetItemCount(tool, false)});
        for (uint32 const category : recipe->toolCategories)
            if (bot->HasItemTotemCategory(category))
                ++state.categories;
    }
    return state;
}

bool RecordRefuses(PlayerbotAI* botAI, Player* bot, uint32 spell, uint32 source, Recipes::Recipe const* recipe)
{
    std::vector<CraftRules::FailedCraft>& records = botAI->bankMail.failedCrafts;
    return CraftRules::RecordOf(records, spell, source) &&
           CraftRules::StillRefused(records, CraftStateOf(bot, spell, source, recipe));
}
}  // namespace BankMail
