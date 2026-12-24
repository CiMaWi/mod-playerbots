/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildBankStore.h"

#include <string>

#include "BankMailService.h"
#include "BankMailState.h"
#include "BotRowStore.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "GuildOrderAsk.h"
#include "GuildOrderBoard.h"
#include "Item.h"
#include "Log.h"
#include "Player.h"
#include "PlayerbotsDatabase.h"
#include "StringFormat.h"
#include "ThreadCheck.h"
#include "WorldState.h"
#include "WorldStateDefines.h"

namespace
{
using GuildBankRules::Ledger;
using GuildBankRules::Mark;

struct GuildBankRowPolicy
{
    static char const* Name() { return "guild bank"; }

    static void Save(uint32 guid, Ledger const& row)
    {
        PlayerbotsDatabase.Execute(Acore::StringFormat(
            "REPLACE INTO playerbots_bot_guild_bank (guid, day_ends, stacks, marks) VALUES ({}, {}, {}, '{}')", guid,
            row.dayEnds, row.stacks, GuildBankRules::WriteMarks(row.marks)));
    }
};

using LedgerStore = BotRowStore<Ledger, GuildBankRowPolicy>;

LedgerStore& Rows() { return LedgerStore::Instance(); }

uint32 Now() { return static_cast<uint32>(GameTime::GetGameTime().count()); }
}  // namespace

void GuildBankStore::Load()
{
    PLAYERBOT_CHECK_WORLD_THREAD("GuildBankStore::Load");
    if (QueryResult result =
            PlayerbotsDatabase.Query("SELECT guid, day_ends, stacks, marks FROM playerbots_bot_guild_bank"))
    {
        do
        {
            Field* fields = result->Fetch();
            Ledger row;
            row.dayEnds = fields[1].Get<uint32>();
            row.stacks = fields[2].Get<uint32>();
            row.marks = GuildBankRules::ReadMarks(fields[3].Get<std::string>());
            Rows().LoadRow(fields[0].Get<uint32>(), std::move(row));
        } while (result->NextRow());
    }

    LOG_INFO("playerbots", "Guild bank marks loaded: {} bots", Rows().Size());
    Rows().RegisterForget();
}

std::vector<Mark> GuildBankStore::Marks(uint32 guid)
{
    return Rows().Read(guid, std::vector<Mark>(), [](Ledger const& row) { return row.marks; });
}

uint32 GuildBankStore::Marked(uint32 guid, uint32 entry)
{
    return Rows().Read(guid, uint32(0),
                       [entry](Ledger const& row) { return GuildBankRules::MarkedUnits(row.marks, entry); });
}

uint32 GuildBankStore::TakenToday(uint32 guid)
{
    return Rows().Read(guid, uint32(0), [](Ledger const& row) { return GuildBankRules::TakenToday(row, Now()); });
}

// The core's own boundary: World::ResetGuildCap lets the members' withdrawals of the day begin again
uint32 GuildBankStore::DayEnds()
{
    return static_cast<uint32>(sWorldState->getWorldState(WORLD_STATE_CUSTOM_GUILD_DAILY_RESET_TIME));
}

void GuildBankStore::NoteTaken(Player* bot, uint32 entry, uint32 units)
{
    Rows().Replace(bot->GetGUID().GetCounter(),
                   [entry, units](Ledger const* known)
                   {
                       Ledger row = known ? *known : Ledger();
                       GuildBankRules::CountStack(row, Now(), GuildBankStore::DayEnds());
                       GuildBankRules::NoteTaken(row.marks, entry, units);
                       return row;
                   });
}

void GuildBankStore::NoteReturned(Player* bot, uint32 entry, uint32 units)
{
    Rows().Update(bot->GetGUID().GetCounter(),
                  [entry, units](Ledger& row) { GuildBankRules::NoteReturned(row.marks, entry, units); });
}

void GuildBankStore::Shrink(Player* bot)
{
    if (!bot->IsInWorld())
        return;

    uint32 const guid = bot->GetGUID().GetCounter();
    std::vector<Mark> const before = Marks(guid);
    if (before.empty())
        return;

    // Read from the mail list now: what the bot knows of its mail (PlayerbotAI::bankMail) is empty at its login
    BankMail::MailKnowledge mail;
    BankMail::ReadMailUnits(bot, mail);
    std::vector<Mark> marks = before;
    GuildBankRules::ShrinkMarks(marks, [bot, &mail](uint32 entry)
                                { return bot->GetItemCount(entry, true) + BankMail::UnitsOf(mail.units, entry); });
    if (marks != before)
        Rows().Update(guid, [&marks](Ledger& row) { row.marks = std::move(marks); });
}

uint32 GuildBankStore::InBags(Player const* bot, uint32 entry)
{
    uint32 carried = bot->GetItemCount(entry, false);
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < INVENTORY_SLOT_BAG_END; ++slot)
        if (Item const* worn = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot); worn && worn->GetEntry() == entry)
            carried -= worn->GetCount();
    return carried;
}

uint32 GuildBankStore::FreeInBags(Player const* bot, uint32 entry)
{
    uint32 const guid = bot->GetGUID().GetCounter();
    return GuildOrderRules::MayLeave(InBags(bot, entry), Marked(guid, entry), Guilds::HeldForOrders(guid, entry));
}
