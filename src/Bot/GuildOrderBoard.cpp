/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildOrderBoard.h"

#include <string_view>
#include <utility>

#include "CharacterCache.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "GuildBankStore.h"
#include "GuildOrderAsk.h"
#include "Log.h"
#include "ObjectGuid.h"
#include "PlannerIndexes.h"
#include "Player.h"
#include "PlayerbotsDatabase.h"
#include "WorldLog.h"

namespace
{
using namespace GuildOrderRules;

Planner::SharedSlot<OrderView> orderViewSlot;

Standing StandingOf(Order const& order, bool inBook)
{
    ObjectGuid const asker = ObjectGuid::Create<HighGuid::Player>(order.asker);
    ObjectGuid const crafter = ObjectGuid::Create<HighGuid::Player>(order.crafter);
    return {inBook, sCharacterCache->HasCharacterCacheEntry(asker), sCharacterCache->HasCharacterCacheEntry(crafter),
            sCharacterCache->GetCharacterGuildIdByGuid(asker), sCharacterCache->GetCharacterGuildIdByGuid(crafter)};
}
}  // namespace

std::shared_ptr<GuildOrderRules::BotOrders const> Guilds::OrdersOf(uint32 bot)
{
    static std::shared_ptr<BotOrders const> const none = std::make_shared<BotOrders>();
    std::shared_ptr<OrderView const> const view = orderViewSlot.Current();
    if (!view)
        return none;

    auto const found = view->find(bot);
    // It shares the whole view's life
    return found == view->end() ? none : std::shared_ptr<BotOrders const>(view, &found->second);
}

uint32 Guilds::HeldForOrders(uint32 bot, uint32 entry) { return HeldUnits(*OrdersOf(bot), entry); }

uint32 Guilds::HeldForCrafts(uint32 bot, uint32 entry) { return GuildOrderRules::HeldForCrafts(*OrdersOf(bot), entry); }

uint32 Guilds::OwnInBags(Player const* bot, uint32 entry)
{
    return OwnOf(GuildBankStore::InBags(bot, entry), HeldForCrafts(bot->GetGUID().GetCounter(), entry));
}

bool Guilds::AllForOrders(Player const* bot, uint32 entry)
{
    uint32 const held = HeldForOrders(bot->GetGUID().GetCounter(), entry);
    return held && !OwnOf(GuildBankStore::InBags(bot, entry), held);
}

void GuildOrderBoard::Load()
{
    _ledger.StartAt(static_cast<uint32>(GameTime::GetGameTime().count()));
    PlayerbotsDatabasePreparedStatement* stmt =
        PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_GUILD_MOUNT_GIFT_ALL);
    if (PreparedQueryResult const gifts = PlayerbotsDatabase.Query(stmt))
        do
        {
            Field const* fields = gifts->Fetch();
            _ledger.LoadMountGold(fields[0].Get<uint32>(), fields[1].Get<uint32>());
        } while (gifts->NextRow());

    stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_GUILD_ORDER_ALL);
    PreparedQueryResult const result = PlayerbotsDatabase.Query(stmt);
    if (!result)
        return;

    do
    {
        Field const* fields = result->Fetch();
        Row row;
        row.id = fields[0].Get<uint32>();
        row.guild = fields[1].Get<uint32>();
        row.kind = fields[2].Get<uint8>();
        row.asker = fields[3].Get<uint32>();
        row.crafter = fields[4].Get<uint32>();
        row.item = fields[5].Get<uint32>();
        row.units = fields[6].Get<uint32>();
        row.spell = fields[7].Get<uint32>();
        row.materials = fields[8].Get<std::string>();
        row.state = fields[9].Get<uint8>();
        row.seconds = fields[10].Get<uint32>();
        row.auction = fields[11].Get<uint32>();
        row.money = fields[12].Get<uint32>();
        row.person = fields[13].Get<uint8>();
        row.afterMail = fields[14].Get<uint32>();
        row.mail = fields[15].Get<uint32>();
        row.extra = fields[16].Get<std::string>();
        if (!_ledger.Load(row))
            LOG_ERROR("playerbots", "Guilds: the row of guild order {} is no open order, it is deleted", row.id);
    } while (result->NextRow());

    if (!_ledger.KnowsMails())
        return;
    QueryResult const highest = CharacterDatabase.Query("SELECT MAX(id) FROM mail");
    _ledger.MailsUpTo(highest ? highest->Fetch()[0].Get<uint32>() : 0);
}

GuildOrderRules::Ask GuildOrderBoard::Ask(GuildOrderRules::Order const& order, uint32 now)
{
    GuildOrderRules::Ask const answer = _ledger.Put(order, now);
    LogChanges();
    return answer;
}

bool GuildOrderBoard::LowerGold(uint32 asker, uint32 missing, uint32 now)
{
    // The sponsor may have mailed it already
    TakeWords(now);
    bool const isOpen = _ledger.LowerGold(asker, missing, now);
    LogChanges();
    return isOpen;
}

uint32 GuildOrderBoard::Age(uint32 bot, uint32 seconds, uint32 now)
{
    uint32 const aged = _ledger.Age(bot, seconds, now);
    LogChanges();
    return aged;
}

bool GuildOrderBoard::Cancel(uint32 order, uint32 asker, uint32 now)
{
    // Its materials may have come in already
    TakeWords(now);
    bool const cancelled = _ledger.Cancel(order, asker, now);
    LogChanges();
    return cancelled;
}

void GuildOrderBoard::Push(uint32 order, uint32 bot, GuildOrderRules::Event event, MountGold gold,
                           GuildOrderRules::Brought brought)
{
    std::lock_guard<std::mutex> const lock(_wordsLock);
    _words.push_back({order, bot, event, gold, std::move(brought)});
    _wordsQueued.store(true, std::memory_order_relaxed);
}

void GuildOrderBoard::TakeWords(uint32 now)
{
    std::vector<Word> taken;
    {
        std::lock_guard<std::mutex> const lock(_wordsLock);
        taken.swap(_words);
        _wordsQueued.store(false, std::memory_order_relaxed);
    }

    for (Word const& word : taken)
    {
        _ledger.Tell(word.order, word.bot, word.event, now, word.brought);
        // A receiver deleted meanwhile leaves no row behind
        if (word.gold.copper &&
            sCharacterCache->HasCharacterCacheEntry(ObjectGuid::Create<HighGuid::Player>(word.gold.receiver)))
            _ledger.MailGold(word.gold.receiver, word.gold.copper, now);
    }
}

void GuildOrderBoard::Update(uint32 now, std::function<bool(uint32)> const& inBook)
{
    if (_wordsQueued.load(std::memory_order_relaxed))
        TakeWords(now);
    if (Order const* order = _ledger.Next())
        _ledger.Look(order->id, StandingOf(*order, inBook(order->guild)), now);
    _ledger.PassClosed(now);
    LogChanges();
}

void GuildOrderBoard::Shutdown(uint32 now)
{
    TakeWords(now);
    _ledger.StoreTimes();
    LogChanges();
}

void GuildOrderBoard::ForgetBot(uint32 bot, uint32 now)
{
    _ledger.Forget(bot, now);
    LogChanges();
}

void GuildOrderBoard::Write(PlayerbotsDatabaseTransaction const& transaction)
{
    for (uint32 const id : _ledger.TakeDeletes())
    {
        PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_GUILD_ORDER);
        stmt->SetData(0, id);
        transaction->Append(stmt);
    }

    for (Row const& row : _ledger.TakeWrites())
    {
        PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_REP_GUILD_ORDER);
        stmt->SetData(0, row.id);
        stmt->SetData(1, row.guild);
        stmt->SetData(2, row.kind);
        stmt->SetData(3, row.asker);
        stmt->SetData(4, row.crafter);
        stmt->SetData(5, row.item);
        stmt->SetData(6, row.units);
        stmt->SetData(7, row.spell);
        stmt->SetData(8, row.materials);
        stmt->SetData(9, row.state);
        stmt->SetData(10, row.seconds);
        stmt->SetData(11, row.auction);
        stmt->SetData(12, row.money);
        stmt->SetData(13, row.person);
        stmt->SetData(14, row.afterMail);
        stmt->SetData(15, row.mail);
        stmt->SetData(16, row.extra);
        transaction->Append(stmt);
    }

    for (auto const& [bot, copper] : _ledger.TakeMountGold())
    {
        PlayerbotsDatabasePreparedStatement* stmt =
            PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_REP_GUILD_MOUNT_GIFT);
        stmt->SetData(0, bot);
        stmt->SetData(1, copper);
        transaction->Append(stmt);
    }
}

void GuildOrderBoard::PublishView(bool enabled)
{
    if (enabled == _viewEnabled && !_ledger.IsViewStale())
        return;

    _viewEnabled = enabled;
    OrderView view = _ledger.View();
    for (auto& [bot, orders] : view)
        for (std::vector<Order> const* side : {&orders.asked, &orders.toMake})
            for (Order const& order : *side)
            {
                uint32 const mate = bot == order.asker ? order.crafter : order.asker;
                sCharacterCache->GetCharacterNameByGuid(ObjectGuid::Create<HighGuid::Player>(mate), orders.names[mate]);
            }
    orderViewSlot.Publish(std::make_shared<OrderView const>(enabled ? std::move(view) : OrderView{}));
}

void GuildOrderBoard::LogChanges()
{
    for (Ledger::Change const& change : _ledger.TakeChanges())
    {
        Order const& order = change.order;
        std::string_view choice = "ask";
        std::string_view reason = KindWord(order.kind);
        if (change.event)
        {
            choice = IsOpen(order) ? StateWord(order.state) : "end";
            reason = IsOpen(order) ? EventWord(*change.event) : EndWord(order.end);
        }
        // The row has room for five; a gift has no recipe
        bool const gift = order.kind == Kind::Gift;
        WorldLog::Decision(order.asker, WorldLogFormat::DecisionKind::GuildOrder, choice, reason,
                           static_cast<float>(change.lasted),
                           {{"guild", static_cast<float>(order.guild)},
                            {"crafter", static_cast<float>(order.crafter)},
                            {"item", static_cast<float>(order.item)},
                            {"units", static_cast<float>(order.units)},
                            {gift ? "money" : "spell", static_cast<float>(gift ? order.money : order.spell)}},
                           order.id);
    }
}
