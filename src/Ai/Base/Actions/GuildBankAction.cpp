/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildBankAction.h"

#include "BankMailService.h"
#include "GameObject.h"
#include "GuildBankVisit.h"
#include "PlayerbotAI.h"
#include "PlayerbotTextMgr.h"

// The core has the word on every item asked for, and the bot answers with what it saw happen (GuildBankVisit.h)
bool GuildBankAction::Execute(Event event)
{
    std::string const text = event.getParam();
    if (text.empty())
        return false;

    auto const refuse = [this](char const* name, char const* fallback)
    {
        botAI->TellMaster(PlayerbotTextMgr::instance().GetBotTextOrDefault(name, fallback, {}));
        return false;
    };
    if (!bot->GetGuildId() || (GetMaster() && GetMaster()->GetGuildId() != bot->GetGuildId()))
        return refuse("guild_bank_not_yours", "I'm not in your guild!");

    constexpr float VAULT_YARDS = 20.0f;
    GameObject const* vault = bot->FindNearestGameObjectOfType(GAMEOBJECT_TYPE_GUILD_BANK, VAULT_YARDS);
    if (!vault || !bot->GetGameObjectIfCanInteractWith(vault->GetGUID(), GAMEOBJECT_TYPE_GUILD_BANK))
        return refuse("guild_bank_not_near", "I see no guild bank near me.");

    std::vector<Item*> const items = parseItems(text);
    if (items.empty())
        return false;
    if (BankMail::VisitStartRefusal(botAI->bankMail, BankMail::VisitKind::GuildBank) ||
        !BankMail::BeginGuildBankPut(botAI, vault->GetGUID(), items))
        return refuse("guild_bank_busy", "Ask me again in a moment, I'm busy here.");
    return true;
}
