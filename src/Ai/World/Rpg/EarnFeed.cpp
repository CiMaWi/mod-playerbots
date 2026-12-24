/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EarnFeed.h"

#include <memory>
#include <string>

#include "AiObjectContext.h"
#include "BotRowStore.h"
#include "DatabaseEnv.h"
#include "EarnRecord.h"
#include "EventLog.h"
#include "EventLogFormat.h"
#include "ItemUsable.h"
#include "ItemWorthRules.h"
#include "Log.h"
#include "Mail.h"
#include "PlaceFeed.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotOperation.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"
#include "PlayerbotsDatabase.h"
#include "StringFormat.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldThread.h"
#include "WorldTravelConfig.h"

namespace
{
struct EarnRowPolicy
{
    static char const* Name() { return "earning"; }

    static void Save(uint32 guid, WorldTravel::Earn::Row const& row)
    {
        PlayerbotsDatabase.Execute(Acore::StringFormat(
            "INSERT INTO playerbots_bot_earning (guid, record_copper, record_minutes, window_copper, window_ms) "
            "VALUES ({}, {}, {}, {}, {}) ON DUPLICATE KEY UPDATE record_copper = {}, record_minutes = {}, "
            "window_copper = {}, window_ms = {}",
            guid, row.recordCopper, row.recordMinutes, row.windowCopper, row.windowMs, row.recordCopper,
            row.recordMinutes, row.windowCopper, row.windowMs));
    }
};

using EarnStore = BotRowStore<WorldTravel::Earn::Row, EarnRowPolicy>;

EarnStore& Rows() { return EarnStore::Instance(); }

void Store(uint32 guid, WorldTravel::Earn::Row const& row)
{
    Rows().Replace(guid, [&row](WorldTravel::Earn::Row const*) { return row; });
}

// A window closed on a map thread: the store is written on the world thread (BotRowStore)
class EarnSaveOperation : public PlayerbotOperation
{
public:
    EarnSaveOperation(uint32 guid, WorldTravel::Earn::Row const& row) : _guid(guid), _row(row) {}

    bool Execute() override
    {
        Store(_guid, _row);
        return true;
    }

    std::string GetName() const override { return "EarnSave"; }

private:
    uint32 _guid;
    WorldTravel::Earn::Row _row;
};

WorldTravel::SlotMeasure& MeasureOf(PlayerbotAI* botAI)
{
    return botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet();
}

WorldTravel::SlotBand const& BandOf(Player* bot)
{
    return sPlayerbotAIConfig.WorldTravel.SlotBands[WorldTravel::LevelBand(bot->GetLevel())];
}

// The decision row: e as the bot's rules read it, beside its band's e, the record's minutes and the copper of the hour
// (a roll: the hour it closed; a login: the stored open hour)
void WriteRate(Player* bot, WorldTravel::SlotMeasure const& measure, WorldTravel::SlotBand const& band,
               std::string_view choice, std::string_view source, float hourCopper)
{
    float const e = WorldTravel::CurrentRates(measure, band).EarnCopperPerMinute;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Earn, choice, source, e,
                       {{"band", static_cast<float>(band.EarnCopperPerMinute)},
                        {"minutes", measure.IncomeMinutes},
                        {"copper", hourCopper}});
}

// A closed window: the rate changed, so the item use's cached e is read again, and the record is stored
void OnClosed(Player* bot, PlayerbotAI* botAI, WorldTravel::SlotMeasure const& measure,
              WorldTravel::SlotBand const& band, uint32 nowMs, float hourCopper)
{
    ItemUse::MarkUsableDirty(botAI);
    WriteRate(bot, measure, band, "roll", WorldTravel::Earn::SOURCE_OWN, hourCopper);
    uint32 const guid = bot->GetGUID().GetCounter();
    WorldTravel::Earn::Row const row = WorldTravel::Earn::RowOf(measure, nowMs);
    if (PlayerbotThreadCheck::IsWorldThread())
        Store(guid, row);
    else
        PlayerbotWorldThreadProcessor::instance().QueueOperation(std::make_unique<EarnSaveOperation>(guid, row));
}
}  // namespace

namespace EarnFeed
{
void Load()
{
    if (QueryResult result = PlayerbotsDatabase.Query(
            "SELECT guid, record_copper, record_minutes, window_copper, window_ms FROM playerbots_bot_earning"))
    {
        do
        {
            Field* fields = result->Fetch();
            WorldTravel::Earn::Row row;
            row.recordCopper = fields[1].Get<float>();
            row.recordMinutes = fields[2].Get<float>();
            row.windowCopper = fields[3].Get<float>();
            row.windowMs = fields[4].Get<uint32>();
            Rows().LoadRow(fields[0].Get<uint32>(), row);
        } while (result->NextRow());
    }

    LOG_INFO("playerbots", "Bot earnings loaded: {} bots", Rows().Size());
    Rows().RegisterForget();
}

void OnMoney(Player* player, int32 amount)
{
    if (!player || !amount)
        return;
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
    if (!botAI)
        return;

    WorldTravel::SlotMeasure& measure = MeasureOf(botAI);
    WorldTravel::SlotBand const& band = BandOf(player);
    uint32 copper = 0;
    if (amount > 0)
    {
        std::string_view const word =
            EventLog::MoneySourceWord(EventLog::lootMoneyOpen, EventLog::SourceWordOf(EventLog::CurrentSource()));
        copper = WorldTravel::Earn::IncomeOf(measure, EventLog::CountsAsIncome(word), static_cast<uint32>(amount));
        if (EventLog::lootMoneyOpen)
            PlaceFeed::NoteCoins(botAI, copper);  // economy EC36b
    }

    uint32 const nowMs = getMSTime();
    float hourCopper = measure.IncomeWindowCopper;
    bool closed = WorldTravel::AddIncome(measure, band, nowMs, copper);
    if (TestConstraints::ClosesEarnHour(botAI->testConstraints))
    {
        // earnhour (tests only): the open hour, this change's copper in it, reads as an hour old and closes now
        measure.IncomeStartMs = nowMs - WorldTravel::MEASURE_WINDOW_MS;
        hourCopper = measure.IncomeWindowCopper;
        closed = WorldTravel::AddIncome(measure, band, nowMs, 0);
    }
    if (closed)
        OnClosed(player, botAI, measure, band, nowMs, hourCopper);
}

void OnRateRead(Player* bot)
{
    PlayerbotAI* botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!botAI)
        return;

    WorldTravel::SlotMeasure& measure = MeasureOf(botAI);
    if (!measure.IncomeStarted)
        return;  // the login starts the clock

    WorldTravel::SlotBand const& band = BandOf(bot);
    uint32 const nowMs = getMSTime();
    float const hourCopper = measure.IncomeWindowCopper;
    if (WorldTravel::AddIncome(measure, band, nowMs, 0))
        OnClosed(bot, botAI, measure, band, nowMs, hourCopper);
}

void NoteTake(Player* bot, Mail const* mail)
{
    if (!bot || !mail || !mail->money)
        return;
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI || !WorldTravel::Earn::SaleMail(mail->messageType == MAIL_AUCTION, mail->subject))
        return;
    // The mail returns the deposit with the price: money the bot paid before is no income
    auto const sold = WorldTravel::Earn::SoldOf(mail->subject, mail->body, mail->money);
    WorldTravel::NoteSale(MeasureOf(botAI), mail->money, sold ? mail->money - sold->copper : 0);
}

void OnLogin(Player* bot, PlayerbotAI* botAI)
{
    if (!bot || !botAI)
        return;

    WorldTravel::SlotMeasure& measure = MeasureOf(botAI);
    WorldTravel::SlotBand const& band = BandOf(bot);
    uint32 const nowMs = getMSTime();
    if (std::optional<WorldTravel::Earn::Row> const row = Rows().Find(bot->GetGUID().GetCounter()))
        WorldTravel::Earn::Restore(measure, *row, nowMs);
    else
        WorldTravel::AddIncome(measure, band, nowMs, 0);
    ItemUse::MarkUsableDirty(botAI);
    WriteRate(bot, measure, band, "login",
              measure.HasIncome ? WorldTravel::Earn::SOURCE_STORED : WorldTravel::Earn::SOURCE_BAND,
              measure.IncomeWindowCopper);
}

void OnLogout(Player* bot, PlayerbotAI* botAI)
{
    if (!bot || !botAI)
        return;

    WorldTravel::SlotMeasure const& measure = MeasureOf(botAI);
    if (measure.IncomeStarted)
        Store(bot->GetGUID().GetCounter(), WorldTravel::Earn::RowOf(measure, getMSTime()));
}
}  // namespace EarnFeed
